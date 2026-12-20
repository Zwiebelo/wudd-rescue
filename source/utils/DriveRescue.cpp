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
#include <coreinit/ios.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <cstring>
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

        int32_t sLastDriveState = ODM_STATE_UNKNOWN;

        // Sends an ioctl to /dev/odm. buffer is used for input and output.
        bool odmIoctl(uint32_t request, uint32_t *buffer) {
            int odmHandle = IOS_Open("/dev/odm", IOS_OPEN_READ);
            if (odmHandle < 0) {
                DEBUG_FUNCTION_LINE_ERR("Failed to open /dev/odm: %d", odmHandle);
                return false;
            }
            auto res = IOS_Ioctl(odmHandle, request, buffer, 0x14, buffer, 0x20);
            IOS_Close(odmHandle);
            if (res != IOS_ERROR_OK) {
                DEBUG_FUNCTION_LINE_ERR("/dev/odm ioctl 0x%02X failed: %d", request, res);
                return false;
            }
            return true;
        }
    } // namespace

    int32_t odmGetDriveState() {
        __attribute__((aligned(0x40))) uint32_t ioBuffer[0x40 / 4] = {};
        if (!odmIoctl(0x04, ioBuffer)) {
            return ODM_STATE_UNKNOWN;
        }
        sLastDriveState = (int32_t) ioBuffer[0];
        return sLastDriveState;
    }

    int32_t lastDriveState() {
        return sLastDriveState;
    }

    const char *odmDriveStateName(int32_t state) {
        switch (state) {
            case ODM_STATE_NONE:
                return "NONE";
            case ODM_STATE_INITIAL:
                return "INITIAL";
            case ODM_STATE_AUTHENTICATION:
                return "AUTHENTICATION";
            case ODM_STATE_WAIT_FOR_DISC_READY:
                return "WAIT_FOR_DISC_READY";
            case ODM_STATE_CAFE_DISC:
                return "CAFE_DISC (ready)";
            case ODM_STATE_RVL_DISC:
                return "RVL_DISC";
            case ODM_STATE_CLEANING_DISC:
                return "CLEANING_DISC";
            case ODM_STATE_INVALID_DISC:
                return "INVALID_DISC";
            case ODM_STATE_DIRTY_DISC:
                return "DIRTY_DISC";
            case ODM_STATE_NO_DISC:
                return "NO_DISC";
            case ODM_STATE_INVALID_DRIVE:
                return "INVALID_DRIVE";
            case ODM_STATE_FATAL:
                return "FATAL";
            case ODM_STATE_HARD_FATAL:
                return "HARD_FATAL";
            case ODM_STATE_SHUTDOWN:
                return "SHUTDOWN";
            default:
                return "UNKNOWN";
        }
    }

    bool probeDrive(int32_t fd, uint64_t aroundSector) {
        static uint32_t probeCounter = 0;
        auto buffer                  = getWakeBuffer();
        if (fd < 0 || buffer == nullptr) {
            return false;
        }
        // Three different places on the disc, about 2 GiB before/after and 6 GiB after the
        // current position. They change a bit on every call, so the drive can't answer from
        // its cache. If one of them is readable, the drive is really reading the disc.
        static const uint64_t offsets[] = {65536, DISC_SECTOR_COUNT - 65536, 200000};
        for (auto offset : offsets) {
            probeCounter++;
            const uint64_t sector = (aroundSector + offset + (uint64_t) (probeCounter % 64) * 37) % DISC_SECTOR_COUNT;
            if (readRaw(fd, buffer, 1, sector) >= 0) {
                return true;
            }
        }
        DEBUG_FUNCTION_LINE_ERR("Drive probe failed around sector %llu", aroundSector);
        return false;
    }

    void odmSpinUp() {
        __attribute__((aligned(0x40))) uint32_t ioBuffer[0x40 / 4] = {};
        // ODMAwakeMotor
        odmIoctl(0x02, ioBuffer);
        // ODMControlMotor(MOTOR_START)
        memset(ioBuffer, 0, sizeof(ioBuffer));
        ioBuffer[0] = 1;
        odmIoctl(0x05, ioBuffer);
    }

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
        // Don't trust a read of a sector we just read (the drive may answer from its cache
        // even though the disc stopped spinning). probeDrive reads sectors far away instead.
        auto tryRead = [&]() -> bool {
            return probeDrive(fd, nearSector);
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

        // 2) Ask the drive firmware directly to spin the disc up again and wait
        //    until it reports the disc as ready.
        odmSpinUp();
        for (uint32_t waited = 0; waited < 15000; waited += 500) {
            sleepMs(500);
            auto state = odmGetDriveState();
            if (state == ODM_STATE_NO_DISC || state == ODM_STATE_HARD_FATAL || state == ODM_STATE_SHUTDOWN) {
                break;
            }
            if (state == ODM_STATE_CAFE_DISC || state == ODM_STATE_UNKNOWN) {
                if (tryRead()) {
                    return true;
                }
                if (state == ODM_STATE_UNKNOWN && waited >= 4000) {
                    // Can't read the state, don't wait the full time.
                    break;
                }
            } else if (waited > 0 && (waited % 5000) == 0) {
                // Still not ready, kick it again.
                odmSpinUp();
            }
        }

        // 3) Re-open the drive and wait longer each time.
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
            odmSpinUp();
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
