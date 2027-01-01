#include "emugbds/inds/Backup.h"
#include "emugbds/core/StateStream.h"

#include "emugbds/core/SaveFile.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <system_error>

namespace emugbds::inds {
namespace {

constexpr uint8_t kWriteEnable = 0x06u;
constexpr uint8_t kWriteDisable = 0x04u;
constexpr uint8_t kReadStatus = 0x05u;
constexpr uint8_t kWriteStatus = 0x01u;
constexpr uint8_t kReadId = 0x9Fu;
constexpr uint8_t kRead = 0x03u;      // 0.5K EEPROM: RDLO
constexpr uint8_t kReadHigh = 0x0Bu;  // 0.5K EEPROM: RDHI; FLASH: fast read (one dummy byte)
constexpr uint8_t kWrite = 0x02u;     // 0.5K EEPROM: WRLO; FLASH: page program
constexpr uint8_t kWriteHigh = 0x0Au; // 0.5K EEPROM: WRHI; FLASH: page write; no command of other EEPROMs
constexpr uint8_t kPageErase = 0xDBu; // FLASH only
constexpr uint8_t kSectorErase = 0xD8u;
constexpr uint32_t kSmallestFlash = 0x40000u;
constexpr uint32_t kMaxSize = static_cast<uint32_t>(core::kMaxSaveSize);

bool FlashOnly(uint8_t command) noexcept {
    return command == kReadId || command == kPageErase || command == kSectorErase;
}

} // namespace

bool Backup::Load(const std::filesystem::path& path, std::string& error) {
    Clear();
    file_ = core::BatteryFile(path);
    std::error_code exists_error;
    const bool exists = std::filesystem::exists(path, exists_error);
    if (exists_error) {
        error = "Cannot check save file " + path.u8string() + ": " + exists_error.message(); // never start blank over it
        return false;
    }
    if (!exists) {
        return true; // New save: blank chip, type found on first write.
    }
    const uintmax_t file_size = std::filesystem::file_size(path, exists_error);
    if (exists_error) { // a folder, which Linux would open like a file
        error = "Failed to open save file: " + path.u8string();
        return false;
    }
    if (file_size > core::kMaxSaveSize) { // not worth reading
        error = "Save file size is not a power of two up to 8 MiB: " + path.u8string();
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input.is_open()) {
        error = "Failed to open save file: " + path.u8string();
        return false;
    }
    data_.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    if (input.bad()) {
        error = "Failed to read save file: " + path.u8string();
        data_.clear();
        return false;
    }
    const size_t size = data_.size();
    if (!ValidSize(size)) {
        error = "Save file size is not a power of two up to 8 MiB: " + path.u8string();
        data_.clear();
        return false;
    }
    address_bytes_ = size <= 0x200u ? 1u : size <= 0x10000u ? 2u : 3u;
    flash_ = size >= 0x40000u; // 128K is a 3-byte-address EEPROM; 256K and up are FLASH
    return true;
}


void Backup::AssumeFlash(size_t size) {
    if (address_bytes_ == 0u && data_.empty()) {
        address_bytes_ = 3u;
        flash_ = true;
        data_.assign(size, 0xFFu); // blank; the file is written on the first change
    }
}


uint8_t Backup::Transfer(uint8_t out, bool busy) {
    if (session_.empty() && !refused_ && busy && !fram_ && out != kReadStatus) {
        (data_.size() == 0x2000u ? fram_ : refused_) = true;
    }
    if (refused_) {
        return 0xFFu;
    }
    busy = busy && !fram_;
    session_.push_back(out);
    const uint32_t position = static_cast<uint32_t>(session_.size() - 1u);
    if (position == 0u && address_bytes_ == 2u && write_enabled_ &&
        (out == kWriteHigh || out == kPageErase || out == kSectorErase)) {
        // The save file has the size of an EEPROM, but the game changes a FLASH: earlier versions guessed
        // wrong and left such files behind. The bytes stay; the file as it was goes to the save vault.
        address_bytes_ = 3u;
        flash_ = true;
        data_.resize(kSmallestFlash, 0xFFu);
    }
    if (address_bytes_ == 0u) {
        const uint8_t command = session_[0];
        if (FlashOnly(command)) {
            address_bytes_ = 3u;
            flash_ = true;
        } else if (command == kWrite || command == kWriteHigh) {
            return 0xFFu; // Decided when the write session ends.
        } else if (command == kRead || command == kReadHigh) {
            return 0xFFu; // Blank chip: FFh at any address width.
        }
    }
    return Process(position, out, busy);
}


uint32_t Backup::Deselect() {
    if (refused_) {
        refused_ = false;
        return 0u;
    }
    if (address_bytes_ == 0u && probed_address_bytes_ == 0u && session_.size() >= 3u && session_.size() <= 5u &&
        session_[0] == kRead && std::count(session_.begin(), session_.end(), uint8_t{0u}) == static_cast<ptrdiff_t>(session_.size()) - 1) {
        // Nintendo's library first reads the byte at 0, to see whether the chip answers: command, address, data.
        probed_address_bytes_ = static_cast<uint32_t>(session_.size()) - 2u;
    }
    if (address_bytes_ == 0u && !session_.empty() && (session_[0] == kWrite || session_[0] == kWriteHigh)) {
        // Failing that, pick the address width that leaves exactly one page of data (16 or 256 bytes).
        const size_t length = session_.size();
        if (session_[0] == kWrite && (length == 1u + 2u + 32u || length == 1u + 2u + 128u)) {
            address_bytes_ = 2u; // a whole EEPROM page, even if the first read looked like a FLASH's: it may have been a longer one
        } else if (probed_address_bytes_ != 0u && !(probed_address_bytes_ == 2u && session_[0] == kWriteHigh)) {
            address_bytes_ = probed_address_bytes_;
            flash_ = address_bytes_ == 3u;
        } else if (length == 1u + 1u + 16u) {
            address_bytes_ = 1u;
        } else if (length == 1u + 3u + 256u || session_[0] == kWriteHigh) {
            address_bytes_ = 3u;
            flash_ = true;
        } else {
            // shortcut: a partial first page is ambiguous between address widths, so this guess can be
            // wrong (e.g. a one-byte write to a 0.5K EEPROM); an existing save file avoids the guess.
            address_bytes_ = length > 1u + 3u + 128u ? 3u : 2u;
            flash_ = address_bytes_ == 3u;
        }
        const std::vector<uint8_t> replay = session_;
        session_.clear();
        for (uint8_t byte : replay) {
            session_.push_back(byte);
            Process(static_cast<uint32_t>(session_.size() - 1u), byte, false);
        }
    }
    const uint32_t busy = WriteCycles();
    if (!session_.empty() && (session_[0] == kWrite || session_[0] == kWriteHigh || session_[0] == kPageErase ||
                                 session_[0] == kSectorErase)) {
        write_enabled_ = false; // A finished write or erase resets the write-enable latch.
    }
    session_.clear();
    return busy;
}


// How long the write of the session that just ended takes. FLASH: the typical times of the firmware chip's family (GBATEK "DS
// Firmware Serial Flash Memory"). EEPROM, and any status register: the 5 ms of ST's M95 series.
uint32_t Backup::WriteCycles() const noexcept {
    constexpr uint32_t kCyclesPerMs = 33514u;
    const uint8_t command = session_.empty() ? uint8_t{0u} : session_[0];
    if (!session_write_enabled_ || address_bytes_ == 0u || data_.size() == 0x8000u || fram_) { // 32K chips are all FRAM
        return 0u;
    }
    if (command == kWriteStatus) {
        return session_.size() > 1u ? 5u * kCyclesPerMs : 0u;
    }
    if (flash_ && (command == kPageErase || command == kSectorErase)) {
        return session_.size() > address_bytes_ ? (command == kPageErase ? 10u : 1000u) * kCyclesPerMs : 0u;
    }
    if ((command != kWrite && command != kWriteHigh) || session_.size() <= address_bytes_ + 1u) {
        return 0u;
    }
    return !flash_ ? 5u * kCyclesPerMs : command == kWriteHigh ? 11u * kCyclesPerMs : kCyclesPerMs * 6u / 5u;
}


uint8_t Backup::Process(uint32_t position, uint8_t out, bool busy) {
    const uint8_t command = session_[0];
    if (position == 0u) {
        address_ = 0u;
        session_write_enabled_ = write_enabled_; // writes and erases need WREN beforehand
        if (command == kWriteEnable) {
            write_enabled_ = true;
        } else if (command == kWriteDisable) {
            write_enabled_ = false;
        }
        return 0xFFu;
    }
    switch (command) {
    case kReadStatus: {
        const uint8_t fixed = address_bytes_ == 1u ? 0xF0u : 0x00u; // 0.5K EEPROM: bits 4-7 read as ones
        return static_cast<uint8_t>(fixed | status_ | (busy ? 0x03u : write_enabled_ ? 0x02u : 0x00u)); // the latch goes with the write
    }
    case kWriteStatus:
        if (position == 1u && session_write_enabled_) {
            status_ = static_cast<uint8_t>(out & 0x0Cu); // write-protect bits
            write_enabled_ = false;
        }
        return 0xFFu;
    case kReadId: {
        // FLASH JEDEC ID (ST-style), capacity byte from the size; EEPROMs answer FFh.
        uint8_t capacity = 0x12u;
        for (size_t size = data_.size(); size > 0x40000u; size >>= 1u) {
            ++capacity;
        }
        const uint8_t id[3] = {0x20u, 0x40u, capacity};
        return flash_ && position <= 3u ? id[position - 1u] : 0xFFu;
    }
    case kRead:
    case kReadHigh:
    case kWrite:
    case kWriteHigh:
    case kPageErase:
    case kSectorErase: {
        const bool eeprom512 = address_bytes_ == 1u;
        if (position <= address_bytes_) {
            address_ = (address_ << 8u) | out; // MSB first
            if (eeprom512 && (command == kReadHigh || command == kWriteHigh)) {
                address_ |= 0x100u;
            }
            if (position == address_bytes_ && session_write_enabled_ && (command == kPageErase || command == kSectorErase)) {
                const uint32_t span = command == kPageErase ? 0x100u : 0x10000u;
                const uint32_t base = address_ & ~(span - 1u);
                for (uint32_t i = 0u; i < span; ++i) {
                    if (uint8_t* byte = At(base + i, false)) {
                        *byte = 0xFFu;
                    }
                }
                file_.Changed();
            }
            return 0xFFu;
        }
        if (command == kReadHigh && !eeprom512 && position == address_bytes_ + 1u) {
            return 0xFFu; // FLASH fast read: dummy byte
        }
        if (command == kRead || command == kReadHigh) {
            const uint8_t* byte = At(address_++, false); // reads run on across pages
            return byte != nullptr ? *byte : 0xFFu;
        }
        if ((command == kWrite || command == kWriteHigh) && session_write_enabled_) {
            const uint32_t offset = position - address_bytes_ - 1u;
            if (address_bytes_ == 2u && data_.size() <= 0x2000u && (address_ & 31u) + offset >= 32u) {
                data_.resize(0x10000u, 0xFFu); // games never wrap a page, so this one is not an 8K EEPROM's
            }
            // Page writes wrap within their page (16, 32/128, or 256 bytes).
            const uint32_t page = PageSize();
            const uint32_t target = (address_ & ~(page - 1u)) | ((address_ + offset) & (page - 1u));
            if (uint8_t* byte = At(target, true)) {
                // FLASH page program only clears bits; EEPROM writes and FLASH page write replace.
                *byte = flash_ && command == kWrite ? static_cast<uint8_t>(*byte & out) : out;
                file_.Changed();
            }
        }
        return 0xFFu;
    }
    default:
        return 0xFFu;
    }
}


uint32_t Backup::PageSize() const noexcept {
    if (address_bytes_ == 1u) {
        return 16u;
    }
    if (address_bytes_ == 2u) {
        return data_.size() > 0x2000u ? 128u : 32u; // 64K EEPROM : 8K EEPROM
    }
    return 256u;
}


uint8_t* Backup::At(uint32_t address, bool grow) {
    const uint32_t limit = address_bytes_ == 1u ? 0x200u : address_bytes_ == 2u ? 0x10000u : kMaxSize;
    if (address >= limit) {
        return nullptr;
    }
    if (address >= data_.size()) {
        if (!grow) {
            return nullptr; // Never written: blank
        }
        size_t size = std::max<size_t>(data_.size(), address_bytes_ == 1u ? 0x200u : address_bytes_ == 2u ? 0x2000u : kSmallestFlash);
        while (size <= address) {
            size <<= 1u;
        }
        data_.resize(size, 0xFFu);
    }
    return &data_[address];
}


bool Backup::Flush(std::string& error) {
    return file_.Flush(data_, error);
}


void Backup::SyncState(core::StateStream& s) {
    // Games remember which blocks they erased and which copy is the newest, so the chip belongs to the moment as
    // much as the RAM does. The file is not touched here (see BatteryFile::Rewound).
    s.Tag("DBKP");
    s.Value(write_enabled_);
    s.Value(session_write_enabled_);
    s.Value(status_);
    s.Vector(session_);
    s.Value(address_);
    if (s.version() >= core::StateStream::kSavesVersion) { // else the chip stays as it is
        s.Vector(data_);
        s.Value(address_bytes_);
        s.Value(probed_address_bytes_);
        s.Value(flash_);
        s.Require(data_.empty() || (ValidSize(data_.size()) && address_bytes_ != 0u));
        s.Require(address_bytes_ <= 3u && probed_address_bytes_ <= 3u && (!flash_ || address_bytes_ == 3u));
    }
    if (s.version() >= 15u) {
        s.Value(fram_);
        s.Value(refused_);
    } else {
        fram_ = refused_ = false;
    }
}

} // namespace emugbds::inds
