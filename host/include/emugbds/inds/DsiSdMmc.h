#pragma once
#include <array>
#include <cstdint>
namespace emugbds::core { class StateStream; }
namespace emugbds::inds {
class DsiNand;
class DsiSdCard;
class DsiWifiSdio;
class DsiSdMmc {
public:
    static std::array<uint8_t, 16> CardSpecificData(uint32_t sectors);
    void Reset();
    // Executable direct boot inherits an already selected eMMC in transfer state.
    void PrepareDirectBoot();
    void AttachNand(DsiNand* nand) noexcept { nand_ = nand; }
    void AttachSd(DsiSdCard* sd) noexcept { sd_ = sd; }
    void AttachWifi(DsiWifiSdio* wifi) noexcept { wifi_ = wifi; }
    uint32_t ReadWord(uint32_t offset, uint32_t mask);
    void WriteWord(uint32_t offset, uint32_t value, uint32_t mask, DsiNand* nand);
    bool DmaRequest() const noexcept;
    bool TakeIrq() noexcept;
    bool TakeCardIrq() noexcept;
    void RefreshCardIrq() noexcept;
    void SyncState(core::StateStream& s);
    uint64_t sectors_read() const noexcept { return sectors_read_; }
private:
    bool Data32() const noexcept;
    uint32_t Status() const noexcept;
    uint32_t CardStatus() const noexcept;
    void UpdateIrq();
    void Command(DsiNand* nand);
    void SdioCommand();
    void SdCommand();
    bool ReadSector();
    bool WriteSector();
    void Response(uint32_t response);
    void LongResponse(const std::array<uint8_t, 16>& response);
    void BeginData(DsiNand* nand, bool write, uint32_t count, bool memory = true);
    void BeginSdioData(bool write, uint32_t blocks, uint32_t block_len);
    void NextBlock();
    uint32_t ReadData(unsigned bytes);
    void WriteData(uint32_t value, unsigned bytes);
    void Fail(uint32_t status);
    std::array<uint16_t, 256> regs_{};
    std::array<uint8_t, 512> fifo_{}, ext_csd_{};
    uint32_t flags_ = 0, mask_ = 0x8B7F031D, remaining_ = 0, sector_ = 0;
    uint32_t position_ = 0, length_ = 512, card_state_ = 0, rca_ = 0, prefilled_ = 0;
    bool writing_ = false, memory_ = false, app_ = false, sector_addressing_ = false;
    bool irq_ = false, irq_line_ = false, read_ready_ = false, write_ready_ = false;
    bool sdio_transfer_ = false, sdio_inc_ = false, card_irq_ = false, card_irq_line_ = false;
    uint32_t sdio_func_ = 0, sdio_addr_ = 0;
    uint32_t other_state_ = 0, other_rca_ = 0;
    bool other_app_ = false, other_addressing_ = false, transfer_sd_ = false, card_present_ = false, sd_wide_ = false;
    DsiSdCard* sd_ = nullptr;
    uint64_t sectors_read_ = 0;
    DsiNand* nand_ = nullptr; // Attachment, never serialized; the bus owns the read-only image.
    DsiWifiSdio* wifi_ = nullptr; // Attachment, never serialized; Io owns the Wi-Fi card.
};
} // namespace emugbds::inds
