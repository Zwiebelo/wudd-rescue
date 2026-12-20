/****************************************************************************
 * WUDD Rescue - helpers for dumping scratched discs
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 ****************************************************************************/
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace DriveRescue {
    // How often a single sector is read before it's considered unreadable.
    // The first bad sector of a damaged area gets more attempts, because
    // scratched sectors are often readable on the 2nd or 3rd try.
    constexpr uint32_t RETRIES_FIRST_BAD_SECTOR = 2;
    // Inside a damaged area (previous sector was unreadable too) we only try
    // twice, otherwise a long scratch takes forever.
    constexpr uint32_t RETRIES_IN_BAD_AREA = 1;
    // Before this attempt the drive is "woken up" (read a known good sector,
    // re-open the drive if needed).
    constexpr uint32_t WAKE_BEFORE_ATTEMPT = 2;
    // Inside a damaged area the drive is woken up every N bad sectors.
    constexpr uint32_t WAKE_EVERY_N_BAD_SECTORS = 16;
    // After a read error we keep reading sector-by-sector for this many
    // sectors, so a nearby damaged sector doesn't kill a whole 4 MiB block.
    constexpr uint32_t SINGLE_SECTOR_TAIL = 64;
    // In auto-skip mode: after this many unreadable sectors in a row we start
    // skipping several sectors at once ...
    constexpr uint32_t FAST_SKIP_THRESHOLD = 4;
    // ... but never more than this many at once (128 * 32 KiB = 4 MiB).
    constexpr uint32_t FAST_SKIP_MAX = 128;
    // If the drive stopped responding, try again automatically after this
    // many milliseconds (the user can press B to try right away).
    constexpr uint32_t AUTO_RETRY_DEAD_DRIVE_MS = 8000;
    // In auto-skip/rescue mode: if the drive stops responding this many times
    // at the same sector, that sector is skipped instead of read again.
    constexpr uint32_t MAX_DRIVE_DEATHS_PER_SECTOR = 2;
    // Number of sectors on a Wii U disc (size of a .wud).
    constexpr uint64_t DISC_SECTOR_COUNT = 0x5D3A00000ULL / 0x8000;
    // While skipping a damaged area, check every N skipped sectors (4 MiB) whether the
    // drive still reads anything at all. If not, the "damage" is really a stopped drive
    // and skipping would only throw away good data.
    constexpr uint32_t ALIVE_CHECK_EVERY_N_BAD_SECTORS = 128;
    // Every failed read counts towards the console marking the disc as DIRTY_DISC (after that
    // nothing can be read until a restart), so damaged areas are re-read as little as possible.

    /**
     * Reads a few sectors far away from aroundSector (never the same ones twice in a row,
     * so the drive can't answer from its cache).
     * @return true if at least one of them could be read, i.e. the drive really reads the disc.
     */
    bool probeDrive(int32_t fd, uint64_t aroundSector);

    /**
     * Closes (if open) and re-opens /dev/odd01. Waits a bit between attempts
     * so the drive can spin up again.
     * @return true if the drive could be opened
     */
    bool reopenDrive(int32_t &fd);

    // --- Optical drive manager (/dev/odm), see https://wiiubrew.org/wiki//dev/odm ---
    // Drive states as returned by ODMGetDriveState (ioctl 0x04).
    enum OdmDriveState : int32_t {
        ODM_STATE_UNKNOWN             = -1,
        ODM_STATE_NONE                = 0,
        ODM_STATE_INITIAL             = 1,
        ODM_STATE_AUTHENTICATION      = 2,
        ODM_STATE_WAIT_FOR_DISC_READY = 3,
        ODM_STATE_CAFE_DISC           = 4,
        ODM_STATE_RVL_DISC            = 5,
        ODM_STATE_CLEANING_DISC       = 6,
        ODM_STATE_INVALID_DISC        = 8,
        ODM_STATE_DIRTY_DISC          = 9,
        ODM_STATE_NO_DISC             = 10,
        ODM_STATE_INVALID_DRIVE       = 11,
        ODM_STATE_FATAL               = 12,
        ODM_STATE_HARD_FATAL          = 13,
        ODM_STATE_SHUTDOWN            = 14,
    };

    // Returns the current drive state (ODM_STATE_UNKNOWN if it couldn't be read).
    int32_t odmGetDriveState();

    // Human readable name of a drive state.
    const char *odmDriveStateName(int32_t state);

    // The drive state seen during the last wake-up attempt (for the UI / log).
    int32_t lastDriveState();

    // Asks the drive firmware to spin the disc up again (ODMAwakeMotor + ODMControlMotor(START)).
    void odmSpinUp();

    /**
     * Makes sure the drive is spinning and responding by reading sector 0
     * (which was readable at the start of the dump). If that fails, the drive
     * is re-opened and sector 0 is read again (up to 3 times).
     * @return true if the drive responds
     */
    bool wakeDrive(int32_t &fd, uint64_t nearSector = 0);

    /**
     * Reads sectors with a single attempt. Returns the FSA result (< 0 on error).
     */
    int32_t readRaw(int32_t fd, void *buffer, uint32_t sectorCount, uint64_t sectorOffset);

    /**
     * Converts a sorted list of sectors into readable ranges like
     * "0x1234-0x1240 (13 sectors)".
     */
    std::vector<std::string> sectorsToRanges(const std::vector<uint64_t> &sectors);
} // namespace DriveRescue
