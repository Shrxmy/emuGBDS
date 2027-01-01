#pragma once

// NDS-slot (Slot-1) cartridge bus: AUXSPICNT/AUXSPIDATA (40001A0h), ROMCTRL
// (40001A4h), the 8-byte command (40001A8h), KEY2 seeds (40001B0h-40001BBh), and
// the data-in port (4100010h). Shared by both CPUs; EXMEMCNT decides which owns it.
// The inserted cartridge answers commands as seen by the CPU after KEY2 decoding
// (the bus encrypts and the card decrypts, so software only sees plain data).
// After reset the card takes raw commands; command 3Ch switches it to KEY1-encrypted
// commands (secure area load), and command A then to main data mode (GBATEK "DS
// Cartridge Protocol"). An empty ROM image is an empty slot.
// Carts with an infrared port (game code "Ixxx", the Pokemon HG/SS and B/W games) put an IR
// chip in front of the save chip: each AUXSPI session starts with an IR command, and command
// 00h forwards the rest of the session to the save chip (GBATEK "DS Cart Infrared Cartridge
// SPI Commands").
// A block takes as long as ROMCTRL's clock and gaps say; the console holds one word ahead of the program (that is how a
// DMA per word keeps up with the full 6.7 MB/s of GBATEK).
// shortcut: the newer protocol's 18h-byte zero padding between secure area portions is not sent.
// Command 02h sends the rest of its session as one packet, command 01h returns the last one that came (or length 0).
// shortcut: a packet arrives at once instead of after its 87 us per byte (115200 baud), every card has the newer firmware
// (Walk with Me's older one does not know command 08h), and the memory and debug commands (03h-07h) return zeros.

#include "emugbds/core/RomImage.h"
#include "emugbds/inds/Backup.h"
#include "emugbds/inds/Key1.h"
#include "emugbds/inds/WifiLink.h"

#include <array>
#include <cstdint>
#include <vector>

namespace emugbds::core {
class StateStream;
}

namespace emugbds::inds {

class GameCard {
public:
    // Saves or loads this part of a save state (see core/StateStream.h).
    void SyncState(core::StateStream& s, uint64_t now);
    static constexpr uint32_t kTransferIrq = 1u << 19;
    static constexpr uint32_t kDataReady = 1u << 23; // ROMCTRL
    static constexpr uint32_t kBusy = 1u << 31;

    // The cartridge ROM image (kept across Reset); empty = no card inserted.
    void AttachRom(const core::RomImage* rom) noexcept { rom_ = rom; }
    struct DldiPatch {
        uint32_t offset = 0;
        std::array<uint8_t, 0xB0> bytes{};
    };
    void SetDldiPatches(std::vector<DldiPatch> patches) noexcept { dldi_patches_ = std::move(patches); }
    uint8_t RomByte(uint32_t address) const noexcept;
    // The ARM7 BIOS, whose KEY1 key table the card needs to understand encrypted commands.
    void AttachKeyTable(const std::vector<uint8_t>* bios7) noexcept { bios7_ = bios7; }
    // Direct boot: the card is left where the BIOS boot leaves it, in main data mode.
    void EnterMainDataMode() noexcept { mode_ = Mode::Main; }
    // GBATEK "IR Cart Detection": the game code starts with I.
    bool Infrared() const noexcept;
    // Where infrared packets go and come from (kept across Reset; one frame is one packet); nullptr = nobody in front of it.
    void set_infrared_link(WifiLink* link) noexcept { ir_link_ = link; }
    // Chip ID as returned by commands 90h/B8h: Macronix, (size in MiB) - 1.
    uint32_t ChipId() const noexcept;
    void Reset() noexcept;
    Backup& backup() noexcept { return backup_; }
    const Backup& backup() const noexcept { return backup_; }
    // Loads the cartridge's save (see Backup::Load); call after AttachRom.
    bool LoadSave(const std::filesystem::path& path, std::string& error);
    // offset = address - 40001A0h for the 40001A0h-40001BBh register block; `now` in ARM7 cycles (see Io::Now).
    uint32_t ReadWord(uint32_t offset, uint64_t now) const noexcept;
    void WriteWord(uint32_t offset, uint32_t value, uint32_t mask, uint64_t now) noexcept;
    // When the next word of a block arrives (or one without data ends); kNever when nothing is on its way.
    static constexpr uint64_t kNever = ~uint64_t{0};
    uint64_t event_at() const noexcept { return arrives_at_; }
    // When the last word arrives if each one is read as it comes.
    uint64_t last_word_at() const noexcept {
        if (arrives_at_ == kNever || words_remaining_ < 2u) {
            return arrives_at_;
        }
        const uint32_t last = offset_ + (words_remaining_ - 1u) * 4u;
        return arrives_at_ + (last - offset_ + (last / 0x200u - offset_ / 0x200u) * BlockGap()) * CyclesPerByte();
    }
    void Advance(uint64_t now) noexcept;
    bool data_ready() const noexcept { return (romctrl_ & kDataReady) != 0u; }
    uint32_t words_remaining() const noexcept { return words_remaining_; }
    // Reads the next 4-byte data word (4100010h). Software waits for data_ready(); one that does not gets the word early.
    uint32_t ReadData(uint64_t now) noexcept;
    // True once after a transfer finished with its IRQ enabled in AUXSPICNT.
    bool ConsumeTransferIrq() noexcept {
        const bool raised = transfer_irq_;
        transfer_irq_ = false;
        return raised;
    }

private:
    enum class Source : uint8_t { HighZ, Zero, Header, ChipId, Rom, Secure };
    enum class Mode : uint8_t { Raw, Key1, Main };

    void StartTransfer(uint64_t now) noexcept;
    uint32_t CyclesPerByte() const noexcept { return (romctrl_ & (1u << 27)) != 0u ? 8u : 5u; }
    uint32_t BlockGap() const noexcept { return (romctrl_ >> 16u) & 0x3Fu; } // ROMCTRL's second gap, between 200h-byte blocks
    // From the word at `offset` to the one behind it.
    uint32_t WordCycles(uint32_t offset) const noexcept {
        return (4u + ((offset + 4u) % 0x200u == 0u ? BlockGap() : 0u)) * CyclesPerByte();
    }
    // Command 3Ch: prepares KEY1 and the secure area as a real card stores it.
    void ActivateKey1() noexcept;
    void StartKey1Command(uint64_t command) noexcept;
    void FinishTransfer() noexcept;
    uint32_t NextWord() noexcept;
    void ExchangeInfrared(std::vector<WifiPacket>& sent);
    uint8_t SpiTransfer(uint8_t out, uint64_t now);
    void SpiDeselect(uint64_t now);

    uint16_t auxspicnt_ = 0;
    uint8_t auxspidata_ = 0;
    uint32_t romctrl_ = 0;
    std::array<uint32_t, 2> command_{};
    std::array<uint32_t, 3> seeds_{}; // write-only KEY2 seed registers, kept for completeness
    uint32_t words_remaining_ = 0;
    uint64_t arrives_at_ = kNever;
    uint64_t next_at_ = 0; // the word behind the one that waits: it is held back while the program does not read
    uint64_t spi_busy_until_ = 0; // AUXSPI
    uint64_t save_busy_until_ = 0; // the save chip writes
    bool transfer_irq_ = false;
    const core::RomImage* rom_ = nullptr;
    std::vector<DldiPatch> dldi_patches_;
    Backup backup_{}; // kept across Reset
    uint32_t ir_position_ = 0; // bytes so far in this AUXSPI session (IR carts)
    uint8_t ir_command_ = 0;
    static constexpr size_t kInfraredPacket = 0xB8u;
    std::vector<uint8_t> ir_tx_; // the packet being written
    std::vector<uint8_t> ir_rx_; // the last whole one received; the chip has one buffer
    WifiLink* ir_link_ = nullptr;
    Source source_ = Source::HighZ;
    uint32_t address_ = 0; // Start address of a header/ROM read
    uint32_t offset_ = 0;  // Bytes delivered so far
    uint32_t mirror_size_ = 0x8000u; // ROM size rounded up to a power of two
    const std::vector<uint8_t>* bios7_ = nullptr;
    Mode mode_ = Mode::Raw;
    bool key1_ready_ = false; // false without an ARM7 BIOS: KEY1 commands then go unanswered
    Key1 key1_{};             // level 2: command decryption
    std::vector<uint8_t> secure_area_; // ROM 4000h-7FFFh, first 2 KiB KEY1-encrypted
    uint64_t last_secure_command_ = 0; // a repeated command continues the block (newer carts)
    uint32_t secure_offset_ = 0;
};

} // namespace emugbds::inds
