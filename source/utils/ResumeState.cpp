/****************************************************************************
 * WUDD Rescue - resume unfinished dumps
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 ****************************************************************************/
#include "ResumeState.h"
#include "utils/StringTools.h"
#include "utils/logger.h"

#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

namespace ResumeState {
    namespace {
        constexpr uint32_t MAGIC   = 0x57525331; // "WRS1"
        constexpr uint32_t VERSION = 1;

        template<typename T>
        bool writeValue(FILE *f, const T &value) {
            return fwrite(&value, sizeof(T), 1, f) == 1;
        }

        template<typename T>
        bool readValue(FILE *f, T &value) {
            return fread(&value, sizeof(T), 1, f) == 1;
        }
    } // namespace

    bool saveWud(const std::string &path, const WudResume &state, const uint32_t *wuxIndexTable, uint32_t wuxIndexCount) {
        // Write to a temporary file first, so a crash while saving doesn't destroy the old resume file.
        const std::string tmpPath = path + ".tmp";
        FILE *f                   = fopen(tmpPath.c_str(), "wb");
        if (!f) {
            DEBUG_FUNCTION_LINE_ERR("Failed to open %s", tmpPath.c_str());
            return false;
        }
        char discId[16] = {};
        strncpy(discId, state.discId.c_str(), sizeof(discId) - 1);

        bool ok = writeValue(f, MAGIC) && writeValue(f, VERSION) && writeValue(f, state.format) &&
                  fwrite(discId, sizeof(discId), 1, f) == 1 &&
                  writeValue(f, state.currentSector) && writeValue(f, state.writtenSectors) &&
                  writeValue(f, state.recoveredSectors) && writeValue(f, state.driveWakeUps) &&
                  writeValue(f, state.wuxWrittenSector);

        const uint32_t indexCount = wuxIndexTable != nullptr ? wuxIndexCount : 0;
        ok                        = ok && writeValue(f, indexCount);
        if (ok && indexCount > 0) {
            ok = fwrite(wuxIndexTable, sizeof(uint32_t), indexCount, f) == indexCount;
        }
        const auto skippedCount = (uint32_t) state.skippedSectors.size();
        ok                      = ok && writeValue(f, skippedCount);
        if (ok && skippedCount > 0) {
            ok = fwrite(state.skippedSectors.data(), sizeof(uint64_t), skippedCount, f) == skippedCount;
        }
        ok = ok && writeValue(f, MAGIC);
        fclose(f);

        if (!ok) {
            DEBUG_FUNCTION_LINE_ERR("Failed to write %s", tmpPath.c_str());
            ::remove(tmpPath.c_str());
            return false;
        }
        ::remove(path.c_str());
        if (::rename(tmpPath.c_str(), path.c_str()) != 0) {
            DEBUG_FUNCTION_LINE_ERR("Failed to rename %s", tmpPath.c_str());
            return false;
        }
        return true;
    }

    std::optional<WudResume> loadWud(const std::string &path) {
        FILE *f = fopen(path.c_str(), "rb");
        if (!f) {
            return std::nullopt;
        }
        WudResume state;
        uint32_t magic = 0, version = 0, indexCount = 0, skippedCount = 0, endMagic = 0;
        char discId[16] = {};

        bool ok = readValue(f, magic) && magic == MAGIC && readValue(f, version) && version == VERSION &&
                  readValue(f, state.format) && fread(discId, sizeof(discId), 1, f) == 1 &&
                  readValue(f, state.currentSector) && readValue(f, state.writtenSectors) &&
                  readValue(f, state.recoveredSectors) && readValue(f, state.driveWakeUps) &&
                  readValue(f, state.wuxWrittenSector) && readValue(f, indexCount) && indexCount <= 0x200000;
        if (ok && indexCount > 0) {
            state.wuxIndexTable.resize(indexCount);
            ok = fread(state.wuxIndexTable.data(), sizeof(uint32_t), indexCount, f) == indexCount;
        }
        ok = ok && readValue(f, skippedCount) && skippedCount <= 0x200000;
        if (ok && skippedCount > 0) {
            state.skippedSectors.resize(skippedCount);
            ok = fread(state.skippedSectors.data(), sizeof(uint64_t), skippedCount, f) == skippedCount;
        }
        ok = ok && readValue(f, endMagic) && endMagic == MAGIC;
        fclose(f);
        if (!ok) {
            DEBUG_FUNCTION_LINE_ERR("Invalid resume file %s", path.c_str());
            return std::nullopt;
        }
        discId[sizeof(discId) - 1] = '\0';
        state.discId               = discId;
        return state;
    }

    void remove(const std::string &path) {
        ::remove(path.c_str());
        ::remove((path + ".tmp").c_str());
    }

    uint64_t dumpFileSize(const std::string &path, bool split) {
        struct stat st {};
        if (!split) {
            return stat(path.c_str(), &st) == 0 ? (uint64_t) st.st_size : 0;
        }
        uint64_t total = 0;
        for (int32_t part = 1; part < 100; part++) {
            if (stat(string_format("%s.part%02d", path.c_str(), part).c_str(), &st) != 0) {
                break;
            }
            total += (uint64_t) st.st_size;
            if ((uint64_t) st.st_size < 0x80000000ULL) {
                // Only the last part is smaller than the split size.
                break;
            }
        }
        return total;
    }

    std::vector<std::string> loadLines(const std::string &path) {
        std::vector<std::string> result;
        FILE *f = fopen(path.c_str(), "r");
        if (!f) {
            return result;
        }
        char line[512];
        while (fgets(line, sizeof(line), f)) {
            auto len = strlen(line);
            while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
                line[--len] = '\0';
            }
            if (len > 0) {
                result.emplace_back(line);
            }
        }
        fclose(f);
        return result;
    }

    bool appendLine(const std::string &path, const std::string &line) {
        FILE *f = fopen(path.c_str(), "a");
        if (!f) {
            return false;
        }
        bool ok = fprintf(f, "%s\n", line.c_str()) > 0;
        fclose(f);
        return ok;
    }
} // namespace ResumeState
