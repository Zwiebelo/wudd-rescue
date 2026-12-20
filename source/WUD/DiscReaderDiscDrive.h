/****************************************************************************
 * Copyright (C) 2016-2021 Maschell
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

#include "DiscReader.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class DiscReaderDiscDrive : public DiscReader {
public:
    DiscReaderDiscDrive();

    ~DiscReaderDiscDrive() override;

    static std::optional<std::unique_ptr<DiscReaderDiscDrive>> make_unique();

    bool readEncryptedSector(uint8_t *buffer, uint32_t block_cnt, uint32_t block_offset) const override;

    bool readEncrypted(uint8_t *buf, uint64_t offset, uint32_t size) override;

    // --- Rescue mode ---
    struct RescueStatus {
        uint64_t sector;           // sector that is currently being re-read
        uint32_t attempt;          // attempt number for this sector
        uint32_t skippedSectors;   // total unreadable sectors so far
        uint32_t recoveredSectors; // total sectors recovered by retrying
        bool driveResponding;
    };

    // If true, unreadable sectors are filled with 0's instead of failing the read.
    mutable bool skipUnreadableSectors = false;
    // All sectors that were filled with 0's.
    mutable std::vector<uint64_t> skippedSectors;
    mutable uint32_t recoveredSectors = 0;
    mutable uint32_t driveWakeUps     = 0;
    // Called while slowly re-reading damaged sectors, so the UI can show something.
    std::function<void(const RescueStatus &)> onRescueProgress;

private:
    // Reads sectors; on failure re-reads sector-by-sector with retries.
    bool readSectorsRescue(uint8_t *buffer, uint32_t block_cnt, uint32_t block_offset) const;
    mutable uint32_t consecutiveBadSectors     = 0;
    mutable uint32_t blindSkipRemaining        = 0;
    mutable uint64_t lastGoodSector            = 0;
    mutable uint64_t deadAtSector              = 0;
    mutable uint32_t deathsAtSector            = 0;
    mutable uint32_t badSectorsSinceAliveCheck = 0;

    bool IsReady() override;
    bool init_done                = false;
    mutable int32_t device_handle = -1;
};