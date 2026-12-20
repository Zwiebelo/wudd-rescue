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
#pragma once

#include "ApplicationState.h"
#include "fs/WUXFileWriter.h"
#include "fs/WriteOnlyFileWithCache.h"
#include "hash/FileHashes.h"
#include "utils/ResumeState.h"

#include <array>
#include <common/common.h>
#include <coreinit/time.h>
#include <input/Input.h>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#define READ_NUM_SECTORS            128
#define WRITE_BUFFER_NUM_SECTORS    128
#define RESUME_SAVE_EVERY_N_SECTORS 8192 // 256 MiB
#define WUD_FILE_SIZE               0x5D3A00000L

class IWUDFileWriter;
class WUDDumperState : public ApplicationState {
public:
    enum eDumpTargetFormat {
        DUMP_AS_WUX,
        DUMP_AS_WUD,
        DUMP_STUB,
    };

    enum eDumpState {
        STATE_ERROR,
        STATE_OPEN_ODD1,
        STATE_PLEASE_INSERT_DISC,
        STATE_READ_DISC_INFO,
        STATE_READ_DISC_INFO_DONE,
        STATE_DUMP_DISC_KEY,
        STATE_DUMP_DISC_START,
        STATE_DUMP_DISC_DONE_SAVING_REPORT,
        STATE_DUMP_DISC_DONE,
        STATE_WAIT_USER_ERROR_CONFIRM,
        STATE_DUMP_DISC,
        STATE_ABORT_CONFIRMATION,
        STATE_RESUME_CONFIRMATION,
    };

    enum eErrorState {
        ERROR_NONE,
        ERROR_READ_FIRST_SECTOR,
        ERROR_FILE_OPEN_FAILED,
        ERROR_MALLOC_FAILED,
        ERROR_WRITE_FAILED,
        ERROR_NO_DISC_FOUND
    };

    struct DiscInfo {
        std::set<std::string> filepaths;
        std::optional<std::string> discIdOpt;
        uint64_t sizeBytes{};
        std::map<FileHashes::HashType, std::string> hashes;
        std::vector<uint64_t> skippedSectors;
        uint32_t recoveredSectors{};
        uint32_t driveWakeUps{};
        bool resumed = false;
    };
    struct KeyInfo {
        std::string filepath;
        uint64_t sizeBytes{};
        std::map<FileHashes::HashType, std::string> hashes;
    };

    struct WuddLog {
        OSCalendarTime startDatetime;
        uint32_t durationSeconds{};
        std::string wuddVersion;
        DiscInfo disc;
        std::optional<KeyInfo> discKeyOpt;
        eDumpTargetFormat targetFormat;
    };

    explicit WUDDumperState(eDumpTargetFormat pTarget, eDumpTarget pTargetDevice);

    ~WUDDumperState() override;

    eDumpState state;
    eDumpTargetFormat targetFormat;
    WUDDumperState::eErrorState errorState = ERROR_NONE;

    void render() override;

    eSubState update(Input *input) override;

    void setError(eErrorState err);

    [[nodiscard]] std::string ErrorMessage() const;

    [[nodiscard]] std::string ErrorDescription() const;

    [[nodiscard]] std::string getPathForDevice(eDumpTarget target) const;

    eDumpTarget targetDevice = TARGET_SD;

    void *sectorBuf = nullptr;

    int readResult = 0;
    int32_t oddFd  = -1;
    int retryCount = 10;
    bool driveDead = false; // the drive didn't respond even after re-opening it

    OSTime dumpStartTicks{};

    std::unique_ptr<IWUDFileWriter> fileHandle = {};

    FileHashes wudFileHashes;

    std::array<uint8_t, 11> discId{};

    uint32_t sectorBufSize{};

    //
    uint64_t currentSector{};
    uint64_t totalSectorCount{};

    //
    std::vector<uint64_t> skippedSectors;
    bool autoSkipOnError = false;

    // --- Rescue mode ---
    // Until this sector we read sector-by-sector instead of 128 at once.
    uint64_t singleSectorModeUntil = 0;
    // Failed attempts for the current sector.
    uint32_t currentSectorAttempts = 0;
    // Unreadable sectors in a row (size of the current damaged area).
    uint32_t consecutiveBadSectors = 0;
    // Sectors that failed at first but could be read on a retry.
    uint32_t recoveredSectors = 0;
    // How often the drive had to be woken up / re-opened.
    uint32_t driveWakeUps = 0;

    // Fills `count` sectors with 0's, starting at currentSector.
    bool skipSectors(uint32_t count);

    void markDriveDead();
    // Last sector that was read successfully (used to wake up the drive without a long seek).
    uint64_t lastGoodSector            = 0;
    OSTime driveDeadSince              = 0;
    uint64_t deadAtSector              = 0;
    uint32_t deathsAtSector            = 0;
    uint32_t badSectorsSinceAliveCheck = 0;

    // --- Resume unfinished dumps ---
    std::string getDumpFilePath();
    std::string getResumeFilePath();
    // Saves the current progress so the dump can be continued after a restart.
    void saveResumeInfo();
    bool resumeChecked = false; // already looked for a resume file
    bool resumeChosen  = false; // the user wants to continue the unfinished dump
    bool resumed       = false; // this dump was continued (hashes are not available)
    std::optional<ResumeState::WudResume> pendingResume;
    uint64_t lastResumeSaveSector = 0;
    uint32_t resumeSkipSectors    = 0; // jump this far ahead when continuing (to get past the spot that blocked the drive)
    // Called after the last sector was handled.
    bool finishDumpIfDone();

    // We need this to calculate the compression ratio.
    int32_t writtenSectors{};

    void *emptySector = nullptr;
    std::string getPathNameForDisc();
    static bool writeLogFile(const char *filepath, const WuddLog &log);
    bool hasDiscKey = false;
    WUDDiscKey currentDiscKey;

    std::string logFileName;
    bool logFileSaved = false;
};