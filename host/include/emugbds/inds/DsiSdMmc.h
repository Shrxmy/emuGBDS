#pragma once
#include <array>
#include <cstdint>
namespace emugbds::core { class StateStream; }
namespace emugbds::inds {
class DsiNand;
class DsiSdMmc {
public:
    static std::array<uint8_t, 16> CardSpecificData(uint32_t sectors);
    void Reset();
    // Executable direct boot inherits an already selected eMMC in transfer state.
    void PrepareDirectBoot();
    void AttachNand(DsiNand* nand) noexcept { nand_ = nand; }
    uint32_t ReadWord(uint32_t offset, uint32_t mask);
    void WriteWord(uint32_t offset, uint32_t value, uint32_t mask, DsiNand* nand);
    bool DmaRequest() const noexcept;
    bool TakeIrq() noexcept;
    void SyncState(core::StateStream& s);
    uint64_t sectors_read() const noexcept { return sectors_read_; }
private:
    bool Data32() const noexcept;
    uint32_t Status() const noexcept;
    uint32_t CardStatus() const noexcept;
    void UpdateIrq();
    void Command(DsiNand* nand);
    void Response(uint32_t response);
    void LongResponse(const std::array<uint8_t, 16>& response);
    void BeginData(DsiNand* nand, bool write, uint32_t count, bool memory = true);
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
    uint64_t sectors_read_ = 0;
    DsiNand* nand_ = nullptr; // Attachment, never serialized; the bus owns the read-only image.
};
} // namespace emugbds::inds
