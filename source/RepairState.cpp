/****************************************************************************
 * WUDD Rescue - repair mode: re-read the skipped sectors of a .wud dump
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 ****************************************************************************/
#include "RepairState.h"
#include "utils/DriveRescue.h"
#include "utils/StringTools.h"
#include "utils/logger.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <malloc.h>
#include <mocha/fsa.h>
#include <sys/stat.h>

namespace {
    constexpr uint64_t REPAIR_WUD_SIZE   = 0x5D3A00000ULL;
    constexpr uint64_t REPAIR_SPLIT_SIZE = 0x80000000ULL;
    // Attempts per sector. Every failed read brings the console closer to DIRTY_DISC.
    constexpr uint32_t ATTEMPTS_PER_SECTOR = 2;
    // After this many unreadable sectors in a row, check if the drive still reads anything at all.
    constexpr uint32_t CHECK_DRIVE_AFTER_FAILS = 16;
    // ... and skip the rest of that damaged range (it stays in the list for the next repair).
    constexpr uint32_t SKIP_RANGE_AFTER_FAILS = 32;

    bool isDatedLogName(const char *name) {
        // 2026-12-26-21-33-37.txt or 2026-12-27-10-00-00-repair.txt
        int y, mo, d;
        auto len = strlen(name);
        return len > 4 && strcmp(name + len - 4, ".txt") == 0 && sscanf(name, "%4d-%2d-%2d-", &y, &mo, &d) == 3;
    }
} // namespace

RepairState::RepairState(eDumpTarget pTargetDevice) : targetDevice(pTargetDevice) {
    gBlockHomeButton = true;
    startTicks       = OSGetTime();
}

RepairState::~RepairState() {
    openPart.reset();
    if (oddFd >= 0) {
        FSAEx_RawCloseEx(gFSAClientHandle, oddFd);
    }
    free(sectorBuf);
    gBlockHomeButton = false;
}

std::string RepairState::getDumpFolder() const {
    const char *base = targetDevice == TARGET_NTFS ? "ntfs0:/" : "fs:/vol/external01/";
    return string_format("%swudump/%s", base, discId.data());
}

bool RepairState::loadSkippedSectors() {
    const auto folder = getDumpFolder();

    // The dump: game.wud or game.wud.part01, part02, ...
    struct stat st {};
    if (stat((folder + "/game.wud").c_str(), &st) == 0 && (uint64_t) st.st_size >= REPAIR_WUD_SIZE) {
        splitFile = false;
        dumpPath  = folder + "/game.wud";
    } else {
        uint64_t total = 0;
        for (int32_t part = 1; part < 100; part++) {
            if (stat(string_format("%s/game.wud.part%02d", folder.c_str(), part).c_str(), &st) != 0) {
                break;
            }
            total += (uint64_t) st.st_size;
        }
        if (total < REPAIR_WUD_SIZE) {
            errorMessage = "No complete game.wud (or game.wud.partXX) found in\n" + folder +
                           "\nRepair only works for .wud dumps that were finished.";
            return false;
        }
        splitFile = true;
        dumpPath  = folder + "/game.wud";
    }

    // The newest log file tells us which sectors are missing.
    std::string newest;
    if (DIR *dir = opendir(folder.c_str())) {
        while (auto *entry = readdir(dir)) {
            if (isDatedLogName(entry->d_name) && std::string(entry->d_name) > newest) {
                newest = entry->d_name;
            }
        }
        closedir(dir);
    }
    if (newest.empty()) {
        errorMessage = "No WUDD log file found in\n" + folder;
        return false;
    }
    logPath = folder + "/" + newest;

    FILE *f = fopen(logPath.c_str(), "r");
    if (!f) {
        errorMessage = "Failed to open " + logPath;
        return false;
    }
    char line[512];
    sectorsToRepair.clear();
    while (fgets(line, sizeof(line), f)) {
        unsigned long long from = 0, to = 0;
        const char *p = strstr(line, "sector ");
        if (p && sscanf(p, "sector %llu-%llu (", &from, &to) == 2 && to >= from && to < REPAIR_WUD_SIZE / SECTOR_SIZE) {
            for (auto s = from; s <= to; s++) {
                sectorsToRepair.push_back(s);
            }
        }
    }
    fclose(f);
    std::sort(sectorsToRepair.begin(), sectorsToRepair.end());
    sectorsToRepair.erase(std::unique(sectorsToRepair.begin(), sectorsToRepair.end()), sectorsToRepair.end());
    return true;
}

bool RepairState::writeSector(uint64_t sector, const void *data) {
    const uint64_t offset = sector * SECTOR_SIZE;
    int32_t partIndex     = splitFile ? (int32_t) (offset / REPAIR_SPLIT_SIZE) : 0;
    uint64_t inner        = splitFile ? offset % REPAIR_SPLIT_SIZE : offset;
    if (partIndex != openPartIndex || !openPart || !openPart->isOpen()) {
        openPart.reset();
        openPartIndex   = -1;
        const auto path = splitFile ? string_format("%s.part%02d", dumpPath.c_str(), partIndex + 1) : dumpPath;
        // ReadWrite: the file must exist and is NOT truncated.
        openPart = std::make_unique<CFile>(path, CFile::ReadWrite);
        if (!openPart->isOpen()) {
            DEBUG_FUNCTION_LINE_ERR("Failed to open %s", path.c_str());
            openPart.reset();
            return false;
        }
        openPartIndex = partIndex;
    }
    if (openPart->seek((int64_t) inner, SEEK_SET) < 0) {
        return false;
    }
    return openPart->write((const uint8_t *) data, SECTOR_SIZE) == (int32_t) SECTOR_SIZE;
}

bool RepairState::saveLog() {
    openPart.reset(); // make sure everything is written
    OSCalendarTime tm;
    OSTicksToCalendarTime(OSGetTime(), &tm);
    const auto name = string_format("%04d-%02d-%02d-%02d-%02d-%02d-repair.txt", tm.tm_year, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    const auto path = getDumpFolder() + "/" + name;
    FILE *f         = fopen(path.c_str(), "w");
    if (!f) {
        return false;
    }
    // Everything that is still missing: still broken + not tried yet.
    std::vector<uint64_t> remaining = stillBroken;
    for (size_t i = currentIndex; i < sectorsToRepair.size(); i++) {
        remaining.push_back(sectorsToRepair[i]);
    }
    std::sort(remaining.begin(), remaining.end());

    fprintf(f, "-WUDD Rescue repair log-\n");
    fprintf(f, "Disc ID: %s\n", discId.data());
    fprintf(f, "Based on: %s\n", logPath.substr(logPath.find_last_of('/') + 1).c_str());
    fprintf(f, "Sectors to repair: %u\n", (unsigned) sectorsToRepair.size());
    fprintf(f, "Repaired (read successfully now): %u\n", (unsigned) repairedCount);
    fprintf(f, "Drive wake-ups / re-opens: %u\n", (unsigned) driveWakeUps);
    if (driveDead) {
        fprintf(f, "The drive stopped responding, the repair was interrupted.\n");
    }
    fprintf(f, "\n--Rescue info--\n");
    fprintf(f, "Skipped (unreadable) sectors: %u (%.2f MiB)\n", (unsigned) remaining.size(), remaining.size() * (SECTOR_SIZE / 1024.0 / 1024.0));
    if (!remaining.empty()) {
        fprintf(f, "WARNING: This dump is still incomplete!\n");
        fprintf(f, "\nSkipped sectors:\n");
        for (auto &line : DriveRescue::sectorsToRanges(remaining)) {
            fprintf(f, " %s\n", line.c_str());
        }
    } else {
        fprintf(f, "All sectors were repaired, the dump is complete now.\n");
    }
    fclose(f);
    savedLogName = name;
    return true;
}

void RepairState::stopBecauseDriveIsDead() {
    driveDead = true;
    logSaved  = saveLog();
    state     = STATE_DONE;
}

ApplicationState::eSubState RepairState::update(Input *input) {
    if (state == STATE_ERROR || state == STATE_DONE) {
        if (entrySelected(input)) {
            return SUBSTATE_RETURN;
        }
        return SUBSTATE_RUNNING;
    }
    if (state == STATE_OPEN_ODD1) {
        if (FSAEx_RawOpenEx(gFSAClientHandle, "/dev/odd01", &oddFd) >= 0) {
            sectorBuf = memalign(0x100, READ_SECTOR_SIZE);
            if (!sectorBuf) {
                errorMessage = "Out of memory";
                state        = STATE_ERROR;
                return SUBSTATE_RUNNING;
            }
            state = STATE_READ_DISC_INFO;
        } else if (openRetries-- <= 0) {
            errorMessage = "Please insert the Wii U disc you want to repair the dump of.";
            state        = STATE_ERROR;
        }
    } else if (state == STATE_READ_DISC_INFO) {
        if (DriveRescue::readRaw(oddFd, sectorBuf, 1, 0) < 0) {
            errorMessage = "Failed to read the disc. Eject and re-insert it, then try again.";
            state        = STATE_ERROR;
            return SUBSTATE_RUNNING;
        }
        memcpy(discId.data(), sectorBuf, 10);
        discId[10] = '\0';
        state      = STATE_LOAD;
    } else if (state == STATE_LOAD) {
        if (!loadSkippedSectors()) {
            state = STATE_ERROR;
            return SUBSTATE_RUNNING;
        }
        state = STATE_CONFIRM;
    } else if (state == STATE_CONFIRM) {
        if (sectorsToRepair.empty()) {
            if (entrySelected(input) || buttonPressed(input, Input::BUTTON_B)) {
                return SUBSTATE_RETURN;
            }
        } else if (entrySelected(input)) {
            state = STATE_REPAIR;
        } else if (buttonPressed(input, Input::BUTTON_B)) {
            return SUBSTATE_RETURN;
        }
    } else if (state == STATE_REPAIR) {
        if (buttonPressed(input, Input::BUTTON_X)) {
            state = STATE_ABORT_CONFIRMATION;
            return SUBSTATE_RUNNING;
        }
        if (currentIndex >= sectorsToRepair.size()) {
            state = STATE_SAVE;
            return SUBSTATE_RUNNING;
        }
        const auto sector = sectorsToRepair[currentIndex];
        bool ok           = false;
        for (uint32_t attempt = 0; attempt < ATTEMPTS_PER_SECTOR && !ok; attempt++) {
            ok = DriveRescue::readRaw(oddFd, sectorBuf, 1, sector) >= 0;
        }
        if (ok) {
            if (!writeSector(sector, sectorBuf)) {
                errorMessage = "Failed to write to " + dumpPath + "\nThe repair log was saved.";
                saveLog();
                state = STATE_ERROR;
                return SUBSTATE_RUNNING;
            }
            repairedCount++;
            failsInARow    = 0;
            lastGoodSector = sector;
            currentIndex++;
            return SUBSTATE_RUNNING;
        }

        stillBroken.push_back(sector);
        currentIndex++;
        failsInARow++;
        if (failsInARow % CHECK_DRIVE_AFTER_FAILS == 0 && !DriveRescue::probeDrive(oddFd, sector)) {
            // Nothing on the disc is readable anymore: the drive stopped (DIRTY_DISC?).
            driveWakeUps++;
            if (!DriveRescue::wakeDrive(oddFd, lastGoodSector)) {
                stopBecauseDriveIsDead();
                return SUBSTATE_RUNNING;
            }
            // The drive works again, try this sector again.
            stillBroken.pop_back();
            currentIndex--;
            failsInARow = 0;
            return SUBSTATE_RUNNING;
        }
        if (failsInARow >= SKIP_RANGE_AFTER_FAILS) {
            // Big damaged area: don't hammer it, leave the rest of this range for the next repair.
            while (currentIndex < sectorsToRepair.size() && sectorsToRepair[currentIndex] == sectorsToRepair[currentIndex - 1] + 1) {
                stillBroken.push_back(sectorsToRepair[currentIndex]);
                currentIndex++;
            }
            failsInARow = 0;
        }
    } else if (state == STATE_ABORT_CONFIRMATION) {
        if (entrySelected(input)) {
            logSaved = saveLog();
            state    = STATE_DONE;
        } else if (buttonPressed(input, Input::BUTTON_B)) {
            state = STATE_REPAIR;
        }
    } else if (state == STATE_SAVE) {
        logSaved = saveLog();
        state    = STATE_DONE;
    }
    return SUBSTATE_RUNNING;
}

void RepairState::render() {
    WiiUScreen::clearScreen();
    ApplicationState::printHeader();
    WiiUScreen::drawLine("Repair a .wud dump: re-read the skipped sectors");
    WiiUScreen::drawLine();
    if (state == STATE_ERROR) {
        WiiUScreen::drawLine("Error:");
        size_t start = 0;
        while (start <= errorMessage.size()) {
            auto end = errorMessage.find('\n', start);
            if (end == std::string::npos) {
                end = errorMessage.size();
            }
            WiiUScreen::drawLinef("%s", errorMessage.substr(start, end - start).c_str());
            start = end + 1;
        }
        WiiUScreen::drawLine();
        WiiUScreen::drawLine("Press A to return.");
    } else if (state == STATE_OPEN_ODD1 || state == STATE_READ_DISC_INFO || state == STATE_LOAD) {
        WiiUScreen::drawLine("Reading disc information...");
    } else if (state == STATE_CONFIRM) {
        WiiUScreen::drawLinef("Disc: %s", discId.data());
        WiiUScreen::drawLinef("Log:  %s", logPath.substr(logPath.find_last_of('/') + 1).c_str());
        WiiUScreen::drawLine();
        if (sectorsToRepair.empty()) {
            WiiUScreen::drawLine("The newest log lists no skipped sectors, nothing to repair.");
            WiiUScreen::drawLine();
            WiiUScreen::drawLine("Press A to return.");
        } else {
            WiiUScreen::drawLinef("%u skipped sectors (%.2f MiB) will be read again and", (unsigned) sectorsToRepair.size(),
                                  sectorsToRepair.size() * (SECTOR_SIZE / 1024.0f / 1024.0f));
            WiiUScreen::drawLine("written into the existing dump.");
            WiiUScreen::drawLine();
            WiiUScreen::drawLine("Tip: clean the disc first.");
            WiiUScreen::drawLine("Only .wud dumps can be repaired (not .wux).");
            WiiUScreen::drawLine();
            WiiUScreen::drawLine("Press A to start, B to return.");
        }
    } else if (state == STATE_REPAIR || state == STATE_ABORT_CONFIRMATION) {
        WiiUScreen::drawLinef("Disc: %s", discId.data());
        WiiUScreen::drawLinef("Progress: %u / %u sectors", (unsigned) currentIndex, (unsigned) sectorsToRepair.size());
        WiiUScreen::drawLinef("Repaired: %u   Still unreadable: %u", (unsigned) repairedCount, (unsigned) stillBroken.size());
        if (currentIndex < sectorsToRepair.size()) {
            WiiUScreen::drawLinef("Reading sector %" PRIu64, sectorsToRepair[currentIndex]);
        }
        WiiUScreen::drawLine();
        if (state == STATE_ABORT_CONFIRMATION) {
            WiiUScreen::drawLine("Stop the repair? Everything repaired so far is kept.");
            WiiUScreen::drawLine("Press A to stop, B to continue.");
        } else {
            WiiUScreen::drawLine("Press X to stop");
        }
    } else if (state == STATE_SAVE) {
        WiiUScreen::drawLine("Saving log...");
    } else if (state == STATE_DONE) {
        if (driveDead) {
            WiiUScreen::drawLine("The disc drive stopped responding (DIRTY_DISC?).");
            WiiUScreen::drawLine("Everything repaired so far is saved.");
            WiiUScreen::drawLine("Eject and re-insert the disc in the Wii U Menu and start the");
            WiiUScreen::drawLine("repair again, it continues with the sectors that are still missing.");
            WiiUScreen::drawLine();
        } else {
            WiiUScreen::drawLine("Repair finished.");
            WiiUScreen::drawLine();
        }
        WiiUScreen::drawLinef("Repaired: %u sectors", (unsigned) repairedCount);
        const auto remaining = stillBroken.size() + (sectorsToRepair.size() - currentIndex);
        WiiUScreen::drawLinef("Still missing: %u sectors (%.2f MiB)", (unsigned) remaining, remaining * (SECTOR_SIZE / 1024.0f / 1024.0f));
        if (logSaved) {
            WiiUScreen::drawLinef("Log: %s", savedLogName.c_str());
        } else {
            WiiUScreen::drawLine("WARNING: failed to save the log!");
        }
        WiiUScreen::drawLine();
        WiiUScreen::drawLine("Press A to return.");
    }
    ApplicationState::printFooter();
    WiiUScreen::flipBuffers();
}
