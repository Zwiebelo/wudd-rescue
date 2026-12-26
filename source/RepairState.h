/****************************************************************************
 * WUDD Rescue - repair mode: re-read the skipped sectors of a .wud dump
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 ****************************************************************************/
#pragma once

#include "ApplicationState.h"
#include "common/common.h"
#include "fs/CFile.hpp"
#include <array>
#include <coreinit/time.h>
#include <memory>
#include <string>
#include <vector>

class RepairState : public ApplicationState {
public:
    explicit RepairState(eDumpTarget pTargetDevice);
    ~RepairState() override;

    void render() override;
    eSubState update(Input *input) override;

private:
    enum eState {
        STATE_OPEN_ODD1,
        STATE_READ_DISC_INFO,
        STATE_LOAD,
        STATE_CONFIRM,
        STATE_REPAIR,
        STATE_SAVE,
        STATE_DONE,
        STATE_ABORT_CONFIRMATION,
        STATE_ERROR,
    };

    std::string getDumpFolder() const;
    bool loadSkippedSectors();
    bool writeSector(uint64_t sector, const void *data);
    bool saveLog();
    void stopBecauseDriveIsDead();

    eState state = STATE_OPEN_ODD1;
    eDumpTarget targetDevice;
    std::string errorMessage;

    int32_t oddFd       = -1;
    int32_t openRetries = 10;
    void *sectorBuf     = nullptr;
    std::array<char, 11> discId{};

    // Dump file
    bool splitFile = false;
    std::string dumpPath; // game.wud (or base name for .partXX)
    std::unique_ptr<CFile> openPart;
    int32_t openPartIndex = -1;

    // Work
    std::string logPath;
    std::vector<uint64_t> sectorsToRepair;
    size_t currentIndex = 0;
    std::vector<uint64_t> stillBroken;
    uint32_t repairedCount  = 0;
    uint32_t failsInARow    = 0;
    uint32_t driveWakeUps   = 0;
    bool driveDead          = false;
    uint64_t lastGoodSector = 0;
    std::string savedLogName;
    bool logSaved = false;
    OSTime startTicks{};
};
