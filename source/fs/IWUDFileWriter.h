#pragma once
#include <set>
#include <string>

#include <cstdint>

class IWUDFileWriter {
public:
    virtual ~IWUDFileWriter() = default;

    virtual int32_t writeSector(const uint8_t *sector_buf, size_t size) = 0;

    virtual bool finalize() = 0;

    // Makes sure everything written so far is on the storage device (used before saving resume info).
    virtual bool flushToDisk() {
        return true;
    }

    [[nodiscard]] virtual std::set<std::string> getPaths() const = 0;

    [[nodiscard]] virtual bool isReady() const = 0;
};
