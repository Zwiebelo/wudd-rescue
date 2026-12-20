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
#include "DiscReaderDiscDrive.h"
#include "utils/utils.h"
#include <WUD/content/WiiUDiscContentsHeader.h>
#include <common/common.h>
#include <cstring>
#include <malloc.h>
#include <mocha/fsa.h>
#include <mocha/mocha.h>
#include <utils/DriveRescue.h>
#include <utils/logger.h>
#include <utils/rijndael.h>

DiscReaderDiscDrive::DiscReaderDiscDrive() : DiscReader() {
    auto sector_buf = (uint8_t *) memalign(0x40, (size_t) READ_SECTOR_SIZE);
    if (!sector_buf) {
        DEBUG_FUNCTION_LINE_ERR("Failed to allocate buffer");
        return;
    }

    auto ret = FSAEx_RawOpenEx(gFSAClientHandle, "/dev/odd01", &device_handle);
    if (ret < 0) {
        free(sector_buf);
        return;
    }

    auto res = FSAEx_RawReadEx(gFSAClientHandle, sector_buf, READ_SECTOR_SIZE, 1, 3, device_handle);
    if (res >= 0) {
        if (((uint32_t *) sector_buf)[0] != WiiUDiscContentsHeader::MAGIC) {
            uint8_t iv[16];
            memset(iv, 0, 16);

            WUDDiscKey discKeyLocal;

            auto discKeyRes = Mocha_ODMGetDiscKey(&discKeyLocal);
            if (discKeyRes == MOCHA_RESULT_SUCCESS) {
                hasDiscKey = true;
                memcpy(this->discKey, discKeyLocal.key, 16);
                auto sector_buf_decrypted = make_unique_nothrow<uint8_t[]>((size_t) READ_SECTOR_SIZE);
                if (!sector_buf_decrypted) {
                    DEBUG_FUNCTION_LINE_ERR("Failed to allocate memory");
                    free(sector_buf);
                    return;
                }
                aes_set_key((uint8_t *) discKey);
                aes_decrypt((uint8_t *) iv, (uint8_t *) &sector_buf[0], (uint8_t *) &sector_buf_decrypted[0], READ_SECTOR_SIZE);
                if (((uint32_t *) sector_buf_decrypted.get())[0] == WiiUDiscContentsHeader::MAGIC) {
                    this->init_done = true;
                } else {
                    DEBUG_FUNCTION_LINE_ERR("Invalid disc key");
                }
            } else {
                DEBUG_FUNCTION_LINE_ERR("Failed to get the DiscKey");
                this->init_done = false;
            }
        } else {
            this->init_done = true;
        }
    } else {
        DEBUG_FUNCTION_LINE_ERR("Raw read failed %d", ret);
    }
}

bool DiscReaderDiscDrive::readEncryptedSector(uint8_t *buffer, uint32_t block_cnt, uint32_t block_offset) const {
    return readSectorsRescue(buffer, block_cnt, block_offset);
}

bool DiscReaderDiscDrive::readSectorsRescue(uint8_t *buffer, uint32_t block_cnt, uint32_t block_offset) const {
    if (block_cnt == 0) {
        return true;
    }
    // device_handle is mutable, so the drive can be re-opened from this const function.
    auto &fd = this->device_handle;

    // Fast path: read everything at once. Skipped while we blindly skip a big damaged area.
    if (blindSkipRemaining == 0 && DriveRescue::readRaw(fd, buffer, block_cnt, block_offset) >= 0) {
        consecutiveBadSectors = 0;
        lastGoodSector        = (uint64_t) block_offset + block_cnt - 1;
        return true;
    }

    // Something in this block is damaged, go sector-by-sector.
    for (uint32_t i = 0; i < block_cnt; i++) {
        const uint64_t sector = (uint64_t) block_offset + i;
        uint8_t *dst          = buffer + ((size_t) i * READ_SECTOR_SIZE);

        if (blindSkipRemaining > 0 && skipUnreadableSectors) {
            // We're inside a big damaged area: skip without trying.
            memset(dst, 0, READ_SECTOR_SIZE);
            skippedSectors.push_back(sector);
            blindSkipRemaining--;
            consecutiveBadSectors++;
            badSectorsSinceAliveCheck++;
            continue;
        }
        blindSkipRemaining = 0;

        if (skipUnreadableSectors && sector == deadAtSector && deathsAtSector >= DriveRescue::MAX_DRIVE_DEATHS_PER_SECTOR) {
            // This sector made the drive stop responding several times, don't touch it again.
            memset(dst, 0, READ_SECTOR_SIZE);
            skippedSectors.push_back(sector);
            deathsAtSector = 0;
            consecutiveBadSectors++;
            continue;
        }

        const bool firstBadSectorOfArea = consecutiveBadSectors == 0;
        const uint32_t maxAttempts      = firstBadSectorOfArea ? DriveRescue::RETRIES_FIRST_BAD_SECTOR : DriveRescue::RETRIES_IN_BAD_AREA;
        const bool shouldWake           = firstBadSectorOfArea || (consecutiveBadSectors % DriveRescue::WAKE_EVERY_N_BAD_SECTORS) == 0;

        bool ok = false;
        for (uint32_t attempt = 0; attempt < maxAttempts; attempt++) {
            if (attempt > 0 && onRescueProgress) {
                onRescueProgress({sector, attempt + 1, (uint32_t) skippedSectors.size(), recoveredSectors, fd >= 0});
            }
            if (attempt + 1 == DriveRescue::WAKE_BEFORE_ATTEMPT && shouldWake) {
                driveWakeUps++;
                DriveRescue::wakeDrive(fd, lastGoodSector);
            }
            if (DriveRescue::readRaw(fd, dst, 1, sector) >= 0) {
                ok = true;
                if (attempt > 0) {
                    recoveredSectors++;
                }
                break;
            }
        }
        if (ok) {
            consecutiveBadSectors     = 0;
            badSectorsSinceAliveCheck = 0;
            lastGoodSector            = sector;
            continue;
        }

        // Unreadable. Make sure the drive still works before we blame the disc for the next sector.
        if (shouldWake) {
            driveWakeUps++;
            if (!DriveRescue::wakeDrive(fd, lastGoodSector)) {
                DEBUG_FUNCTION_LINE_ERR("Drive is not responding");
                if (deadAtSector == sector) {
                    deathsAtSector++;
                } else {
                    deadAtSector   = sector;
                    deathsAtSector = 1;
                }
                if (onRescueProgress) {
                    onRescueProgress({sector, maxAttempts, (uint32_t) skippedSectors.size(), recoveredSectors, false});
                }
                return false;
            }
        }

        if (!skipUnreadableSectors) {
            DEBUG_FUNCTION_LINE_ERR("Sector %llu is unreadable", sector);
            return false;
        }

        if (++badSectorsSinceAliveCheck >= DriveRescue::ALIVE_CHECK_EVERY_N_BAD_SECTORS) {
            badSectorsSinceAliveCheck = 0;
            if (!DriveRescue::probeDrive(fd, sector)) {
                // Nothing on the disc is readable: the drive stopped, the disc isn't damaged here.
                driveWakeUps++;
                if (!DriveRescue::wakeDrive(fd, sector)) {
                    if (onRescueProgress) {
                        onRescueProgress({sector, maxAttempts, (uint32_t) skippedSectors.size(), recoveredSectors, false});
                    }
                    return false;
                }
                // Drive works again, read this sector again.
                i--;
                consecutiveBadSectors = 0;
                continue;
            }
        }

        memset(dst, 0, READ_SECTOR_SIZE);
        skippedSectors.push_back(sector);
        consecutiveBadSectors++;
        if (consecutiveBadSectors >= DriveRescue::FAST_SKIP_THRESHOLD) {
            blindSkipRemaining = (consecutiveBadSectors < DriveRescue::FAST_SKIP_MAX ? consecutiveBadSectors : DriveRescue::FAST_SKIP_MAX) - 1;
        }
        if (onRescueProgress) {
            onRescueProgress({sector, maxAttempts, (uint32_t) skippedSectors.size(), recoveredSectors, true});
        }
    }
    return true;
}

bool DiscReaderDiscDrive::IsReady() {
    return init_done;
}

DiscReaderDiscDrive::~DiscReaderDiscDrive() {
    if (device_handle != -1) {
        FSAEx_RawCloseEx(gFSAClientHandle, device_handle);
        device_handle = -1;
    }
}

bool DiscReaderDiscDrive::readEncrypted(uint8_t *buf, uint64_t offset, uint32_t size) {
    if (size == 0) {
        return true;
    }

    if ((offset & (SECTOR_SIZE - 0x1)) != 0 || (size & (SECTOR_SIZE - 0x1)) != 0) {
        return DiscReader::readEncrypted(buf, offset, size);
    }
    uint32_t block_cnt         = size >> 15;
    uint32_t offset_in_sectors = offset >> 15;
    if (!readSectorsRescue(buf, block_cnt, offset_in_sectors)) {
        DEBUG_FUNCTION_LINE_ERR("Failed to read from Disc");
        return false;
    }
    return true;
}

std::optional<std::unique_ptr<DiscReaderDiscDrive>> DiscReaderDiscDrive::make_unique() {
    auto discReader = make_unique_nothrow<DiscReaderDiscDrive>();
    if (!discReader || !discReader->IsReady()) {
        DEBUG_FUNCTION_LINE_ERR("Failed to init DiscReader %d %d", !discReader, discReader->IsReady());
        return {};
    }
    return discReader;
}
