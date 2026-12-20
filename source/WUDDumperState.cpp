/****************************************************************************
 * Copyright (C) 2021 Maschell
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 ****************************************************************************/
#include "WUDDumperState.h"

#include "fs/IWUDFileWriter.h"
#include "fs/StubWudFileWriter.h"

#include <WUD/content/WiiUDiscContentsHeader.h>
#include <common/common.h>
#include <fs/FSUtils.h>
#include <malloc.h>
#include <mocha/fsa.h>
#include <mocha/mocha.h>
#include <utils/DriveRescue.h>
#include <utils/StringTools.h>
#include <utils/WiiUScreen.h>
#include <utils/utils.h>

namespace {
    std::string hashToStr(const FileHashes::HashType type) {
        switch (type) {
            case FileHashes::HashType::CRC32:
                return "CRC32";
            case FileHashes::HashType::MD5:
                return "MD5";
            case FileHashes::HashType::SHA1:
                return "SHA1";
            case FileHashes::HashType::SHA256:
                return "SHA256";
            default:
                return "UNKWN";
        }
    }
} // namespace

WUDDumperState::WUDDumperState(WUDDumperState::eDumpTargetFormat pTargetFormat, eDumpTarget pTargetDevice)
    : targetFormat(pTargetFormat), targetDevice(pTargetDevice) {
    this->sectorBufSize = READ_SECTOR_SIZE * READ_NUM_SECTORS;
    this->state         = STATE_OPEN_ODD1;
    gBlockHomeButton    = true;
}

WUDDumperState::~WUDDumperState() {
    if (this->oddFd >= 0) {
        FSAEx_RawCloseEx(gFSAClientHandle, oddFd);
    }
    free(sectorBuf);
    free(emptySector);
    gBlockHomeButton = false;
}

ApplicationState::eSubState WUDDumperState::update(Input *input) {
    const auto getGameKeyPath = [&]() -> std::string {
        return string_format("%swudump/%s/game.key", getPathForDevice(targetDevice).c_str(), getPathNameForDisc().c_str());
    };

    if (this->state == STATE_ERROR) {
        if (entrySelected(input)) {
            return ApplicationState::SUBSTATE_RETURN;
        }
        return ApplicationState::SUBSTATE_RUNNING;
    }
    if (this->state == STATE_OPEN_ODD1) {
        if (this->currentSector > 0) {
            // Re-open the drive in the middle of a dump (e.g. after the user pressed B).
            if (DriveRescue::wakeDrive(this->oddFd, this->lastGoodSector)) {
                this->driveDead             = false;
                this->currentSectorAttempts = 0;
                this->readResult            = 0;
                this->state                 = STATE_DUMP_DISC;
                if (this->autoSkipOnError && this->deathsAtSector >= DriveRescue::MAX_DRIVE_DEATHS_PER_SECTOR &&
                    this->deadAtSector == this->currentSector) {
                    // This sector keeps killing the drive, don't touch it again.
                    this->deathsAtSector = 0;
                    skipSectors(1);
                }
            } else {
                markDriveDead();
                this->state = STATE_WAIT_USER_ERROR_CONFIRM;
            }
            return ApplicationState::SUBSTATE_RUNNING;
        }
        if (this->retryCount-- <= 0) {
            this->state = STATE_PLEASE_INSERT_DISC;
            return ApplicationState::SUBSTATE_RUNNING;
        }
        auto ret = FSAEx_RawOpenEx(gFSAClientHandle, "/dev/odd01", &(this->oddFd));
        if (ret >= 0) {
            if (this->sectorBuf == nullptr) {
                this->sectorBuf = (void *) memalign(0x100, this->sectorBufSize);
                if (this->sectorBuf == nullptr) {
                    DEBUG_FUNCTION_LINE_ERR("ERROR_MALLOC_FAILED");
                    this->setError(ERROR_MALLOC_FAILED);
                    return ApplicationState::SUBSTATE_RUNNING;
                }
            }
            DEBUG_FUNCTION_LINE("Opened /dev/odd01 %d", this->oddFd);
            this->state = STATE_READ_DISC_INFO;
        }
    } else if (this->state == STATE_PLEASE_INSERT_DISC) {
        if (entrySelected(input)) {
            return SUBSTATE_RETURN;
        }
    } else if (this->state == STATE_READ_DISC_INFO) {
        if (FSAEx_RawReadEx(gFSAClientHandle, this->sectorBuf, READ_SECTOR_SIZE, 1, 0, this->oddFd) >= 0) {
            this->discId[10] = '\0';
            memcpy(this->discId.data(), sectorBuf, 10);
            this->state = STATE_READ_DISC_INFO_DONE;
            return ApplicationState::SUBSTATE_RUNNING;
        }

        this->setError(ERROR_READ_FIRST_SECTOR);
        return ApplicationState::SUBSTATE_RUNNING;
    } else if (this->state == STATE_READ_DISC_INFO_DONE) {
        this->state = STATE_DUMP_DISC_KEY;
    } else if (this->state == STATE_DUMP_DISC_KEY) {
        this->dumpStartTicks = OSGetTime();

        // Read the WiiUDiscContentsHeader to determine if we need disckey and if it's the correct one.
        auto res         = FSAEx_RawReadEx(gFSAClientHandle, this->sectorBuf, READ_SECTOR_SIZE, 1, 3, this->oddFd);
        this->hasDiscKey = false;
        memset(this->currentDiscKey.key, 0, sizeof(this->currentDiscKey.key));
        if (res >= 0) {
            if (((uint32_t *) this->sectorBuf)[0] != WiiUDiscContentsHeader::MAGIC) {
                auto discKeyRes = Mocha_ODMGetDiscKey(&this->currentDiscKey);
                if (discKeyRes == MOCHA_RESULT_SUCCESS) {
                    this->hasDiscKey = true;
                }
            }
        }

        if (this->hasDiscKey && targetFormat != DUMP_STUB) {
            if (!FSUtils::CreateSubfolder(string_format("%swudump/%s", getPathForDevice(targetDevice).c_str(), getPathNameForDisc().c_str()).c_str())) {
                setError(ERROR_WRITE_FAILED);
                return SUBSTATE_RUNNING;
            }
            if (!FSUtils::saveBufferToFile(getGameKeyPath().c_str(), this->currentDiscKey.key, 16)) {
                setError(ERROR_WRITE_FAILED);
                return SUBSTATE_RUNNING;
            }
        }
        this->state = STATE_DUMP_DISC_START;
    } else if (this->state == STATE_DUMP_DISC_START) {
        if (!FSUtils::CreateSubfolder(string_format("%swudump/%s", getPathForDevice(targetDevice).c_str(), getPathNameForDisc().c_str()).c_str())) {
            setError(ERROR_WRITE_FAILED);
            return ApplicationState::SUBSTATE_RUNNING;
        }
        if (!this->resumeChecked && targetFormat != DUMP_STUB) {
            // Is there an unfinished dump of this disc we could continue?
            this->resumeChecked = true;
            auto resumeOpt      = ResumeState::loadWud(getResumeFilePath());
            if (resumeOpt && resumeOpt->format == (uint32_t) targetFormat && resumeOpt->discId == std::string((char *) &discId[0]) &&
                resumeOpt->currentSector > 0 && resumeOpt->currentSector < (WUD_FILE_SIZE / SECTOR_SIZE)) {
                // Check that the data the resume file talks about is really on the SD/USB.
                const uint64_t needed = targetFormat == DUMP_AS_WUX ? WUXFileWriter::dataStartOffset(SECTOR_SIZE) + (uint64_t) resumeOpt->wuxWrittenSector * SECTOR_SIZE
                                                                    : resumeOpt->currentSector * SECTOR_SIZE;
                if (ResumeState::dumpFileSize(getDumpFilePath(), targetDevice == TARGET_SD) >= needed) {
                    this->pendingResume = std::move(resumeOpt);
                    this->state         = STATE_RESUME_CONFIRMATION;
                    return ApplicationState::SUBSTATE_RUNNING;
                }
                DEBUG_FUNCTION_LINE_ERR("Resume file found, but the dump file is too small");
            }
        }
        if (!this->resumeChosen) {
            this->pendingResume.reset();
            ResumeState::remove(getResumeFilePath());
        }

        this->skippedSectors.clear();
        if (this->pendingResume && targetFormat == DUMP_AS_WUX) {
            this->fileHandle = std::make_unique<WUXFileWriter>(getDumpFilePath().c_str(), READ_SECTOR_SIZE * WRITE_BUFFER_NUM_SECTORS, SECTOR_SIZE, targetDevice == TARGET_SD,
                                                               (uint32_t) pendingResume->currentSector, pendingResume->wuxWrittenSector, pendingResume->wuxIndexTable);
        } else if (this->pendingResume && targetFormat == DUMP_AS_WUD) {
            auto wudWriter = std::make_unique<WUDFileWriter>(getDumpFilePath().c_str(), READ_SECTOR_SIZE * WRITE_BUFFER_NUM_SECTORS, SECTOR_SIZE, targetDevice == TARGET_SD, true);
            if (wudWriter->isReady() && !wudWriter->resumeAt(pendingResume->currentSector * SECTOR_SIZE)) {
                wudWriter->close();
            }
            this->fileHandle = std::move(wudWriter);
        } else if (targetFormat == DUMP_AS_WUX) {
            this->fileHandle = std::make_unique<WUXFileWriter>(string_format("%swudump/%s/game.wux", getPathForDevice(targetDevice).c_str(), getPathNameForDisc().c_str()).c_str(), READ_SECTOR_SIZE * WRITE_BUFFER_NUM_SECTORS,
                                                               SECTOR_SIZE, targetDevice == TARGET_SD);
        } else if (targetFormat == DUMP_AS_WUD) {
            this->fileHandle = std::make_unique<WUDFileWriter>(string_format("%swudump/%s/game.wud", getPathForDevice(targetDevice).c_str(), getPathNameForDisc().c_str()).c_str(), READ_SECTOR_SIZE * WRITE_BUFFER_NUM_SECTORS,
                                                               SECTOR_SIZE, targetDevice == TARGET_SD);
        } else if (targetFormat == DUMP_STUB) {
            this->fileHandle = std::make_unique<StubWudFileWriter>();
        }
        wudFileHashes.reset();
        if (!this->fileHandle->isReady()) {
            DEBUG_FUNCTION_LINE_ERR("File is not ready.");
            this->setError(ERROR_FILE_OPEN_FAILED);
            return ApplicationState::SUBSTATE_RUNNING;
        }

        this->state                 = STATE_DUMP_DISC;
        this->totalSectorCount      = (WUD_FILE_SIZE / SECTOR_SIZE);
        this->currentSector         = 0;
        this->writtenSectors        = 0;
        this->retryCount            = 10;
        this->singleSectorModeUntil = 0;
        this->currentSectorAttempts = 0;
        this->consecutiveBadSectors = 0;
        this->recoveredSectors      = 0;
        this->driveWakeUps          = 0;
        this->driveDead             = false;
        this->lastGoodSector        = 0;
        this->deadAtSector          = 0;
        this->deathsAtSector        = 0;
        this->logFileName           = "";
        this->logFileSaved          = false;
        this->resumed               = false;
        this->lastResumeSaveSector  = 0;
        if (this->pendingResume) {
            // Continue where the last dump stopped.
            this->resumed              = true;
            this->currentSector        = pendingResume->currentSector;
            this->writtenSectors       = (int32_t) pendingResume->writtenSectors;
            this->recoveredSectors     = pendingResume->recoveredSectors;
            this->driveWakeUps         = pendingResume->driveWakeUps;
            this->skippedSectors       = pendingResume->skippedSectors;
            this->lastGoodSector       = this->currentSector - 1;
            this->lastResumeSaveSector = this->currentSector;
            this->pendingResume.reset();
            // Jump over the spot that blocked the drive last time (filled with 0's).
            uint32_t toSkip = this->resumeSkipSectors;
            while (toSkip > 0 && this->currentSector < this->totalSectorCount && this->state == STATE_DUMP_DISC) {
                const uint32_t chunk = toSkip < DriveRescue::FAST_SKIP_MAX ? toSkip : DriveRescue::FAST_SKIP_MAX;
                if (!skipSectors(chunk)) {
                    break;
                }
                toSkip -= chunk;
            }
            this->consecutiveBadSectors     = 0;
            this->badSectorsSinceAliveCheck = 0;
        }
    } else if (this->state == STATE_RESUME_CONFIRMATION) {
        if (buttonPressed(input, Input::BUTTON_Y)) {
            // 0 -> 16 -> 32 -> 64 -> 128 -> 256 MiB -> 0
            constexpr uint32_t MIB = (1024 * 1024) / SECTOR_SIZE;
            if (this->resumeSkipSectors == 0) {
                this->resumeSkipSectors = 16 * MIB;
            } else if (this->resumeSkipSectors >= 256 * MIB) {
                this->resumeSkipSectors = 0;
            } else {
                this->resumeSkipSectors *= 2;
            }
        }
        if (buttonPressed(input, Input::BUTTON_A)) {
            this->resumeChosen = true;
            this->state        = STATE_DUMP_DISC_START;
        } else if (buttonPressed(input, Input::BUTTON_B)) {
            this->resumeChosen = false;
            this->state        = STATE_DUMP_DISC_START;
        }
        return ApplicationState::SUBSTATE_RUNNING;
    } else if (this->state == STATE_DUMP_DISC) {
        if (buttonPressed(input, Input::BUTTON_X)) {
            this->state = STATE_ABORT_CONFIRMATION;
            return ApplicationState::SUBSTATE_RUNNING;
        }
        if (buttonPressed(input, Input::BUTTON_Y)) {
            // Auto-skip can be turned on at any time, not only after the first error.
            this->autoSkipOnError = true;
        }

        if (this->oddFd < 0) {
            // The drive was closed, try to get it back.
            this->driveWakeUps++;
            if (!DriveRescue::wakeDrive(this->oddFd, this->lastGoodSector)) {
                markDriveDead();
                this->state = STATE_WAIT_USER_ERROR_CONFIRM;
                return ApplicationState::SUBSTATE_RUNNING;
            }
            this->driveDead = false;
        }

        // Near damaged areas we read sector-by-sector, so a single bad sector
        // doesn't make a whole 4 MiB block fail.
        const bool singleSectorMode = this->currentSector < this->singleSectorModeUntil;
        const uint64_t remaining    = this->totalSectorCount - this->currentSector;
        const uint32_t numSectors   = singleSectorMode ? 1 : (remaining < READ_NUM_SECTORS ? (uint32_t) remaining : READ_NUM_SECTORS);

        this->readResult = DriveRescue::readRaw(this->oddFd, sectorBuf, numSectors, this->currentSector);
        if (this->readResult >= 0) {
            auto curWrittenSectors = fileHandle->writeSector((const uint8_t *) this->sectorBuf, numSectors);
            if (curWrittenSectors < 0) {
                this->setError(ERROR_WRITE_FAILED);
                return ApplicationState::SUBSTATE_RUNNING;
            }
            wudFileHashes.processHashes(static_cast<const uint8_t *>(this->sectorBuf), numSectors * SECTOR_SIZE);
            if (this->currentSectorAttempts > 0) {
                // This sector failed before, but a retry worked.
                this->recoveredSectors++;
            }
            this->lastGoodSector = this->currentSector + numSectors - 1;
            this->currentSector += numSectors;
            this->writtenSectors += curWrittenSectors;
            this->currentSectorAttempts     = 0;
            this->consecutiveBadSectors     = 0;
            this->badSectorsSinceAliveCheck = 0;
            this->retryCount                = 10;

            if (this->currentSector - this->lastResumeSaveSector >= RESUME_SAVE_EVERY_N_SECTORS && this->currentSector < this->totalSectorCount) {
                saveResumeInfo();
            }
            finishDumpIfDone();
            return ApplicationState::SUBSTATE_RUNNING;
        }

        // ---- Read error ----
        if (!singleSectorMode) {
            // A block of sectors failed. Don't give up on the whole block,
            // read it again sector-by-sector to find the actual bad sector(s).
            // The drive stays open, no data is skipped here.
            this->singleSectorModeUntil = this->currentSector + numSectors + DriveRescue::SINGLE_SECTOR_TAIL;
            this->currentSectorAttempts = 0;
            this->readResult            = 0;
            return ApplicationState::SUBSTATE_RUNNING;
        }

        this->currentSectorAttempts++;
        const bool firstBadSectorOfArea = this->consecutiveBadSectors == 0;
        const uint32_t maxAttempts      = firstBadSectorOfArea ? DriveRescue::RETRIES_FIRST_BAD_SECTOR : DriveRescue::RETRIES_IN_BAD_AREA;

        if (this->currentSectorAttempts < maxAttempts) {
            // Try again. Before the 2nd attempt make sure the drive is still spinning.
            if (this->currentSectorAttempts + 1 == DriveRescue::WAKE_BEFORE_ATTEMPT &&
                (firstBadSectorOfArea || (this->consecutiveBadSectors % DriveRescue::WAKE_EVERY_N_BAD_SECTORS) == 0)) {
                this->driveWakeUps++;
                if (!DriveRescue::wakeDrive(this->oddFd, this->lastGoodSector)) {
                    markDriveDead();
                    this->state = STATE_WAIT_USER_ERROR_CONFIRM;
                }
            }
            this->readResult = 0;
            return ApplicationState::SUBSTATE_RUNNING;
        }

        // The sector is unreadable. Make sure the drive is still alive before we continue,
        // so the next sector isn't "unreadable" just because the disc stopped spinning.
        if (firstBadSectorOfArea || (this->consecutiveBadSectors % DriveRescue::WAKE_EVERY_N_BAD_SECTORS) == 0) {
            this->driveWakeUps++;
            if (!DriveRescue::wakeDrive(this->oddFd, this->lastGoodSector)) {
                markDriveDead();
                this->state = STATE_WAIT_USER_ERROR_CONFIRM;
                return ApplicationState::SUBSTATE_RUNNING;
            }
        }

        if (this->autoSkipOnError) {
            if (this->badSectorsSinceAliveCheck >= DriveRescue::ALIVE_CHECK_EVERY_N_BAD_SECTORS) {
                this->badSectorsSinceAliveCheck = 0;
                if (!DriveRescue::probeDrive(this->oddFd, this->currentSector)) {
                    // Nothing on the whole disc is readable -> the drive stopped, the disc isn't damaged here.
                    this->driveWakeUps++;
                    if (!DriveRescue::wakeDrive(this->oddFd, this->currentSector)) {
                        markDriveDead();
                        this->state = STATE_WAIT_USER_ERROR_CONFIRM;
                        return ApplicationState::SUBSTATE_RUNNING;
                    }
                    // The drive works again: read the current sector again instead of skipping it.
                    this->currentSectorAttempts = 0;
                    this->readResult            = 0;
                    return ApplicationState::SUBSTATE_RUNNING;
                }
            }
            uint32_t toSkip = 1;
            if (this->consecutiveBadSectors >= DriveRescue::FAST_SKIP_THRESHOLD) {
                // Big damaged area: skip faster.
                toSkip = this->consecutiveBadSectors < DriveRescue::FAST_SKIP_MAX ? this->consecutiveBadSectors : DriveRescue::FAST_SKIP_MAX;
            }
            skipSectors(toSkip);
        } else {
            this->state = STATE_WAIT_USER_ERROR_CONFIRM;
        }
        return ApplicationState::SUBSTATE_RUNNING;
    } else if (this->state == STATE_ABORT_CONFIRMATION) {
        if (buttonPressed(input, Input::BUTTON_B)) {
            this->state = STATE_DUMP_DISC;
            return ApplicationState::SUBSTATE_RUNNING;
        }
        proccessMenuNavigationX(input, 2);
        if (buttonPressed(input, Input::BUTTON_A)) {
            if (selectedOptionX == 0) {
                this->state = STATE_DUMP_DISC;
                return ApplicationState::SUBSTATE_RUNNING;
            } else {
                // Keep the files and remember the position, so the dump can be continued later.
                saveResumeInfo();
                return ApplicationState::SUBSTATE_RETURN;
            }
        }
    } else if (this->state == STATE_WAIT_USER_ERROR_CONFIRM) {
        if (this->driveDead) {
            // The drive doesn't respond at all, skipping makes no sense.
            // Try again automatically after a few seconds, or right away with B.
            const auto deadMs = OSTicksToMilliseconds(OSGetTime() - this->driveDeadSince);
            if (buttonPressed(input, Input::BUTTON_B) || deadMs >= DriveRescue::AUTO_RETRY_DEAD_DRIVE_MS) {
                this->readResult = 0;
                this->state      = STATE_OPEN_ODD1;
            } else if (buttonPressed(input, Input::BUTTON_Y)) {
                this->autoSkipOnError = true;
            } else if (buttonPressed(input, Input::BUTTON_X)) {
                this->state = STATE_ABORT_CONFIRMATION;
            }
            return ApplicationState::SUBSTATE_RUNNING;
        }
        if (buttonPressed(input, Input::BUTTON_A)) {
            this->state = STATE_DUMP_DISC;
            skipSectors(1);
        } else if (buttonPressed(input, Input::BUTTON_Y)) {
            this->autoSkipOnError = true;
            this->state           = STATE_DUMP_DISC;
            skipSectors(1);
        } else if (buttonPressed(input, Input::BUTTON_B)) {
            this->currentSectorAttempts = 0;
            this->readResult            = 0;
            this->state                 = STATE_DUMP_DISC;
        } else if (buttonPressed(input, Input::BUTTON_X)) {
            this->state = STATE_ABORT_CONFIRMATION;
            return ApplicationState::SUBSTATE_RUNNING;
        }
    } else if (this->state == STATE_DUMP_DISC_DONE_SAVING_REPORT) {
        WuddLog log;
        OSCalendarTime startTimeCalendar;
        OSTicksToCalendarTime(this->dumpStartTicks, &startTimeCalendar);
        log.startDatetime   = startTimeCalendar;
        log.targetFormat    = this->targetFormat;
        log.wuddVersion     = VERSION_STR " " VERSION_EXTRA;
        const auto curTime  = OSGetTime();
        const auto dumpTime = OSTicksToMilliseconds(curTime - dumpStartTicks);
        log.durationSeconds = static_cast<uint32_t>(dumpTime / 1000);

        if (!this->resumed) {
            // A continued dump only hashed the second half, those hashes would be wrong.
            log.disc.hashes = this->wudFileHashes.getHashes();
        }
        log.disc.resumed = this->resumed;

        if (this->discId[0] != '\0') {
            log.disc.discIdOpt = std::string((char *) &discId[0]);
        } else {
            log.disc.discIdOpt = {};
        }

        log.disc.sizeBytes = this->currentSector * SECTOR_SIZE;
        log.disc.filepaths = this->fileHandle->getPaths();

        OSCalendarTime tm;
        OSTicksToCalendarTime(this->dumpStartTicks, &tm);
        const auto filename = string_format("%swudump/%s/%04d-%02d-%02d-%02d-%02d-%02d.txt", getPathForDevice(targetDevice).c_str(), getPathNameForDisc().c_str(),
                                            tm.tm_year, tm.tm_mon + 1, tm.tm_mday,
                                            tm.tm_hour, tm.tm_min, tm.tm_sec);

        log.disc.skippedSectors   = this->skippedSectors;
        log.disc.recoveredSectors = this->recoveredSectors;
        log.disc.driveWakeUps     = this->driveWakeUps;

        if (this->hasDiscKey) {
            FileHashes hashes;
            hashes.processHashes(this->currentDiscKey.key, sizeof(this->currentDiscKey.key));
            hashes.finalize();

            log.discKeyOpt = KeyInfo{
                    .filepath  = getGameKeyPath(),
                    .sizeBytes = 16,
                    .hashes    = hashes.getHashes()};
        } else {
            log.discKeyOpt = {};
        }
        this->logFileName = filename;
        StringTools::ReplaceStringInPlace(this->logFileName, "fs:/vol/external01", "sd:");
        this->logFileSaved = writeLogFile(filename.c_str(), log);

        this->state = STATE_DUMP_DISC_DONE;
        return ApplicationState::SUBSTATE_RUNNING;
    } else if (this->state == STATE_DUMP_DISC_DONE) {
        if (entrySelected(input)) {
            return SUBSTATE_RETURN;
        }

        return ApplicationState::SUBSTATE_RUNNING;
    }
    return ApplicationState::SUBSTATE_RUNNING;
}

void WUDDumperState::render() {
    const auto modeStr = [&]() -> const char * {
        switch (this->targetFormat) {
            case DUMP_AS_WUX:
            case DUMP_AS_WUD:
                break;
            case DUMP_STUB:
                return "Hashing";
        }
        return "Dumping";
    };
    WiiUScreen::clearScreen();
    ApplicationState::printHeader();
    if (this->state == STATE_ERROR) {
        WiiUScreen::drawLine();
        WiiUScreen::drawLinef("Error:       %s", ErrorMessage().c_str());
        WiiUScreen::drawLinef("Description: %s", ErrorDescription().c_str());
        WiiUScreen::drawLine();
        WiiUScreen::drawLine();
        WiiUScreen::drawLine("Press A to return.");
    } else if (this->state == STATE_RESUME_CONFIRMATION) {
        WiiUScreen::drawLinef("%s: %s", modeStr(), getPathNameForDisc().c_str());
        WiiUScreen::drawLine();
        if (this->pendingResume) {
            const float doneMiB = this->pendingResume->currentSector * (READ_SECTOR_SIZE / 1024.0f / 1024.0f);
            WiiUScreen::drawLinef("Found an unfinished dump of this disc (%.2f MiB / %.2f MiB, %.1f %%).", doneMiB, WUD_FILE_SIZE / 1024.0f / 1024.0f,
                                  this->pendingResume->currentSector / (WUD_FILE_SIZE / READ_SECTOR_SIZE * 1.0f) * 100.0f);
            WiiUScreen::drawLinef("Skipped sectors so far: %u", (uint32_t) this->pendingResume->skippedSectors.size());
        }
        WiiUScreen::drawLine();
        WiiUScreen::drawLine("Press A to continue the unfinished dump");
        WiiUScreen::drawLinef("Press Y to jump ahead when continuing: %u MiB", this->resumeSkipSectors * (SECTOR_SIZE / 1024) / 1024);
        WiiUScreen::drawLine("  (if the drive got stuck right there again; the jumped part is filled with 0's)");
        WiiUScreen::drawLine("Press B to start over (the old dump will be overwritten)");
        WiiUScreen::drawLine();
        WiiUScreen::drawLine("Note: a continued dump has no MD5/SHA1 hashes of the whole disc.");
    } else if (this->state == STATE_OPEN_ODD1) {
        WiiUScreen::drawLine("Open /dev/odd01");
    } else if (this->state == STATE_PLEASE_INSERT_DISC) {
        WiiUScreen::drawLine("Please insert a Wii U disc and try again.\n\nPress A to return");
    } else if (this->state == STATE_DUMP_DISC_KEY) {
        WiiUScreen::drawLine("Read disc key");
    } else if (this->state == STATE_READ_DISC_INFO) {
        WiiUScreen::drawLine("Read disc information");
    } else if (this->state == STATE_READ_DISC_INFO_DONE) {
        WiiUScreen::drawLinef("%s: %s", modeStr(), getPathNameForDisc().c_str());
    } else if (this->state == STATE_DUMP_DISC_START || this->state == STATE_DUMP_DISC || this->state == STATE_WAIT_USER_ERROR_CONFIRM) {
        WiiUScreen::drawLinef("%s: %s", modeStr(), getPathNameForDisc().c_str());

        float percent = this->currentSector / (WUD_FILE_SIZE / READ_SECTOR_SIZE * 1.0f) * 100.0f;
        WiiUScreen::drawLinef("Progress: %0.2f MiB / %5.2f MiB (%2.1f %%)", this->currentSector * (READ_SECTOR_SIZE / 1024.0f / 1024.0f), WUD_FILE_SIZE / 1024.0f / 1024.0f, percent);
        if (targetFormat == DUMP_AS_WUX) {
            WiiUScreen::drawLinef("Written %0.2f MiB. Compression ratio 1:%0.2f", writtenSectors * (READ_SECTOR_SIZE / 1024.0f / 1024.0f),
                                  1.0f / (writtenSectors / (float) this->currentSector));
        }

        if (this->state == STATE_WAIT_USER_ERROR_CONFIRM) {
            WiiUScreen::drawLine();
            if (this->driveDead || this->oddFd < 0) {
                WiiUScreen::drawLine("The disc drive is not responding (disc stopped spinning?).");
                WiiUScreen::drawLinef("Drive state: %s", DriveRescue::odmDriveStateName(DriveRescue::lastDriveState()));
                const auto deadMs  = OSTicksToMilliseconds(OSGetTime() - this->driveDeadSince);
                const auto leftSec = deadMs >= DriveRescue::AUTO_RETRY_DEAD_DRIVE_MS ? 0 : (uint32_t) ((DriveRescue::AUTO_RETRY_DEAD_DRIVE_MS - deadMs + 999) / 1000);
                WiiUScreen::drawLinef("Trying to wake it up automatically in %u s (press B to try now).", leftSec);
                WiiUScreen::drawLine("If that doesn't help: eject and re-insert the disc.");
                if (!this->autoSkipOnError) {
                    WiiUScreen::drawLine("Press Y to activate auto-skip mode");
                }
            } else {
                WiiUScreen::drawLinef("Sector %llu is unreadable (error %d, tried %u times)", this->currentSector, this->readResult, this->currentSectorAttempts);
                WiiUScreen::drawLine();
                WiiUScreen::drawLine("Press A to skip this sector (will be replaced by 0's)");
                WiiUScreen::drawLine("Press Y to activate auto-skip mode");
                WiiUScreen::drawLine("Press B to try again");
            }
        } else if (this->currentSector < this->singleSectorModeUntil) {
            WiiUScreen::drawLine();
            if (this->currentSectorAttempts > 0) {
                WiiUScreen::drawLinef("Rescue mode: re-reading sector %llu (attempt %u)", this->currentSector, this->currentSectorAttempts + 1);
            } else {
                WiiUScreen::drawLinef("Rescue mode: reading sector-by-sector near damaged area");
            }
            if (this->consecutiveBadSectors > 0) {
                WiiUScreen::drawLinef("Current damaged area: %u sectors", this->consecutiveBadSectors);
            } else {
                WiiUScreen::drawLine();
            }
        } else {
            OSTime curTime       = OSGetTime();
            float remaining      = (WUD_FILE_SIZE - (READ_SECTOR_SIZE * this->currentSector)) / 1024.0f / 1024.0f;
            float curSpeed       = READ_SECTOR_SIZE * ((this->currentSector / 1000.0f) / OSTicksToMilliseconds(curTime - dumpStartTicks));
            int32_t remainingSec = remaining / curSpeed;
            int32_t minutes      = (remainingSec / 60) % 60;
            int32_t seconds      = remainingSec % 60;
            int32_t hours        = remainingSec / 3600;

            WiiUScreen::drawLinef("Speed: %.2f MiB/s ETA: %02dh %02dm %02ds", curSpeed, hours, minutes, seconds);
        }

        WiiUScreen::drawLine();
        if (!this->skippedSectors.empty() || this->recoveredSectors > 0) {
            WiiUScreen::drawLinef("Skipped: %d sectors (%.2f MiB)  Recovered by retry: %u", this->skippedSectors.size(),
                                  this->skippedSectors.size() * (READ_SECTOR_SIZE / 1024.0f / 1024.0f), this->recoveredSectors);
            WiiUScreen::drawLine();
        }
        if (this->autoSkipOnError) {
            WiiUScreen::drawLine("Auto-skip mode is active");
            WiiUScreen::drawLinef("Press X to abort");
        } else {
            WiiUScreen::drawLinef("Press Y to activate auto-skip mode, X to abort");
        }
    } else if (this->state == STATE_ABORT_CONFIRMATION) {
        WiiUScreen::drawLinef("Do you really want to abort the disc dumping?");
        WiiUScreen::drawLinef("");
        if (selectedOptionX == 0) {
            WiiUScreen::drawLinef("> Continue dumping     Abort dumping");
        } else {
            WiiUScreen::drawLinef("  Continue dumping   > Abort dumping");
        }
    } else if (this->state == STATE_DUMP_DISC_DONE_SAVING_REPORT) {
        WiiUScreen::drawLine("Dumping done! Saving logs...");
    } else if (this->state == STATE_DUMP_DISC_DONE) {
        if (targetFormat == DUMP_STUB) {
            WiiUScreen::drawLinef("Hashing done! Press A to continue.");
        } else {
            WiiUScreen::drawLinef("Dumping done! Press A to continue");
        }

        WiiUScreen::drawLine();
        if (!this->skippedSectors.empty()) {
            WiiUScreen::drawLinef("WARNING: %d unreadable sectors were filled with 0's!", this->skippedSectors.size());
            WiiUScreen::drawLine("The dump is incomplete. Details are in the log file.");
            WiiUScreen::drawLine();
        }
        if (this->recoveredSectors > 0) {
            WiiUScreen::drawLinef("%u sectors were recovered by re-reading.", this->recoveredSectors);
            WiiUScreen::drawLine();
        }

        if (logFileSaved) {
            WiiUScreen::drawLinef("Log saved:");
            WiiUScreen::drawLinef("%s", logFileName.c_str());
            WiiUScreen::drawLine();
        }

        if (this->resumed) {
            WiiUScreen::drawLine("This dump was continued after a restart,");
            WiiUScreen::drawLine("so no hashes of the whole disc are available.");
        } else {
            WiiUScreen::drawLinef("Hashes of uncompressed wud:");
        }
        for (const auto &[fst, snd] : (this->resumed ? std::map<FileHashes::HashType, std::string>{} : this->wudFileHashes.getHashes())) {
            if (fst != FileHashes::HashType::SHA256) {
                WiiUScreen::drawLinef("%s: \t %s", hashToStr(fst).c_str(), snd.c_str());
            } else {
                WiiUScreen::drawLinef("%s:", hashToStr(fst).c_str());
                WiiUScreen::drawLinef(" %s", snd.c_str());
            }
        }
    }

    ApplicationState::printFooter();
    WiiUScreen::flipBuffers();
}

bool WUDDumperState::finishDumpIfDone() {
    if (this->currentSector < this->totalSectorCount) {
        return false;
    }
    this->state = STATE_DUMP_DISC_DONE_SAVING_REPORT;
    if (!this->fileHandle->finalize()) {
        DEBUG_FUNCTION_LINE_ERR("Final flush failed");
        this->setError(ERROR_WRITE_FAILED);
        return true;
    }
    this->wudFileHashes.finalize();
    ResumeState::remove(getResumeFilePath());
    return true;
}

std::string WUDDumperState::getDumpFilePath() {
    return string_format("%swudump/%s/game.%s", getPathForDevice(targetDevice).c_str(), getPathNameForDisc().c_str(), targetFormat == DUMP_AS_WUX ? "wux" : "wud");
}

std::string WUDDumperState::getResumeFilePath() {
    return string_format("%swudump/%s/resume-%s.bin", getPathForDevice(targetDevice).c_str(), getPathNameForDisc().c_str(), targetFormat == DUMP_AS_WUX ? "wux" : "wud");
}

void WUDDumperState::saveResumeInfo() {
    if (targetFormat == DUMP_STUB || !this->fileHandle || this->currentSector == 0 || this->currentSector >= this->totalSectorCount) {
        return;
    }
    if (!this->fileHandle->flushToDisk()) {
        DEBUG_FUNCTION_LINE_ERR("Failed to flush before saving resume info");
        return;
    }
    ResumeState::WudResume info;
    info.format                = (uint32_t) targetFormat;
    info.discId                = std::string((char *) &discId[0]);
    info.currentSector         = this->currentSector;
    info.writtenSectors        = (uint64_t) this->writtenSectors;
    info.recoveredSectors      = this->recoveredSectors;
    info.driveWakeUps          = this->driveWakeUps;
    info.skippedSectors        = this->skippedSectors;
    const uint32_t *indexTable = nullptr;
    uint32_t indexCount        = 0;
    if (targetFormat == DUMP_AS_WUX) {
        auto *wux             = static_cast<WUXFileWriter *>(this->fileHandle.get());
        info.wuxWrittenSector = wux->getWrittenSector();
        indexTable            = wux->getIndexTable();
        indexCount            = wux->getCurrentSector();
        if (indexCount != this->currentSector) {
            DEBUG_FUNCTION_LINE_ERR("Sector count mismatch, not saving resume info");
            return;
        }
    }
    if (ResumeState::saveWud(getResumeFilePath(), info, indexTable, indexCount)) {
        this->lastResumeSaveSector = this->currentSector;
    }
}

void WUDDumperState::markDriveDead() {
    if (!this->driveDead) {
        saveResumeInfo();
    }
    this->driveDead      = true;
    this->driveDeadSince = OSGetTime();
    if (this->deadAtSector == this->currentSector) {
        this->deathsAtSector++;
    } else {
        this->deadAtSector   = this->currentSector;
        this->deathsAtSector = 1;
    }
}

bool WUDDumperState::skipSectors(uint32_t count) {
    const uint64_t remaining = this->totalSectorCount - this->currentSector;
    if (count > remaining) {
        count = (uint32_t) remaining;
    }
    if (count == 0) {
        finishDumpIfDone();
        return true;
    }

    if (this->emptySector == nullptr) {
        this->emptySector = memalign(0x100, READ_SECTOR_SIZE * DriveRescue::FAST_SKIP_MAX);
        if (this->emptySector == nullptr) {
            this->setError(ERROR_MALLOC_FAILED);
            return false;
        }
        memset(this->emptySector, 0, READ_SECTOR_SIZE * DriveRescue::FAST_SKIP_MAX);
    }
    if (count > DriveRescue::FAST_SKIP_MAX) {
        count = DriveRescue::FAST_SKIP_MAX;
    }

    auto curWrittenSectors = fileHandle->writeSector((uint8_t *) emptySector, count);
    if (curWrittenSectors < 0) {
        this->setError(ERROR_WRITE_FAILED);
        return false;
    }
    wudFileHashes.processHashes((uint8_t *) emptySector, count * SECTOR_SIZE);

    for (uint32_t i = 0; i < count; i++) {
        this->skippedSectors.push_back(this->currentSector + i);
    }
    this->currentSector += count;
    this->writtenSectors += curWrittenSectors;
    this->consecutiveBadSectors += count;
    this->badSectorsSinceAliveCheck += count;
    this->currentSectorAttempts = 0;
    this->readResult            = 0;
    // Keep reading carefully (sector-by-sector) after a damaged area.
    if (this->singleSectorModeUntil < this->currentSector + DriveRescue::SINGLE_SECTOR_TAIL) {
        this->singleSectorModeUntil = this->currentSector + DriveRescue::SINGLE_SECTOR_TAIL;
    }
    finishDumpIfDone();
    return true;
}

void WUDDumperState::setError(WUDDumperState::eErrorState err) {
    this->state      = STATE_ERROR;
    this->errorState = err;
    //OSEnableHomeButtonMenu(true);
}

std::string WUDDumperState::ErrorMessage() const {
    switch (this->errorState) {
        case ERROR_READ_FIRST_SECTOR:
            return "ERROR_READ_FIRST_SECTOR";
        case ERROR_NONE:
            return "ERROR_NONE";
        case ERROR_FILE_OPEN_FAILED:
            return "ERROR_FILE_OPEN_FAILED";
        case ERROR_MALLOC_FAILED:
            return "ERROR_MALLOC_FAILED";
        case ERROR_WRITE_FAILED:
            return "ERROR_WRITE_FAILED";
        case ERROR_NO_DISC_FOUND:
            return "ERROR_NO_DISC_FOUND";
    }
    return "UNKNOWN_ERROR";
}

std::string WUDDumperState::ErrorDescription() const {
    switch (this->errorState) {
        case ERROR_READ_FIRST_SECTOR:
            return "Failed to read first sector.";
        case ERROR_NONE:
            return "ERROR_NONE";
        case ERROR_FILE_OPEN_FAILED:
            return "Failed to create file \nMake sure to have enough space on the storage device.";
        case ERROR_MALLOC_FAILED:
            return "Failed to allocate data.";
        case ERROR_WRITE_FAILED:
            return "Failed to write the file. \nMake sure to have enough space on the storage device.";
        case ERROR_NO_DISC_FOUND:
            return "Please insert a Wii U disc.";
    }
    return "UNKNOWN_ERROR";
}

std::string WUDDumperState::getPathForDevice(eDumpTarget target) const {
    if (target == TARGET_NTFS) {
        return "ntfs0:/";
    }
    return "fs:/vol/external01/";
}

std::string WUDDumperState::getPathNameForDisc() {
    if (this->discId[0] == '\0') {
        OSCalendarTime tm;
        OSTicksToCalendarTime(this->dumpStartTicks, &tm);
        return string_format("DISC-%04d-%02d-%02d-%02d-%02d-%02d",
                             tm.tm_year, tm.tm_mon + 1, tm.tm_mday,
                             tm.tm_hour, tm.tm_min, tm.tm_sec);
    }
    return std::string((char *) &discId[0]);
}

bool WUDDumperState::writeLogFile(const char *filepath, const WuddLog &log) {
    // Open the file in write mode ("w")
    FILE *file = fopen(filepath, "w");
    if (!file) {
        return false;
    }

    // Write Header
    fprintf(file, "-WUDD log file-\n");
    OSCalendarTime tm = log.startDatetime;
    const auto time   = string_format("%04d-%02d-%02d %02d:%02d:%02d",
                                      tm.tm_year, tm.tm_mon + 1, tm.tm_mday,
                                      tm.tm_hour, tm.tm_min, tm.tm_sec);
    fprintf(file, "Dump start datetime: %s\n", time.c_str());
    fprintf(file, "Duration: %d minutes %d seconds\n", log.durationSeconds / 60, log.durationSeconds % 60);
    fprintf(file, "WUDD version: %s\n\n", log.wuddVersion.c_str());

    fprintf(file, "--Disc info--\n");
    if (!log.disc.filepaths.empty()) {
        fprintf(file, "Filepaths:\n");
        for (const auto &path : log.disc.filepaths) {
            fprintf(file, "\t%s\n", path.c_str());
        }
    } else {
        fprintf(file, "No files written.\n");
    }
    fprintf(file, "Disc ID: %s\n", log.disc.discIdOpt.value_or("-").c_str());
    fprintf(file, "Size of original WUD in bytes: %llu\n", static_cast<unsigned long long>(log.disc.sizeBytes));

    fprintf(file, "Hashes of uncompressed WUD:\n");
    if (log.disc.resumed) {
        fprintf(file, " Not available, the dump was continued after a restart.\n");
    }
    for (const auto &[fst, snd] : log.disc.hashes) {
        fprintf(file, " %s: %s\n", hashToStr(fst).c_str(), snd.c_str());
    }

    if (log.discKeyOpt) {
        fprintf(file, "\n--Disc key info--\n");
        if (log.targetFormat != DUMP_STUB) {
            fprintf(file, "Filename: %s\n", log.discKeyOpt->filepath.c_str());
        }
        fprintf(file, "Size: %lld\n", log.discKeyOpt->sizeBytes);
        fprintf(file, "Hashes:\n");
        for (const auto &[fst, snd] : log.discKeyOpt->hashes) {
            fprintf(file, " %s: %s\n", hashToStr(fst).c_str(), snd.c_str());
        }
    } else {
        fprintf(file, "\n--Disc key info--\n");
        fprintf(file, "No disc key saved\n");
    }

    fprintf(file, "\n--Rescue info--\n");
    fprintf(file, "Sectors recovered by re-reading: %u\n", (unsigned) log.disc.recoveredSectors);
    fprintf(file, "Drive wake-ups / re-opens: %u\n", (unsigned) log.disc.driveWakeUps);
    fprintf(file, "Skipped (unreadable) sectors: %u (%.2f MiB)\n", (unsigned) log.disc.skippedSectors.size(),
            log.disc.skippedSectors.size() * (READ_SECTOR_SIZE / 1024.0 / 1024.0));
    if (!log.disc.skippedSectors.empty()) {
        fprintf(file, "WARNING: This dump is incomplete! The hashes above will NOT match a clean dump.\n");
        fprintf(file, "\nSkipped sectors:\n");
        for (auto &line : DriveRescue::sectorsToRanges(log.disc.skippedSectors)) {
            fprintf(file, " %s\n", line.c_str());
        }
    }

    // Always close the file to flush the buffer and release the handle
    return fclose(file) == 0;
}