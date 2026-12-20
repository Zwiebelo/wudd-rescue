/****************************************************************************
 * WUDD Rescue - resume unfinished dumps
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 ****************************************************************************/
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ResumeState {
    // Everything that is needed to continue an unfinished WUD/WUX dump.
    struct WudResume {
        uint32_t format = 0; // WUDDumperState::eDumpTargetFormat
        std::string discId;
        uint64_t currentSector    = 0;
        uint64_t writtenSectors   = 0;
        uint32_t recoveredSectors = 0;
        uint32_t driveWakeUps     = 0;
        // .wux only
        uint32_t wuxWrittenSector = 0;
        std::vector<uint32_t> wuxIndexTable; // currentSector entries
        std::vector<uint64_t> skippedSectors;
    };

    // Writes the resume file. wuxIndexTable may be nullptr for .wud.
    bool saveWud(const std::string &path, const WudResume &state, const uint32_t *wuxIndexTable, uint32_t wuxIndexCount);

    std::optional<WudResume> loadWud(const std::string &path);

    void remove(const std::string &path);

    // Size of a (possibly split into .partXX files) dump file. 0 if it doesn't exist.
    uint64_t dumpFileSize(const std::string &path, bool split);

    // List of finished .app dump files, one name per line.
    std::vector<std::string> loadLines(const std::string &path);
    bool appendLine(const std::string &path, const std::string &line);
} // namespace ResumeState
