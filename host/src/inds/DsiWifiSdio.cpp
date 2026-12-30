#include "emugbds/inds/DsiWifiSdio.h"
#include "emugbds/core/StateStream.h"
#include <algorithm>
#include <cstring>

namespace emugbds::inds {
namespace {

uint32_t ReadLe32(const uint8_t* p) noexcept {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
void AppendLe16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v));
    out.push_back(static_cast<uint8_t>(v >> 8));
}
void AppendLe32(std::vector<uint8_t>& out, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (i * 8)));
}

} // namespace

void DsiWifiSdio::SetMacAddress(const std::array<uint8_t, 6>& mac) {
    mac_ = mac;
}

void DsiWifiSdio::SetBoardType(uint8_t board_type) {
    board_type_ = board_type == 2u || board_type == 3u ? 2u : 1u;
    const bool ar6013 = board_type_ >= 2u;
    cis_[4] = ar6013 ? 0x01u : 0x00u; // SDIO MANFID: 02010271h (AR6013) vs 02000271h (AR6002)
    soc_mem_[0x000040ECu] = ar6013 ? 0x0D000000u : 0x02000001u;
}

void DsiWifiSdio::PopulateBoardData() {
    // GBATEK DSi Atheros Wi-Fi I2C EEPROM / Board Data (300h bytes):
    // 000h: size (00000300h), 004h: XOR-FFFFh halfword checksum, 008h: REG_DOMAIN (8348h US),
    // 00Ah: 6-byte MAC matching SPI flash, 010h: type/version (MSB = 60h, verified by ARM7).
    const bool ar6013 = board_type_ >= 2u;
    const uint32_t hi_base = ar6013 ? 0x00520000u : 0x00500400u;
    const uint32_t board_addr = ar6013 ? 0x0052F000u : 0x00504000u;
    std::array<uint8_t, 0x300> eeprom{};
    eeprom[0x000] = 0x00u;
    eeprom[0x001] = 0x03u;
    eeprom[0x008] = 0x48u;
    eeprom[0x009] = 0x83u;
    std::copy(mac_.begin(), mac_.end(), eeprom.begin() + 0x00A);
    eeprom[0x013] = 0x60u;
    uint16_t xor_sum = 0;
    for (size_t i = 0; i < eeprom.size(); i += 2) {
        xor_sum ^= static_cast<uint16_t>(eeprom[i] | (uint16_t(eeprom[i + 1]) << 8));
    }
    const uint16_t checksum = static_cast<uint16_t>(xor_sum ^ 0xFFFFu);
    eeprom[0x004] = static_cast<uint8_t>(checksum);
    eeprom[0x005] = static_cast<uint8_t>(checksum >> 8);
    for (uint32_t off = 0; off < eeprom.size(); off += 4) {
        soc_mem_[board_addr + off] = ReadLe32(eeprom.data() + off);
    }
    soc_mem_[hi_base + 0x54u] = board_addr; // hi_board_data
    soc_mem_[hi_base + 0x58u] = 1u;         // hi_board_data_initialized
}

void DsiWifiSdio::Reset() {
    const auto saved_mac = mac_;
    const uint8_t saved_board = board_type_;
    func0_.fill(0);
    cis_.fill(0);
    func1_regs_.fill(0);
    mac_ = saved_mac;
    board_type_ = saved_board;
    window_data_ = window_write_addr_ = window_read_addr_ = 0;
    bmi_done_ = false;
    rompatch_id_ = 0;
    host_int_status_enable_ = 0;
    soc_mem_.clear();
    mbox0_rx_.clear();
    mbox0_tx_accum_.clear();
    wmi_ep_ = 1;
    wmi_ready_delay_ = 0;

    // SDIO 2.00 CCCR (Function 0: 000h..0FFh) & FBR1 (100h..1FFh) per GBATEK.
    func0_[0x00] = 0x32; // CCCR 2.00, SDIO 2.00
    func0_[0x01] = 0x02; // SD spec 2.00
    func0_[0x08] = 0x17; // Card capability: SMB | SRW | L4MI | SDC
    func0_[0x09] = 0x00; func0_[0x0A] = 0x10; func0_[0x0B] = 0x00; // Common CIS at 0x1000
    func0_[0x10] = 0x80; func0_[0x11] = 0x00; // Fn0 block size 128
    func0_[0x109] = 0x40; func0_[0x10A] = 0x10; func0_[0x10B] = 0x00; // Fn1 CIS at 0x1040
    func0_[0x110] = 0x80; func0_[0x111] = 0x00; // Fn1 block size 128

    // Common CIS at 0x1000 (stored at cis_[0x00..]): Atheros AR6002 (0271h:0200h).
    const uint8_t common_cis[] = {
        0x20, 0x04, 0x71, 0x02, 0x00, 0x02, // CISTPL_MANFID: Atheros (0271h), AR6002 (0200h)
        0x22, 0x04, 0x00, 0x80, 0x00, 0x32, // CISTPL_FUNCE: Fn0 max block 128, 25 MHz
        0xFF,
    };
    std::copy(std::begin(common_cis), std::end(common_cis), cis_.begin());
    // Function 1 CIS at 0x1040 (SDIO 2.00 CISTPL_FUNCE, 42 bytes: max block 128, OCR, enable timeout).
    const uint8_t fn1_cis[] = {
        0x22, 0x2A,
        0x01, 0x01, 0x11, 0x00, 0x00, 0x00, 0x00, 0x00, // type=1, info, rev, psn, csa...
        0x00, 0x00, 0x00, 0x00, 0x80, 0x00,             // max block size = 0x0080 (128)
        0x00, 0x80, 0xFF, 0x00,                         // OCR = 0x00FF8000
        0x08, 0x0A, 0x0F, 0x01, 0x01, 0x01,             // power specs
        0x00, 0x00, 0x0A, 0x00,                         // min_bw=0, opt_bw=0
        0x0A, 0x00,                                     // TPLFE_ENABLE_TIMEOUT_VAL = 10 (100 ms)
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // high power specs
        0x00, 0x00, 0x00, 0x00,
        0xFF,
    };
    std::copy(std::begin(fn1_cis), std::end(fn1_cis), cis_.begin() + 0x40);

    // Default AR6002/AR6013 chip ID & host_interest fields in virtual Xtensa memory.
    // Leave hi_board_data_initialized (0x520058 / 0x500458) = 0 until BMI_EXECUTE/BMI_DONE!
    soc_mem_[0x00500400u] = 0x00000000u;
    soc_mem_[0x00500414u] = 0x00000001u;
    const bool ar6013 = board_type_ >= 2u;
    cis_[4] = ar6013 ? 0x01u : 0x00u;
    soc_mem_[0x000040ECu] = ar6013 ? 0x0D000000u : 0x02000001u;
}

bool DsiWifiSdio::IrqPending() const noexcept {
    if (!(func0_[0x02] & 2u)) return false;
    if ((func0_[0x04] & 0x03u) != 0x03u) return false; // CCCR INT_ENABLE (master + fn1)
    uint8_t host_status = 0;
    if (!mbox0_rx_.empty()) host_status |= 0x01u; // MBOX0 RX data available
    if (!bmi_done_) host_status |= 0x10u;         // Counter IRQ (BMI TX credit available)
    return (host_status & host_int_status_enable_) != 0u;
}

uint8_t DsiWifiSdio::ReadFunc0(uint32_t addr) const noexcept {
    if (addr == 0x03u) return func0_[0x02u]; // I/O Ready mirrors I/O Enable
    if (addr == 0x05u) return IrqPending() ? 0x02u : 0x00u; // INT_PENDING bit 1 = Fn1
    if (addr < func0_.size()) return func0_[addr];
    if (addr >= 0x1000u && addr < 0x1000u + cis_.size()) return cis_[addr - 0x1000u];
    return 0;
}

void DsiWifiSdio::WriteFunc0(uint32_t addr, uint8_t value) {
    if (addr == 0x06u && (value & 0x08u)) {
        Reset(); // CCCR I/O Abort reset
        return;
    }
    if (addr < func0_.size() && addr != 0x00u && addr != 0x01u && addr != 0x03u && addr != 0x05u) {
        func0_[addr] = value;
    }
}

uint32_t DsiWifiSdio::ReadInternalWord(uint32_t addr) const noexcept {
    const auto it = soc_mem_.find(addr & ~3u);
    return it != soc_mem_.end() ? it->second : 0u;
}

void DsiWifiSdio::WriteInternalWord(uint32_t addr, uint32_t value) {
    soc_mem_[addr & ~3u] = value;
}

uint8_t DsiWifiSdio::ReadFunc1(uint32_t addr) {
    // MBOX0 RX FIFO (00000h..003FFh or 00800h..00FFFh).
    if (addr < 0x400u || (addr >= 0x800u && addr < 0x1000u)) {
        if (mbox0_rx_.empty()) return 0;
        const uint8_t b = mbox0_rx_.front();
        mbox0_rx_.pop_front();
        return b;
    }
    if (addr == 0x400u) {
        // HOST_INT_STATUS: bit 0 = MBOX0 RX ready, bit 4 = Counter IRQ.
        uint8_t status = 0;
        if (!mbox0_rx_.empty()) status |= 0x01u;
        if (!bmi_done_) status |= 0x10u;
        return status;
    }
    if (addr == 0x403u) return !bmi_done_ ? 0x10u : 0x00u; // COUNTER_INT_STATUS (counter 4 = BMI credit)
    if (addr == 0x404u) return !mbox0_rx_.empty() ? 0x11u : 0x00u; // MBOX_FRAME (SOM0 | EOM0)
    if (addr == 0x405u) return mbox0_rx_.size() >= 4 ? 0x01u : 0x00u; // RX_LOOKAHEAD_VALID (bit 0 = MBOX0)
    if (addr >= 0x408u && addr < 0x40Cu) {
        const size_t idx = addr - 0x408u;
        return idx < mbox0_rx_.size() ? mbox0_rx_[idx] : 0; // RX_LOOKAHEAD0[0..3]
    }
    if (addr == 0x418u) return static_cast<uint8_t>(host_int_status_enable_);
    if (addr >= 0x440u && addr < 0x448u) {
        // COUNT[0..7]: counter 4 = BMI TX command credit (1 while in BMI mode).
        return (addr == 0x444u || addr == 0x440u) ? 1u : 0u;
    }
    if (addr >= 0x450u && addr < 0x458u) {
        // COUNT_DEC[0..7]: reading decrements and returns credit (1 = ready for next BMI/HTC cmd).
        return (addr == 0x454u || addr == 0x450u) ? 1u : 0u;
    }
    if (addr >= 0x474u && addr < 0x478u) {
        return static_cast<uint8_t>(window_data_ >> ((addr - 0x474u) * 8));
    }
    if (addr >= 0x400u && addr < 0x500u) return func1_regs_[addr - 0x400u];
    return 0;
}

void DsiWifiSdio::WriteFunc1(uint32_t addr, uint8_t value) {
    if (addr == 0x418u) {

        host_int_status_enable_ = value;
        return;
    }
    if (addr >= 0x474u && addr < 0x478u) {
        const unsigned shift = (addr - 0x474u) * 8;
        window_data_ = (window_data_ & ~(0xFFu << shift)) | (uint32_t(value) << shift);
        return;
    }
    if (addr >= 0x478u && addr < 0x47Cu) {
        const unsigned shift = (addr - 0x478u) * 8;
        window_write_addr_ = (window_write_addr_ & ~(0xFFu << shift)) | (uint32_t(value) << shift);
        if (addr == 0x478u) {

            WriteInternalWord(window_write_addr_, window_data_);
        }
        return;
    }
    if (addr >= 0x47Cu && addr < 0x480u) {
        const unsigned shift = (addr - 0x47Cu) * 8;
        window_read_addr_ = (window_read_addr_ & ~(0xFFu << shift)) | (uint32_t(value) << shift);
        if (addr == 0x47Cu) {
            window_data_ = ReadInternalWord(window_read_addr_);

        }
        return;
    }
    if (addr >= 0x400u && addr < 0x500u) func1_regs_[addr - 0x400u] = value;
}

uint8_t DsiWifiSdio::ReadByte(uint32_t func, uint32_t addr) {
    if (func == 0) return ReadFunc0(addr);
    if (func == 1) return ReadFunc1(addr);
    return 0;
}

void DsiWifiSdio::WriteByte(uint32_t func, uint32_t addr, uint8_t value) {
    if (func == 0) WriteFunc0(addr, value);
    else if (func == 1) WriteFunc1(addr, value);
}

void DsiWifiSdio::ReadBlock(uint32_t func, uint32_t addr, bool increment, uint8_t* out, uint32_t len) {
    for (uint32_t i = 0; i < len; ++i) {
        out[i] = ReadByte(func, increment ? addr + i : addr);
    }
}

void DsiWifiSdio::WriteBlock(uint32_t func, uint32_t addr, bool increment, const uint8_t* in, uint32_t len) {
    if (func == 1 && (addr < 0x400u || (addr >= 0x800u && addr < 0x1000u))) {
        // MBOX0 TX write: Atheros BMI/HTC transfers terminate when reaching the top of MBOX0 (0FFFh or 03FFh)
        // or in a single CMD53 packet.
        mbox0_tx_accum_.insert(mbox0_tx_accum_.end(), in, in + len);
        const uint32_t end_addr = increment ? addr + len : addr + 1;
        const bool eom = !increment || end_addr == 0x1000u || end_addr == 0x400u || addr == 0x800u;
        if (eom) {
            auto packet = std::move(mbox0_tx_accum_);
            mbox0_tx_accum_.clear();
            HandleMbox0Tx(packet);
        }
        return;
    }
    for (uint32_t i = 0; i < len; ++i) {
        WriteByte(func, increment ? addr + i : addr, in[i]);
    }
}

void DsiWifiSdio::PushRx32(uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) mbox0_rx_.push_back(static_cast<uint8_t>(value >> (i * 8)));
}

void DsiWifiSdio::PushHtcMessage(uint8_t endpoint, const std::vector<uint8_t>& payload) {
    // HTC frame header (6 bytes): endpoint(1), flags(1), payload_len(2 LE), control0(1), control1(1),
    // padded to Fn1 SDIO block boundary (128 bytes) so back-to-back block reads never bleed across packets.
    const size_t start = mbox0_rx_.size();
    mbox0_rx_.push_back(endpoint);
    mbox0_rx_.push_back(0x00u);
    mbox0_rx_.push_back(static_cast<uint8_t>(payload.size()));
    mbox0_rx_.push_back(static_cast<uint8_t>(payload.size() >> 8));
    mbox0_rx_.push_back(0x00u);
    mbox0_rx_.push_back(0x00u);
    for (uint8_t b : payload) mbox0_rx_.push_back(b);
    const size_t blk = std::max<size_t>(1u, static_cast<size_t>(func0_[0x110] | (uint16_t(func0_[0x111]) << 8)));
    const size_t rem = (mbox0_rx_.size() - start) % blk;
    if (rem != 0) mbox0_rx_.insert(mbox0_rx_.end(), blk - rem, 0u);
}

namespace {
void PushHtcTrailerCredits(std::deque<uint8_t>& rx, size_t blk, const std::vector<std::pair<uint8_t, uint8_t>>& credits) {
    const uint8_t rec_len = static_cast<uint8_t>(credits.size() * 2u);
    const uint8_t trailer_len = static_cast<uint8_t>(2u + rec_len);
    const size_t start = rx.size();
    rx.push_back(0x00u);       // ep 0
    rx.push_back(0x02u);       // HTC_FLAGS_RECV_TRAILER
    rx.push_back(trailer_len); // payload_len LE16
    rx.push_back(0x00u);
    rx.push_back(trailer_len); // control0 = trailer_len
    rx.push_back(0x00u);
    rx.push_back(0x01u);       // HTC_RECORD_CREDITS
    rx.push_back(rec_len);
    for (const auto& [ep, count] : credits) {
        rx.push_back(ep);
        rx.push_back(count);
    }
    const size_t rem = (rx.size() - start) % std::max<size_t>(1u, blk);
    if (rem != 0) rx.insert(rx.end(), std::max<size_t>(1u, blk) - rem, 0u);
}
} // namespace

void DsiWifiSdio::HandleMbox0Tx(const std::vector<uint8_t>& packet) {
    if (!bmi_done_) {
        HandleBmiCommand(packet);
    } else {
        HandleHtcPacket(packet);
    }
}

void DsiWifiSdio::HandleBmiCommand(const std::vector<uint8_t>& packet) {
    if (packet.size() < 4) return;
    const uint32_t cmd = ReadLe32(packet.data());

    switch (cmd) {
    case 0x01u: { // BMI_DONE: launch firmware -> mark host_interest ready and emit HTC_MSG_READY_ID.
        bmi_done_ = true;
        PopulateBoardData();
        std::vector<uint8_t> ready;
        AppendLe16(ready, 0x0001u); // HTC_MSG_READY_ID
        AppendLe16(ready, 0x0008u); // credit_count
        AppendLe16(ready, 0x0600u); // credit_size
        ready.push_back(0x06u);     // max_endpoints (0..5)
        ready.push_back(0x00u);
        PushHtcMessage(0x00u, ready);
        break;
    }
    case 0x02u: { // BMI_READ_MEMORY(addr, len)
        if (packet.size() < 12) break;
        const uint32_t addr = ReadLe32(packet.data() + 4);
        const uint32_t len = std::min<uint32_t>(ReadLe32(packet.data() + 8), 4096u);
        for (uint32_t i = 0; i < len; ++i) {
            const uint32_t w = ReadInternalWord(addr + i);
            mbox0_rx_.push_back(static_cast<uint8_t>(w >> (((addr + i) & 3u) * 8)));
        }
        break;
    }
    case 0x03u: { // BMI_WRITE_MEMORY(addr, len, data...)
        if (packet.size() < 12) break;
        const uint32_t addr = ReadLe32(packet.data() + 4);
        const uint32_t len = std::min<uint32_t>(ReadLe32(packet.data() + 8), static_cast<uint32_t>(packet.size() - 12));
        for (uint32_t i = 0; i < len; ++i) {
            const uint32_t a = addr + i;
            const unsigned shift = (a & 3u) * 8;
            const uint32_t w = (ReadInternalWord(a) & ~(0xFFu << shift)) | (uint32_t(packet[12 + i]) << shift);
            WriteInternalWord(a, w);
        }
        break;
    }
    case 0x04u: // BMI_EXECUTE(addr, param) -> 32-bit return value (0 = ok)
        PopulateBoardData();
        PushRx32(0u);
        break;
    case 0x05u: // BMI_SET_APP_START(addr)
        break;
    case 0x06u: // BMI_READ_SOC_REGISTER(addr)
        if (packet.size() >= 8) PushRx32(ReadInternalWord(ReadLe32(packet.data() + 4)));
        break;
    case 0x07u: // BMI_WRITE_SOC_REGISTER(addr, val)
        if (packet.size() >= 12) WriteInternalWord(ReadLe32(packet.data() + 4), ReadLe32(packet.data() + 8));
        break;
    case 0x08u: // BMI_GET_TARGET_INFO (GBATEK AR6002 vs AR6013)
        PushRx32(0xFFFFFFFFu);
        PushRx32(0x0000000Cu);
        PushRx32(board_type_ >= 2u ? 0x23000024u : 0x20000188u); // AR6013 vs AR6002 ROM version
        PushRx32(0x00000002u); // Target Type 2
        break;
    case 0x09u: // BMI_ROMPATCH_INSTALL -> patch ID
        PushRx32(++rompatch_id_);
        break;
    case 0x0Au: case 0x0Bu: case 0x0Cu: case 0x0Du: case 0x0Eu: // ROMPATCH/LZ commands
        break;
    default:
        break;
    }
}

bool DsiWifiSdio::Advance(uint32_t arm7_cycles) {
    if (wmi_ready_delay_ == 0u) return false;
    if (arm7_cycles < wmi_ready_delay_) {
        wmi_ready_delay_ -= arm7_cycles;
        return false;
    }
    wmi_ready_delay_ = 0u;

    const size_t blk = std::max<size_t>(1u, static_cast<size_t>(func0_[0x110] | (uint16_t(func0_[0x111]) << 8)));
    PushHtcTrailerCredits(mbox0_rx_, blk, {{1u, 4u}, {2u, 1u}, {3u, 1u}, {4u, 1u}, {5u, 1u}});
    std::vector<uint8_t> regdom;
    AppendLe16(regdom, 0x1006u); // WMI_REGDOMAIN_EVENTID
    AppendLe32(regdom, board_type_ >= 2u ? 0x80000348u : 0x80000188u);
    PushHtcMessage(static_cast<uint8_t>(wmi_ep_), regdom);
    std::vector<uint8_t> wmi_ready;
    AppendLe16(wmi_ready, 0x1001u); // WMI_READY_EVENTID
    for (uint8_t b : mac_) wmi_ready.push_back(b);
    wmi_ready.push_back(0x02u); // phy_cap (11g)
    wmi_ready.push_back(0x00u);
    AppendLe32(wmi_ready, board_type_ >= 2u ? 0x2300006Cu : 0x2100007Bu); // DSi firmware version
    PushHtcMessage(static_cast<uint8_t>(wmi_ep_), wmi_ready);
    return true;
}

void DsiWifiSdio::HandleHtcPacket(const std::vector<uint8_t>& packet) {
    if (packet.size() < 8) return;
    const uint8_t ep = packet[0];
    const uint16_t payload_len = static_cast<uint16_t>(packet[2] | (uint16_t(packet[3]) << 8));
    if (packet.size() < 6u + payload_len || payload_len < 2) return;
    const uint8_t* payload = packet.data() + 6;
    if (ep == 0) {
        const uint16_t msg_id = static_cast<uint16_t>(payload[0] | (uint16_t(payload[1]) << 8));
        if (msg_id == 0x0002u && payload_len >= 4) { // HTC_MSG_CONNECT_SERVICE_ID
            const uint16_t svc_id = static_cast<uint16_t>(payload[2] | (uint16_t(payload[3]) << 8));
            const uint8_t assigned_ep = (svc_id >= 0x0100u && svc_id <= 0x0104u)
                ? static_cast<uint8_t>((svc_id - 0x0100u) + 1u)
                : 1u;
            if (svc_id == 0x0100u) wmi_ep_ = assigned_ep;
            std::vector<uint8_t> resp;
            AppendLe16(resp, 0x0003u); // HTC_MSG_CONNECT_SERVICE_RESPONSE_ID
            AppendLe16(resp, svc_id);
            resp.push_back(0x00u);     // status = success
            resp.push_back(assigned_ep);
            AppendLe16(resp, 0x0600u); // max_msg_size
            resp.push_back(0x00u);     // meta_len
            resp.push_back(0x00u);
            PushHtcMessage(0x00u, resp);
        } else if (msg_id == 0x0004u || msg_id == 0x0005u) { // HTC_MSG_SETUP_COMPLETE[_EX]_ID
            // Firmware events become visible on the next peripheral clock step.
            wmi_ready_delay_ = 1u;
        }
    } else if (ep == wmi_ep_) {

        const size_t blk = std::max<size_t>(1u, static_cast<size_t>(func0_[0x110] | (uint16_t(func0_[0x111]) << 8)));
        PushHtcTrailerCredits(mbox0_rx_, blk, {{ep, 1u}});
    }
}

void DsiWifiSdio::SyncState(core::StateStream& s) {
    s.Tag("DWIF");
    s.Value(mac_);
    s.Value(board_type_);
    s.Value(func0_);
    s.Value(cis_);
    s.Value(func1_regs_);
    s.Value(window_data_);
    s.Value(window_write_addr_);
    s.Value(window_read_addr_);
    s.Value(bmi_done_);
    s.Value(rompatch_id_);
    s.Value(host_int_status_enable_);
    s.Deque(mbox0_rx_);
    s.Buffer(mbox0_tx_accum_);
    s.Value(wmi_ep_);
    s.Value(wmi_ready_delay_);
    uint32_t mem_count = static_cast<uint32_t>(soc_mem_.size());
    s.Value(mem_count);
    s.Require(mem_count <= 131072u);
    if (s.loading()) {
        soc_mem_.clear();
        for (uint32_t i = 0; i < mem_count; ++i) {
            uint32_t k = 0, v = 0;
            s.Value(k); s.Value(v);
            soc_mem_[k] = v;
        }
    } else {
        std::vector<uint32_t> addresses;
        addresses.reserve(soc_mem_.size());
        for (const auto& [address, value] : soc_mem_) addresses.push_back(address);
        std::sort(addresses.begin(), addresses.end());
        for (uint32_t address : addresses) {
            uint32_t value = soc_mem_.at(address);
            s.Value(address); s.Value(value);
        }
    }
}

} // namespace emugbds::inds
