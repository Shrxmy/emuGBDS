#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <unordered_map>
#include <vector>

namespace emugbds::core {
class StateStream;
}

namespace emugbds::inds {

// Atheros AR6002 SDIO Wi-Fi card model on DSi SDIO port 0 (4004A00h).
// Handles Function 0 CCCR/FBR/CIS, Function 1 MBOX0/window regs, BMI handshake,
// and just enough HTC/WMI bring-up so the DSi launcher stops complaining on boot.
// TODO: wire up actual data endpoints if we ever add DSi-mode Wi-Fi networking.
class DsiWifiSdio {
public:
    DsiWifiSdio() { Reset(); }
    void Reset();
    void SetMacAddress(const std::array<uint8_t, 6>& mac);
    void SetBoardType(uint8_t board_type);

    uint8_t ReadByte(uint32_t func, uint32_t addr);
    void WriteByte(uint32_t func, uint32_t addr, uint8_t value);
    void ReadBlock(uint32_t func, uint32_t addr, bool increment, uint8_t* out, uint32_t len);
    void WriteBlock(uint32_t func, uint32_t addr, bool increment, const uint8_t* in, uint32_t len);

    bool Advance(uint32_t arm7_cycles);
    bool IrqPending() const noexcept;
    void SyncState(core::StateStream& s);

private:
    uint8_t ReadFunc0(uint32_t addr) const noexcept;
    void WriteFunc0(uint32_t addr, uint8_t value);
    uint8_t ReadFunc1(uint32_t addr);
    void WriteFunc1(uint32_t addr, uint8_t value);
    uint32_t ReadInternalWord(uint32_t addr) const noexcept;
    void WriteInternalWord(uint32_t addr, uint32_t value);
    void PopulateBoardData();
    void HandleMbox0Tx(const std::vector<uint8_t>& packet);
    void HandleBmiCommand(const std::vector<uint8_t>& packet);
    void HandleHtcPacket(const std::vector<uint8_t>& packet);
    void PushRx32(uint32_t value);
    void PushHtcMessage(uint8_t endpoint, const std::vector<uint8_t>& payload);

    std::array<uint8_t, 6> mac_{0x00, 0x1F, 0x32, 0x00, 0x00, 0x01};
    uint8_t board_type_ = 1; // 1 = DWM-W015 (AR6002), 2+ = DWM-W024 (AR6013)
    std::array<uint8_t, 0x200> func0_{};
    std::array<uint8_t, 0x100> cis_{};
    std::array<uint8_t, 0x100> func1_regs_{};
    uint32_t window_data_ = 0;
    uint32_t window_write_addr_ = 0;
    uint32_t window_read_addr_ = 0;
    bool bmi_done_ = false;
    uint32_t rompatch_id_ = 0;
    uint32_t host_int_status_enable_ = 0;
    std::unordered_map<uint32_t, uint32_t> soc_mem_;
    std::deque<uint8_t> mbox0_rx_;
    std::vector<uint8_t> mbox0_tx_accum_;
    uint16_t wmi_ep_ = 1;
    uint32_t wmi_ready_delay_ = 0;
};

} // namespace emugbds::inds
