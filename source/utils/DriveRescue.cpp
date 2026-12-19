/****************************************************************************
 * WUDD Rescue - helpers for dumping scratched discs
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 ****************************************************************************/
#include "DriveRescue.h"
#include "utils/StringTools.h"
#include "utils/logger.h"

#include <common/common.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <malloc.h>
#include <mocha/fsa.h>

namespace DriveRescue {
    namespace {
        void *getWakeBuffer() {
            static void *wakeBuffer = nullptr;
            if (wakeBuffer == nullptr) {
                wakeBuffer = memalign(0x100, READ_SECTOR_SIZE);
            }
            return wakeBuffer;
        }

        void sleepMs(uint32_t ms) {
            OSSleepTicks(OSMillisecondsToTicks(ms));
        }
    } // namespace

    int32_t readRaw(int32_t fd, void *buffer, uint32_t sectorCount, uint64_t sectorOffset) {
        if (fd < 0) {
            return -1;
        }
        return FSAEx_RawReadEx(gFSAClientHandle, buffer, READ_SECTOR_SIZE, sectorCount, sectorOffset, fd);
    }

    bool reopenDrive(int32_t &fd) {
        if (fd >= 0) {
            FSAEx_RawCloseEx(gFSAClientHandle, fd);
            fd = -1;
        }
        for (uint32_t attempt = 0; attempt < 3; attempt++) {
            // Give the drive time to spin up / recover. 0.5s, 1.5s, 3s
            sleepMs(attempt == 0 ? 500 : (attempt == 1 ? 1500 : 3000));
            int32_t newFd = -1;
            if (FSAEx_RawOpenEx(gFSAClientHandle, "/dev/odd01", &newFd) >= 0) {
                fd = newFd;
                DEBUG_FUNCTION_LINE("Re-opened /dev/odd01 (attempt %d)", attempt + 1);
                return true;
            }
        }
        DEBUG_FUNCTION_LINE_ERR("Failed to re-open /dev/odd01");
        return false;
    }

    bool wakeDrive(int32_t &fd, uint64_t nearSector) {
        auto buffer = getWakeBuffer();
        if (buffer == nullptr) {
            return fd >= 0;
        }
        // Reading a sector close to the current position avoids a long seek.
        // If that doesn't work, fall back to sector 0.
        auto tryRead = [&]() -> bool {
            if (fd < 0) {
                return false;
            }
            if (readRaw(fd, buffer, 1, nearSector) >= 0) {
                return true;
            }
            return nearSector != 0 && readRaw(fd, buffer, 1, 0) >= 0;
        };

        // 1) Keep the drive open and give it time to spin up again on its own.
        //    Closing/re-opening too early seems to make the disc stop completely.
        static const uint32_t readDelaysMs[] = {0, 1500, 4000};
        for (auto delay : readDelaysMs) {
            if (fd < 0) {
                break;
            }
            if (delay > 0) {
                sleepMs(delay);
            }
            if (tryRead()) {
                return true;
            }
        }

        // 2) Re-open the drive and wait longer each time.
        static const uint32_t reopenDelaysMs[] = {3000, 6000, 10000};
        for (uint32_t attempt = 0; attempt < (sizeof(reopenDelaysMs) / sizeof(reopenDelaysMs[0])); attempt++) {
            DEBUG_FUNCTION_LINE_ERR("Drive did not respond, re-opening (attempt %d)", attempt + 1);
            if (fd >= 0) {
                FSAEx_RawCloseEx(gFSAClientHandle, fd);
                fd = -1;
            }
            sleepMs(reopenDelaysMs[attempt]);
            int32_t newFd = -1;
            if (FSAEx_RawOpenEx(gFSAClientHandle, "/dev/odd01", &newFd) < 0) {
                continue;
            }
            fd = newFd;
            // Directly after opening the drive may still be spinning up.
            for (uint32_t i = 0; i < 2; i++) {
                if (tryRead()) {
                    return true;
                }
                sleepMs(2000);
            }
        }
        return false;
    }

    std::vector<std::string> sectorsToRanges(const std::vector<uint64_t> &sectors) {
        std::vector<std::string> result;
        if (sectors.empty()) {
            return result;
        }
        uint64_t start = sectors[0];
        uint64_t prev  = sectors[0];
        auto flush     = [&](uint64_t s, uint64_t e) {
            result.push_back(string_format("sector %llu-%llu (%llu sectors) : bytes 0x%011llX-0x%011llX, filled with 0's",
                                               s, e, (e - s) + 1, s * READ_SECTOR_SIZE, (e + 1) * READ_SECTOR_SIZE));
        };
        for (size_t i = 1; i < sectors.size(); i++) {
            if (sectors[i] == prev + 1) {
                prev = sectors[i];
                continue;
            }
            flush(start, prev);
            start = prev = sectors[i];
        }
        flush(start, prev);
        return result;
    }
} // namespace DriveRescue
