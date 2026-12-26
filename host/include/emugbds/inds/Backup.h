#pragma once

// NDS cartridge backup memory on the AUXSPI bus: EEPROM (0.5K with 1-byte
// addresses, 8K/64K with 2-byte), and FLASH (3-byte addresses), GBATEK "DS
// Cartridge Backup". The chip type is not in the ROM, so it comes from the size
// of an existing save file, or from the first write session (FLASH-only commands,
// or the address width that leaves a whole page of data). Until then the chip is
// blank, which reads FFh at any address width. Memory grows to cover the highest
// address used. Saves go to a file next to the ROM.
// shortcut: write-protect bits are stored but not enforced.

#include "emugbds/core/SaveFile.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace emugbds::core {
class StateStream;
}

namespace emugbds::inds {

class Backup {
public:
    // Saves or loads this part of a save state (see core/StateStream.h).
    void SyncState(core::StateStream& s);
    // Whether a save file can have `size` bytes: DS save chips are powers of two.
    static bool ValidSize(uint64_t size) noexcept { return size != 0u && size <= core::kMaxSaveSize && (size & (size - 1u)) == 0u; }
    // Loads `path` if it exists (its size selects the chip type); otherwise starts blank.
    bool Load(const std::filesystem::path& path, std::string& error);
    void Clear() noexcept { *this = Backup{}; }
    // A chip whose type is still unknown (no save file yet) becomes a blank FLASH of `size` bytes.
    void AssumeFlash(size_t size);
    // One SPI byte exchange; the session ends at Deselect (chip select released).
    uint8_t Transfer(uint8_t out);
    void Deselect();
    // Writes the save file when the contents changed; returns false (with error) on failure.
    bool Flush(std::string& error);
    // From now on writes stay in memory; the file is left as it is.
    void DetachFile() noexcept { file_.Detach(); }
    const core::BatteryFile& file() const noexcept { return file_; }
    uint32_t address_bytes() const noexcept { return address_bytes_; }
    const std::vector<uint8_t>& data() const noexcept { return data_; }

private:
    uint8_t Process(uint32_t position, uint8_t out);
    uint8_t* At(uint32_t address, bool grow);
    uint32_t PageSize() const noexcept;

    core::BatteryFile file_;
    std::vector<uint8_t> data_;
    uint32_t address_bytes_ = 0; // 0 = type not known yet
    bool flash_ = false;
    bool write_enabled_ = false;
    bool session_write_enabled_ = false; // latch state when the current command began
    uint8_t status_ = 0;         // write-protect bits written by WRSR
    std::vector<uint8_t> session_;
    uint32_t address_ = 0;
};

} // namespace emugbds::inds
