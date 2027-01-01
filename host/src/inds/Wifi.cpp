#include "emugbds/inds/Wifi.h"
#include "emugbds/core/StateStream.h"

#include <algorithm>
#include <utility>

namespace emugbds::inds {
namespace {

// Register offsets within 4808000h (GBATEK "DS Wifi I/O Map").
constexpr uint32_t kRamFirst = 0x4000u;
constexpr uint32_t kRamEnd = 0x6000u;
constexpr uint32_t kId = 0x000u;
constexpr uint32_t kModeRst = 0x004u;
constexpr uint32_t kModeWep = 0x006u;
constexpr uint32_t kTxStatCnt = 0x008u;
constexpr uint32_t kIf = 0x010u;
constexpr uint32_t kIe = 0x012u;
constexpr uint32_t kMacAddr = 0x018u;
constexpr uint32_t kBssid = 0x020u;
constexpr uint32_t kTxRetryLimit = 0x02Cu;
constexpr uint32_t kRxCnt = 0x030u;
constexpr uint32_t kPowerUs = 0x036u;
constexpr uint32_t kPowerState = 0x03Cu;
constexpr uint32_t kPowerForce = 0x040u;
constexpr uint32_t kRandom = 0x044u;
constexpr uint32_t kRxBegin = 0x050u;
constexpr uint32_t kRxEnd = 0x052u;
constexpr uint32_t kRxWrcsr = 0x054u;
constexpr uint32_t kRxWrAddr = 0x056u;
constexpr uint32_t kRxRdAddr = 0x058u;
constexpr uint32_t kRxReadcsr = 0x05Au;
constexpr uint32_t kRxCount = 0x05Cu;
constexpr uint32_t kRxRdData = 0x060u;
constexpr uint32_t kRxGap = 0x062u;
constexpr uint32_t kRxGapDisp = 0x064u;
constexpr uint32_t kTxWrAddr = 0x068u;
constexpr uint32_t kTxCount = 0x06Cu;
constexpr uint32_t kTxWrData = 0x070u;
constexpr uint32_t kTxGap = 0x074u;
constexpr uint32_t kTxGapDisp = 0x076u;
constexpr uint32_t kTxBeacon = 0x080u;
constexpr uint32_t kListenCount = 0x088u;
constexpr uint32_t kBeaconInt = 0x08Cu;
constexpr uint32_t kListenInt = 0x08Eu;
constexpr uint32_t kTxCmd = 0x090u;
constexpr uint32_t kReply1 = 0x094u;
constexpr uint32_t kReply2 = 0x098u;
constexpr uint32_t kLoc1 = 0x0A0u;
constexpr uint32_t kLoc2 = 0x0A4u;
constexpr uint32_t kLoc3 = 0x0A8u;
constexpr uint32_t kTxReqReset = 0x0ACu;
constexpr uint32_t kTxReqSet = 0x0AEu;
constexpr uint32_t kTxReqRead = 0x0B0u;
constexpr uint32_t kTxBufReset = 0x0B4u;
constexpr uint32_t kTxBusy = 0x0B6u;
constexpr uint32_t kTxStat = 0x0B8u;
constexpr uint32_t kPreamble = 0x0BCu;
constexpr uint32_t kCmdReplyTime = 0x0C4u;
constexpr uint32_t kRxFilter = 0x0D0u;
constexpr uint32_t kUsCountCnt = 0x0E8u;
constexpr uint32_t kUsCompareCnt = 0x0EAu;
constexpr uint32_t kCmdCountCnt = 0x0EEu;
constexpr uint32_t kUsCompare = 0x0F0u; // 4 halfwords
constexpr uint32_t kUsCount = 0x0F8u;   // 4 halfwords
constexpr uint32_t kContentFree = 0x10Cu;
constexpr uint32_t kPreBeacon = 0x110u;
constexpr uint32_t kCmdCount = 0x118u;
constexpr uint32_t kBeaconCount = 0x11Cu;
constexpr uint32_t kPostBeacon = 0x134u;
constexpr uint32_t kBbCnt = 0x158u;
constexpr uint32_t kBbWrite = 0x15Au;
constexpr uint32_t kBbRead = 0x15Cu;
constexpr uint32_t kBbBusy = 0x15Eu;
constexpr uint32_t kRfData2 = 0x17Cu;
constexpr uint32_t kRfData1 = 0x17Eu;
constexpr uint32_t kRfBusy = 0x180u;
constexpr uint32_t kRfCnt = 0x184u;
constexpr uint32_t kTxHdrCnt = 0x194u;
constexpr uint32_t kRfPins = 0x19Cu;
constexpr uint32_t kRxStatFirst = 0x1B0u;
constexpr uint32_t kRxStatLast = 0x1BEu;
constexpr uint32_t kTxErrCount = 0x1C0u;
constexpr uint32_t kRxCountStat = 0x1C4u;
constexpr uint32_t kCmdStatFirst = 0x1D0u;
constexpr uint32_t kCmdStatLast = 0x1DEu;
constexpr uint32_t kTxSeqNo = 0x210u;
constexpr uint32_t kRfStatus = 0x214u;
constexpr uint32_t kIfSet = 0x21Cu;
constexpr uint32_t kRxTxAddr = 0x268u;
constexpr uint16_t kChipId = 0x1440u; // original DS

// W_IF bits
constexpr uint32_t kIrqRxDone = 1u << 0;
constexpr uint32_t kIrqTxDone = 1u << 1;
constexpr uint32_t kIrqTxError = 1u << 3;
constexpr uint32_t kIrqTxErrorHalf = 1u << 5;
constexpr uint32_t kIrqRxStart = 1u << 6;
constexpr uint32_t kIrqTxStart = 1u << 7;
constexpr uint32_t kIrqTxCount = 1u << 8;
constexpr uint32_t kIrqRxCount = 1u << 9;
constexpr uint32_t kIrqWakeup = 1u << 11;
constexpr uint32_t kIrqCmdDone = 1u << 12;
constexpr uint32_t kIrqPostBeacon = 1u << 13;
constexpr uint32_t kIrqBeacon = 1u << 14;
constexpr uint32_t kIrqPreBeacon = 1u << 15;

constexpr uint64_t kCyclesPerSecond = 33513982u; // ARM7 clock
constexpr uint64_t kWakeupUs = 1000u;             // a queued power enable completes after about 1 ms
constexpr uint32_t kTxHeaderBytes = 12u;
constexpr uint32_t kIeeeHeaderBytes = 24u;

uint32_t SlotBit(uint32_t slot) noexcept { return 1u << slot; } // TxSlot order = W_TXREQ bits

} // namespace

void Wifi::Reset() noexcept {
    if (linked_ && link_ != nullptr) {
        link_->Leave();
    }
    linked_ = false;
    sent_.clear();
    peers_.clear();
    regs_ = {};
    ram_ = {};
    baseband_ = {};
    baseband_[0x00u] = 0x6Du; // read-only chip ID
    baseband_[0x5Du] = 0x01u; // read-only
    rf_ = {};
    // Power-on values (the [Init] column of GBATEK's I/O map).
    constexpr std::pair<uint32_t, uint16_t> kInit[] = {
        {0x02Cu, 0x0707u}, {0x036u, 0x0001u}, {0x038u, 0x0003u}, {0x03Cu, 0x0200u}, {0x050u, 0x4000u},
        {0x052u, 0x4800u}, {0x08Cu, 0x0064u}, {0x09Cu, 0x0050u}, {0x0B0u, 0x0010u}, {0x0BCu, 0x0001u},
        {0x0D0u, 0x0401u}, {0x0D4u, 0x0001u}, {0x0D8u, 0x0004u}, {0x0DAu, 0x0602u}, {0x0E0u, 0x0008u},
        {0x0ECu, 0x3F03u}, {0x0EEu, 0x0001u}, {0x0F0u, 0xFC00u}, {0x0F2u, 0xFFFFu}, {0x0F4u, 0xFFFFu},
        {0x0F6u, 0xFFFFu}, {0x120u, 0x0048u}, {0x122u, 0x4840u}, {0x130u, 0x0142u}, {0x132u, 0x8064u},
        {0x134u, 0xFFFFu}, {0x142u, 0x2443u}, {0x144u, 0x0042u}, {0x146u, 0x0016u}, {0x148u, 0x0016u},
        {0x14Au, 0x0016u}, {0x14Cu, 0x162Cu}, {0x150u, 0x0204u}, {0x154u, 0x0058u}, {0x158u, 0x00B5u},
        {0x15Cu, 0x00B5u}, {0x160u, 0x0100u}, {0x168u, 0x800Du}, {0x17Cu, 0x0800u}, {0x17Eu, 0xC008u},
        {0x184u, 0x0018u}, {0x19Cu, 0x0004u}, {0x1A2u, 0x0001u}, {0x214u, 0x0009u}, {0x224u, 0x0003u},
        {0x230u, 0x0047u}, {0x234u, 0x0EFFu}, {0x268u, 0x0005u}, {0x278u, 0x000Fu},
    };
    for (const auto& [offset, value] : kInit) {
        Reg(offset) = value;
    }
    us_count_ = 0u;
    now_us_ = 0u;
    cycle_remainder_ = 0u;
    pending_cycles_ = 0u;
    cmd_us_ = 0u;
    random_ = 0x7FFu;
    random_latch_ = 0u;
    random_cycles_ = 0u;
    power_wake_us_ = 0u;
    rx_read_latch_ = 0u;
    tx_ = {};
    tx_retries_left_ = 0u;
    cmd_wait_ = {};
    cmd_ack_due_ = false;
    reply_due_ = false;
    irq_line_ = false;
    irq_raised_ = false;
    transmitted_.clear();
}


void Wifi::ResetPorts(uint32_t group) noexcept {
    // GBATEK "DS Wifi Control": the ports W_MODE_RST bit 13 and bit 14 reset.
    if (group == 13u) {
        for (const auto& [offset, value] : {std::pair{0x056u, 0x0000u}, {0x0C0u, 0x0000u}, {0x0C4u, 0x0000u},
                                            {0x1A4u, 0x0000u}, {0x278u, 0x000Fu}}) {
            Reg(offset) = static_cast<uint16_t>(value);
        }
        return;
    }
    for (const auto& [offset, value] : {
             std::pair{0x006u, 0x0000u}, {0x008u, 0x0000u}, {0x00Au, 0x0000u}, {0x018u, 0x0000u}, {0x01Au, 0x0000u},
             {0x01Cu, 0x0000u}, {0x020u, 0x0000u}, {0x022u, 0x0000u}, {0x024u, 0x0000u}, {0x028u, 0x0000u},
             {0x02Au, 0x0000u}, {0x02Cu, 0x0707u}, {0x02Eu, 0x0000u}, {0x050u, 0x4000u}, {0x052u, 0x4800u},
             {0x084u, 0x0000u}, {0x0BCu, 0x0001u}, {0x0D0u, 0x0401u}, {0x0D4u, 0x0001u}, {0x0E0u, 0x0008u},
             {0x0ECu, 0x3F03u}, {0x194u, 0x0000u}, {0x198u, 0x0000u}, {0x1A2u, 0x0001u}, {0x224u, 0x0003u},
             {0x230u, 0x0047u}}) {
        Reg(offset) = static_cast<uint16_t>(value);
    }
}


void Wifi::SetIrq(uint32_t bits) noexcept {
    Reg(kIf) = static_cast<uint16_t>(Reg(kIf) | (bits & ~0x0400u)); // there is no IRQ10
    UpdateIrqLine();
}


void Wifi::UpdateIrqLine() noexcept {
    const bool line = (Reg(kIf) & Reg(kIe)) != 0u;
    if (line && !irq_line_) {
        irq_raised_ = true; // IF.Bit24 only on the change from zero to non-zero
    }
    irq_line_ = line;
}


uint16_t Wifi::NextRandom() noexcept {
    // X = (X AND 1) XOR (X ROL 1) within 11 bits, once per 33.51 MHz cycle; the sequence repeats
    // after 5FDh values. A read returns the value latched by the previous read.
    for (uint64_t steps = random_cycles_ % 0x5FDu; steps != 0u; --steps) {
        random_ = static_cast<uint16_t>((random_ & 1u) ^ (((random_ << 1u) | (random_ >> 10u)) & 0x7FFu));
    }
    random_cycles_ = 0u;
    const uint16_t old = random_latch_;
    random_latch_ = random_;
    return old;
}


void Wifi::Sync() {
    const uint64_t cycles = pending_cycles_;
    pending_cycles_ = 0u;
    random_cycles_ += cycles;
    cycle_remainder_ += cycles * 1000000u;
    const uint64_t us = cycle_remainder_ / kCyclesPerSecond;
    cycle_remainder_ %= kCyclesPerSecond;
    if (us != 0u) {
        AdvanceMicroseconds(us);
    }
}


void Wifi::AdvanceMicroseconds(uint64_t count) {
    // Event by event, so that what follows an event (a retry, the next frame) starts at its time.
    const uint64_t target = now_us_ + count;
    for (;;) {
        // Join the air while powered and enabled, leave it when quiet.
        const bool active = link_ != nullptr && Active();
        if (active && !linked_) {
            linked_ = true;
            next_exchange_us_ = now_us_ + kQuantumUs;
        } else if (!active && linked_) {
            linked_ = false;
            sent_.clear();
            peers_.clear();
            if (link_ != nullptr) {
                link_->Leave();
            }
        }
        uint64_t next = target;
        if (linked_) {
            next = std::min(next, next_exchange_us_);
        }
        if (tx_.slot != TxSlot::None) {
            next = std::min(next, tx_.started ? tx_.end_us : tx_.start_us);
        }
        if (power_wake_us_ != 0u) {
            next = std::min(next, power_wake_us_);
        }
        if (next > now_us_) {
            AdvanceClock(next - now_us_);
        }
        if (power_wake_us_ != 0u && now_us_ >= power_wake_us_) {
            power_wake_us_ = 0u;
            Reg(kPowerState) = static_cast<uint16_t>(Reg(kPowerState) & ~0x0302u); // powered, request done
            Reg(kRfStatus) = 1u;
            SetIrq(kIrqWakeup);
            StartNextTransmit();
        }
        if (linked_ && now_us_ >= next_exchange_us_) {
            next_exchange_us_ += kQuantumUs;
            ExchangeWithLink();
            continue;
        }
        // The frame on the air: IRQ07 after the preamble, IRQ01 at the end.
        if (tx_.slot != TxSlot::None && !tx_.started && now_us_ >= tx_.start_us) {
            TransmitStarted();
        } else if (tx_.slot != TxSlot::None && tx_.started && now_us_ >= tx_.end_us) {
            TransmitEnded();
        } else if (now_us_ >= target) {
            return;
        }
    }
}


void Wifi::AdvanceClock(uint64_t count) {
    now_us_ += count;
    Reg(kContentFree) = static_cast<uint16_t>(Reg(kContentFree) > count ? Reg(kContentFree) - count : 0u);
    if ((Reg(kCmdCountCnt) & 1u) != 0u && Reg(kCmdCount) != 0u) {
        cmd_us_ += static_cast<uint32_t>(count);
        const uint32_t steps = cmd_us_ / 10u; // W_CMD_COUNT counts 10 us steps
        cmd_us_ %= 10u;
        Reg(kCmdCount) = static_cast<uint16_t>(Reg(kCmdCount) > steps ? Reg(kCmdCount) - steps : 0u);
        if (Reg(kCmdCount) == 0u && cmd_wait_.active && !cmd_ack_due_) {
            cmd_ack_due_ = true; // time is up for the missing replies
            StartNextTransmit();
        }
    }
    if ((Reg(kUsCountCnt) & 1u) != 0u && (Reg(kPowerUs) & 1u) == 0u) {
        uint64_t left = count;
        while (left != 0u) {
            const uint64_t to_boundary = 1024u - (us_count_ & 1023u);
            const uint64_t step = std::min(left, to_boundary);
            // IRQ15 comes W_PRE_BEACON microseconds before the W_BEACON_COUNT'th millisecond boundary.
            if ((Reg(kUsCompareCnt) & 1u) != 0u && Reg(kBeaconCount) != 0u && Reg(kPreBeacon) != 0u) {
                const uint64_t beacon_at = (us_count_ & ~uint64_t{1023u}) + uint64_t{Reg(kBeaconCount)} * 1024u;
                const uint64_t pre_at = beacon_at > Reg(kPreBeacon) ? beacon_at - Reg(kPreBeacon) : 0u;
                if (pre_at > us_count_ && pre_at <= us_count_ + step) {
                    SetIrq(kIrqPreBeacon);
                }
            }
            us_count_ += step;
            left -= step;
            if ((us_count_ & 1023u) != 0u) {
                continue;
            }
            // A "millisecond" (1024 us) boundary.
            if (Reg(kPostBeacon) != 0u && --Reg(kPostBeacon) == 0u) {
                SetIrq(kIrqPostBeacon);
            }
            uint64_t compare = 0u;
            for (uint32_t i = 0u; i < 4u; ++i) {
                compare |= static_cast<uint64_t>(Reg(kUsCompare + i * 2u)) << (i * 16u);
            }
            const bool compare_match = (us_count_ & ~uint64_t{1023u}) == (compare & ~uint64_t{1023u});
            bool beacon = false;
            if (Reg(kBeaconCount) != 0u && --Reg(kBeaconCount) == 0u) {
                beacon = true;
            }
            if (beacon || compare_match) {
                BeaconInterrupt(false);
            }
        }
    }
}


void Wifi::BeaconInterrupt(bool forced) {
    // GBATEK "IRQ14 Notes".
    if (!forced) {
        Reg(kBeaconCount) = Reg(kBeaconInt);
    }
    if ((Reg(kUsCompareCnt) & 1u) == 0u && !forced) {
        return;
    }
    SetIrq(kIrqBeacon);
    Reg(kPostBeacon) = 0xFFFFu;
    Reg(kTxReqRead) = static_cast<uint16_t>(Reg(kTxReqRead) & 0xFFF2u);
    if (Reg(kListenCount) == 0u) {
        Reg(kListenCount) = Reg(kListenInt);
    }
    Reg(kListenCount) = static_cast<uint16_t>((Reg(kListenCount) - 1u) & 0xFFu);
    if ((Reg(kTxBeacon) & 0x8000u) != 0u) {
        Reg(kTxBusy) = static_cast<uint16_t>(Reg(kTxBusy) | 0x10u);
        StartNextTransmit();
    }
}


void Wifi::StartNextTransmit() {
    if (tx_.slot != TxSlot::None || (Reg(kModeRst) & 1u) == 0u || (Reg(kPowerState) & 0x0200u) != 0u) {
        return; // busy, transmitter disabled, or powered down
    }
    // Beacons in their timeslot first, then LOC3, LOC2, LOC1, and the multiplay CMD.
    TxSlot slot = TxSlot::None;
    uint32_t location = 0u;
    const uint16_t request = Reg(kTxReqRead);
    if (cmd_ack_due_) {
        cmd_ack_due_ = false;
        StartTransmit(TxSlot::CmdAck, cmd_wait_.header / 2u);
        return;
    }
    if (reply_due_) {
        reply_due_ = false;
        StartTransmit(TxSlot::Reply, Reg(kReply2));
        return;
    }
    if ((Reg(kTxBusy) & 0x10u) != 0u && (Reg(kTxBeacon) & 0x8000u) != 0u) {
        slot = TxSlot::Beacon;
        location = Reg(kTxBeacon);
    } else {
        for (const auto& [candidate, offset] : {std::pair{TxSlot::Loc3, kLoc3}, {TxSlot::Loc2, kLoc2},
                                                {TxSlot::Loc1, kLoc1}, {TxSlot::Cmd, kTxCmd}}) {
            const bool waiting = candidate == TxSlot::Cmd && cmd_wait_.active; // sent, replies pending
            if ((request & SlotBit(static_cast<uint32_t>(candidate))) != 0u && (Reg(offset) & 0x8000u) != 0u && !waiting) {
                slot = candidate;
                location = Reg(offset);
                break;
            }
        }
    }
    if (slot == TxSlot::None) {
        return;
    }
    tx_retries_left_ = Reg(kTxRetryLimit) & 0xFFu;
    StartTransmit(slot, location);
}


void Wifi::StartTransmit(TxSlot slot, uint32_t location) {
    tx_last_slot_ = slot;
    tx_ = {};
    tx_.slot = slot;
    tx_.address = (location & 0x0FFFu) * 2u;
    if (slot <= TxSlot::Loc3) {
        Reg(kTxBusy) = static_cast<uint16_t>(Reg(kTxBusy) | SlotBit(static_cast<uint32_t>(slot)));
    }
    // Air time: the preamble (192 us long, 96 us short at 2 Mbit/s), then the frame at 1 or 2 Mbit/s.
    // The hardware's own frames (CMD ACK, empty reply) go at 2 Mbit/s.
    const bool generated = slot == TxSlot::CmdAck || (slot == TxSlot::Reply && (location & 0x8000u) == 0u);
    const bool two_mbit = generated || (Ram(tx_.address + 8u) & 0xFFu) == 0x14u;
    const uint32_t length = slot == TxSlot::CmdAck ? 32u : generated ? 28u : Ram(tx_.address + 10u) & 0x3FFFu;
    const uint64_t preamble = two_mbit && (Reg(kPreamble) & 4u) != 0u ? 96u : 192u;
    tx_.start_us = now_us_ + preamble;
    tx_.end_us = tx_.start_us + length * 8u / (two_mbit ? 2u : 1u);
    Reg(kRfStatus) = 3u;
    Reg(kRfPins) = 0x0046u;
}


void Wifi::TransmitStarted() {
    tx_.started = true;
    SetIrq(kIrqTxStart);
    Reg(kRfPins) = static_cast<uint16_t>(Reg(kRfPins) | 2u);
    Reg(kRxTxAddr) = static_cast<uint16_t>((tx_.address / 2u) & 0x0FFFu);
    // IRQ07 replaces the IEEE Sequence Control with W_TX_SEQNO * 10h (unless disabled).
    const uint16_t location = tx_.slot == TxSlot::Beacon ? Reg(kTxBeacon)
        : tx_.slot == TxSlot::Loc1 ? Reg(kLoc1) : tx_.slot == TxSlot::Loc2 ? Reg(kLoc2)
        : tx_.slot == TxSlot::Loc3 ? Reg(kLoc3) : Reg(kTxCmd);
    if (tx_.slot == TxSlot::Reply || tx_.slot == TxSlot::CmdAck) {
        // The hardware's sequence numbers: a reply from REPLY2 carries W_TX_SEQNO (counted when
        // REPLY1 moved in); the CMD ACK and the empty reply have theirs built in.
        if (tx_.slot == TxSlot::Reply && (Reg(kReply2) & 0x8000u) != 0u) {
            Ram(tx_.address + kTxHeaderBytes + 22u) = static_cast<uint16_t>(Reg(kTxSeqNo) << 4u);
        }
        return;
    }
    const bool own_sequence = tx_.slot != TxSlot::Beacon && (location & 0x2000u) != 0u;
    const bool header_keeps = (Ram(tx_.address + 4u) & 0xFFu) != 0u || (Reg(kTxHdrCnt) & 4u) != 0u;
    if (!own_sequence && !header_keeps) {
        Ram(tx_.address + kTxHeaderBytes + 22u) = static_cast<uint16_t>(Reg(kTxSeqNo) << 4u);
        Reg(kTxSeqNo) = static_cast<uint16_t>((Reg(kTxSeqNo) + 1u) & 0x0FFFu);
    }
}



void Wifi::TransmitEnded() {
    const TxSlot slot = tx_.slot;
    const uint32_t header = tx_.address;
    // The frame as it goes out: IEEE header + body, without the 4-byte FCS.
    std::vector<uint8_t> frame = GeneratedFrame(slot);
    if (frame.empty()) {
        const uint32_t length = Ram(header + 10u) & 0x3FFFu;
        frame.resize(length > 4u ? length - 4u : 0u);
        for (uint32_t i = 0u; i < frame.size(); ++i) {
            const uint16_t half = Ram(header + kTxHeaderBytes + (i & ~1u));
            frame[i] = static_cast<uint8_t>((i & 1u) != 0u ? half >> 8u : half);
        }
    }
    if (slot == TxSlot::Beacon && frame.size() >= kIeeeHeaderBytes + 8u) {
        for (uint32_t i = 0u; i < 8u; ++i) { // the timestamp the receivers see
            frame[kIeeeHeaderBytes + i] = static_cast<uint8_t>(us_count_ >> (i * 8u));
        }
    }
    // A frame to one console needs its ACK: there is one when that console is on the link.
    // shortcut: the ACK does not depend on whether the other console accepted the frame.
    bool acknowledged = frame.size() >= 10u && (frame[4] & 1u) != 0u; // group addresses need none
    for (const MacAddress& peer : peers_) {
        acknowledged = acknowledged || (frame.size() >= 10u && std::equal(peer.begin(), peer.end(), frame.begin() + 4));
    }
    if (linked_) {
        const bool two_mbit = slot == TxSlot::CmdAck || slot == TxSlot::Reply || (Ram(header + 8u) & 0xFFu) == 0x14u;
        const uint8_t aid = slot == TxSlot::Reply ? static_cast<uint8_t>(Reg(0x028u) & 0x0Fu) : 0u;
        sent_.push_back({static_cast<uint16_t>(two_mbit ? 20u : 10u), aid, Channel(), frame});
    } else if (transmitted_.size() < 64u) {
        transmitted_.push_back(frame);
    }
    tx_ = {};
    Reg(kRfPins) = 0x0084u;
    Reg(kRfStatus) = 1u;

    if (slot == TxSlot::Beacon) {
        Ram(header) = 0x0001u;
        Reg(kTxBusy) = static_cast<uint16_t>(Reg(kTxBusy) & ~0x10u);
        if ((Reg(kTxStatCnt) & 0x8000u) != 0u) {
            Reg(kTxStat) = 0x0301u;
            SetIrq(kIrqTxDone);
        }
    } else if (slot == TxSlot::Cmd) {
        // Multiplay CMD: wait for the slaves named in body[2] to reply (or for W_CMD_COUNT to run out).
        const uint16_t slaves = frame.size() >= kIeeeHeaderBytes + 4u
            ? static_cast<uint16_t>((frame[kIeeeHeaderBytes + 2u] | (frame[kIeeeHeaderBytes + 3u] << 8u)) & 0xFFFEu) : 0u;
        if ((Reg(kTxStatCnt) & 0x4000u) != 0u) {
            Reg(kTxStat) = 0x0800u;
            SetIrq(kIrqTxDone);
        }
        cmd_wait_ = {true, 0u, slaves, 0u, 0u, header};
        // shortcut: a CMD whose replies are missing is not sent again while W_CMD_COUNT lasts.
        cmd_ack_due_ = slaves == 0u || Reg(kCmdCount) == 0u || (Reg(kCmdCountCnt) & 1u) == 0u;
        tx_last_slot_ = TxSlot::None;
    } else if (slot == TxSlot::CmdAck) {
        Reg(kTxSeqNo) = static_cast<uint16_t>((Reg(kTxSeqNo) + 1u) & 0x0FFFu); // the ACK used one (GBATEK)
        FinishCmd();
    } else if (slot == TxSlot::Reply) {
        if ((Reg(kReply2) & 0x8000u) == 0u) {
            Reg(kTxSeqNo) = static_cast<uint16_t>((Reg(kTxSeqNo) + 1u) & 0x0FFFu); // empty reply
        } else if ((Reg(kTxStatCnt) & 0x1000u) != 0u) {
            Reg(kTxStat) = 0x0401u;
            SetIrq(kIrqTxDone);
        }
    } else {
        const uint32_t offset = slot == TxSlot::Loc1 ? kLoc1 : slot == TxSlot::Loc2 ? kLoc2 : kLoc3;
        const uint32_t which = slot == TxSlot::Loc1 ? 0u : slot == TxSlot::Loc2 ? 1u : 2u;
        SetIrq(kIrqTxDone); // after every transmit, retries included
        Ram(header + 5u) = static_cast<uint16_t>(Ram(header + 4u) & 0x00FFu);
        if (!acknowledged) {
            const uint32_t errors = std::min<uint32_t>((Reg(kTxErrCount) & 0xFFu) + 1u, 0xFFu);
            Reg(kTxErrCount) = static_cast<uint16_t>(errors);
            SetIrq(kIrqTxError | (errors > 0x7Fu ? kIrqTxErrorHalf : 0u));
            // A retry goes out again from the same slot, if it is still requested.
            const bool requested = (Reg(kTxReqRead) & SlotBit(static_cast<uint32_t>(slot))) != 0u &&
                (Reg(offset) & 0x8000u) != 0u && (Reg(kModeRst) & 1u) != 0u && (Reg(kPowerState) & 0x0200u) == 0u;
            if (tx_retries_left_ != 0u && requested) {
                --tx_retries_left_;
                Reg(kTxRetryLimit) = static_cast<uint16_t>((Reg(kTxRetryLimit) & 0xFF00u) | tx_retries_left_);
                Ram(header) = 0x0000u; // retrying
                StartTransmit(slot, Reg(offset));
                return;
            }
        }
        const uint16_t location = Reg(offset);
        Ram(header) = acknowledged ? 0x0001u : 0x0003u;
        Reg(kTxStat) = static_cast<uint16_t>((acknowledged ? 0x0001u : 0x0003u) | (which << 12u) | ((location & 0x1000u) != 0u ? 0x0700u : 0u));
        Reg(offset) = static_cast<uint16_t>(location & 0x7FFFu);
        Reg(kTxBusy) = static_cast<uint16_t>(Reg(kTxBusy) & ~SlotBit(static_cast<uint32_t>(slot)));
        tx_last_slot_ = TxSlot::None;
    }
    StartNextTransmit();
}


std::vector<uint8_t> Wifi::GeneratedFrame(TxSlot slot) {
    // The frames the hardware makes itself: the CMD ACK, and an empty reply when REPLY2 is unset.
    const bool empty_reply = slot == TxSlot::Reply && (Reg(kReply2) & 0x8000u) == 0u;
    if (slot != TxSlot::CmdAck && !empty_reply) {
        return {};
    }
    std::vector<uint8_t> frame(slot == TxSlot::CmdAck ? kIeeeHeaderBytes + 4u : kIeeeHeaderBytes, 0u);
    const MacAddress mac = Mac();
    const uint8_t group_last = slot == TxSlot::CmdAck ? 0x03u : 0x10u; // 03:09:BF:00:00:03 or ...:10
    const uint8_t destination[6] = {0x03u, 0x09u, 0xBFu, 0x00u, 0x00u, group_last};
    frame[0] = slot == TxSlot::CmdAck ? 0x18u : 0x58u; // FC 0218h (CMD ACK) or 0158h (empty reply)
    frame[1] = slot == TxSlot::CmdAck ? 0x02u : 0x01u;
    std::copy(destination, destination + 6, frame.begin() + 4);
    std::copy(mac.begin(), mac.end(), frame.begin() + 10);
    for (uint32_t i = 0u; i < 6u; ++i) {
        frame[16u + i] = static_cast<uint8_t>(Reg(kBssid + (i & ~1u)) >> ((i & 1u) * 8u));
    }
    uint16_t sequence = static_cast<uint16_t>(Reg(kTxSeqNo) << 4u);
    if (slot == TxSlot::CmdAck) {
        // One higher than the CMD's sequence number; the body has the slaves that did not reply.
        sequence = static_cast<uint16_t>(Ram(cmd_wait_.header + kTxHeaderBytes + 22u) + 0x10u);
        const uint16_t errors = static_cast<uint16_t>(cmd_wait_.expected & ~cmd_wait_.replied);
        frame[kIeeeHeaderBytes + 0u] = 0x46u;
        frame[kIeeeHeaderBytes + 2u] = static_cast<uint8_t>(errors);
        frame[kIeeeHeaderBytes + 3u] = static_cast<uint8_t>(errors >> 8u);
    }
    frame[22] = static_cast<uint8_t>(sequence);
    frame[23] = static_cast<uint8_t>(sequence >> 8u);
    return frame;
}


void Wifi::FinishCmd() {
    const uint32_t header = cmd_wait_.header;
    const uint16_t errors = static_cast<uint16_t>(cmd_wait_.expected & ~cmd_wait_.replied);
    for (uint32_t slave = 1u; slave < 16u; ++slave) {
        if ((errors & (1u << slave)) != 0u) { // missing replies count per slave
            uint16_t& counter = Reg(kCmdStatFirst + (slave & ~1u));
            const uint32_t shift = (slave & 1u) * 8u;
            if (((counter >> shift) & 0xFFu) != 0xFFu) {
                counter = static_cast<uint16_t>(counter + (1u << shift));
            }
        }
    }
    Ram(header) = errors != 0u ? 0x0005u : 0x0001u;
    Ram(header + 2u) = errors;
    Reg(kTxCmd) = static_cast<uint16_t>(Reg(kTxCmd) & 0x7FFFu);
    Reg(kTxBusy) = static_cast<uint16_t>(Reg(kTxBusy) & ~SlotBit(static_cast<uint32_t>(TxSlot::Cmd)));
    if ((Reg(kTxStatCnt) & 0x2000u) != 0u) {
        Reg(kTxStat) = 0x0B01u;
        SetIrq(kIrqTxDone);
    }
    cmd_wait_ = {};
    cmd_ack_due_ = false; // a timeout or late reply while the ACK was on the air ends nothing more
    SetIrq(kIrqCmdDone);
}


uint32_t Wifi::RxSpace() const noexcept {
    const uint32_t begin = Reg(kRxBegin) & 0x1FFEu;
    const uint32_t end = Reg(kRxEnd) & 0x1FFEu;
    const uint32_t write = (Reg(kRxWrcsr) & 0x0FFFu) * 2u;
    const uint32_t read = (Reg(kRxReadcsr) & 0x0FFFu) * 2u;
    if (end <= begin || write < begin || write >= end || read < begin || read >= end) {
        return 0u; // no usable buffer: nothing is stored
    }
    const uint32_t used = read > write ? write + (end - begin) - read : write - read;
    const uint32_t size = end - begin;
    return used + 4u < size ? size - used - 4u : 0u; // the write cursor never catches up with the read one
}


bool Wifi::Active() const noexcept {
    return (Reg(kModeRst) & 1u) != 0u && (Reg(kPowerState) & 0x0200u) == 0u;
}


void Wifi::LoadChannelTable(const std::vector<uint8_t>& firmware) {
    channels_ = {};
    if (firmware.size() < 0x200u) {
        return;
    }
    if (firmware[0x40u] == 3u) {
        // Type3: after the initial RF values and the per-channel BB entries, each RF entry is
        // an index and 14 bytes of data, one per channel.
        uint32_t at = 0xCEu + firmware[0x42u];
        if (at >= 0x200u) {
            return;
        }
        at += 1u + firmware[at] * 15u;
        const uint32_t count = std::min<uint32_t>(firmware[0x43u], 2u);
        if (at + count * 15u > 0x200u) {
            return;
        }
        for (uint32_t k = 0u; k < count; ++k, at += 15u) {
            channels_.index[k] = static_cast<uint8_t>(firmware[at] & 0x3Fu);
            for (uint32_t ch = 0u; ch < 14u; ++ch) {
                channels_.values[ch][k] = firmware[at + 1u + ch];
            }
        }
        channels_.count = count;
        return;
    }
    // Type2: two 24-bit values (4-bit index, 18-bit data) for RF[5] and RF[6] per channel.
    for (uint32_t ch = 0u; ch < 14u; ++ch) {
        for (uint32_t k = 0u; k < 2u; ++k) {
            const uint32_t at = 0xF2u + ch * 6u + k * 3u;
            const uint32_t value = firmware[at] | (firmware[at + 1u] << 8u) | (firmware[at + 2u] << 16u);
            channels_.index[k] = static_cast<uint8_t>((value >> 18u) & 0x1Fu);
            channels_.values[ch][k] = value & 0x3FFFFu;
        }
    }
    // A blank table names other registers, and would match every channel.
    channels_.count = channels_.index[0] == 5u && channels_.index[1] == 6u ? 2u : 0u;
}


uint8_t Wifi::Channel() const noexcept {
    for (uint32_t ch = 0u; ch < 14u && channels_.count != 0u; ++ch) {
        bool match = true;
        for (uint32_t k = 0u; k < channels_.count; ++k) {
            match = match && (rf_[channels_.index[k]] & 0x3FFFFu) == channels_.values[ch][k];
        }
        if (match) {
            return static_cast<uint8_t>(ch + 1u);
        }
    }
    return 0u; // no table, or between the writes of a channel change
}


MacAddress Wifi::Mac() const noexcept {
    MacAddress mac{};
    for (uint32_t i = 0u; i < 6u; ++i) {
        mac[i] = static_cast<uint8_t>(Reg(kMacAddr + (i & ~1u)) >> ((i & 1u) * 8u));
    }
    return mac;
}


void Wifi::ExchangeWithLink() {
    std::vector<WifiPacket> received;
    link_->Exchange(Mac(), sent_, received, peers_);
    sent_.clear();
    for (const WifiPacket& packet : received) {
        Accept(packet.frame, packet.rate, packet.aid, packet.channel);
    }
}


bool Wifi::Receive(const std::vector<uint8_t>& frame, uint16_t rate) {
    Sync();
    return Accept(frame, rate, 0u, 0u);
}


bool Wifi::Accept(const std::vector<uint8_t>& frame, uint16_t rate, uint8_t aid, uint8_t channel) {
    const uint8_t tuned = Channel();
    if (channel != 0u && tuned != 0u && channel != tuned) {
        return false; // sent on another channel: not heard here
    }
    if ((Reg(kRxCnt) & 0x8000u) == 0u || (Reg(kModeRst) & 1u) == 0u || (Reg(kPowerState) & 0x0200u) != 0u ||
        frame.size() < 10u) {
        return false;
    }
    // Address filter (GBATEK "W_RXFILTER"): to this console, or to a group in our BSS or any BSS.
    const auto mac_byte = [this](uint32_t base, uint32_t i) {
        return static_cast<uint8_t>(Reg(base + (i & ~1u)) >> ((i & 1u) * 8u));
    };
    bool to_us = true;
    bool same_bss = frame.size() >= 22u;
    for (uint32_t i = 0u; i < 6u; ++i) {
        to_us = to_us && frame[4u + i] == mac_byte(kMacAddr, i);
        same_bss = same_bss && frame[16u + i] == mac_byte(kBssid, i);
    }
    const bool group = (frame[4] & 1u) != 0u;
    if (!to_us && !(group && (same_bss || (Reg(kRxFilter) & 1u) != 0u))) {
        return false;
    }
    // Multiplay: as host, a reply from a slave we wait for (to 03:09:BF:00:00:10 or to our MAC, so
    // known by the sender's AID); as slave, a CMD naming us.
    const bool multiplay_group = frame[4] == 0x03u && frame[5] == 0x09u && frame[6] == 0xBFu && frame[7] == 0u && frame[8] == 0u;
    const uint16_t control_field = static_cast<uint16_t>(frame[0] | (frame[1] << 8u));
    if (cmd_wait_.active && !cmd_ack_due_ && aid >= 1u && aid <= 15u) {
        cmd_wait_.replied = static_cast<uint16_t>(cmd_wait_.replied | (1u << aid));
        if ((cmd_wait_.replied & cmd_wait_.expected) == cmd_wait_.expected) {
            cmd_ack_due_ = true;
            StartNextTransmit();
        }
    }
    const uint32_t self = Reg(0x028u) & 0x0Fu; // W_AID_LOW
    if (multiplay_group && frame[9] == 0x00u && control_field == 0x0228u && self != 0u && frame.size() >= kIeeeHeaderBytes + 4u &&
        ((frame[kIeeeHeaderBytes + 2u] | (frame[kIeeeHeaderBytes + 3u] << 8u)) & (1u << self)) != 0u) {
        // GBATEK "Flowchart (at Slave side)": retire the old REPLY2, move REPLY1 in, and reply.
        if ((Reg(kReply2) & 0x8000u) != 0u) {
            const uint32_t old = (Reg(kReply2) & 0x0FFFu) * 2u;
            Ram(old) = static_cast<uint16_t>(0x0001u | ((Ram(old) & 0x00FFu) << 8u));
        }
        Reg(kReply2) = Reg(kReply1);
        Reg(kReply1) = 0u;
        if ((Reg(kReply2) & 0x8000u) != 0u) {
            const uint32_t next = (Reg(kReply2) & 0x0FFFu) * 2u;
            const uint32_t count = std::min<uint32_t>((Ram(next + 4u) & 0xFFu) + 1u, 0xFFu);
            Ram(next + 4u) = static_cast<uint16_t>(count); // TXHDR[4]++ (saturating), TXHDR[5] = 0
            Reg(kTxSeqNo) = static_cast<uint16_t>((Reg(kTxSeqNo) + 1u) & 0x0FFFu);
        }
        reply_due_ = true;
        StartNextTransmit();
    }
    const uint32_t total = kTxHeaderBytes + ((static_cast<uint32_t>(frame.size()) + 3u) & ~3u);
    if (total > RxSpace()) {
        uint16_t& full = Reg(0x1B4u); // RXBUF full error counter (low byte)
        full = static_cast<uint16_t>((full & 0xFF00u) | std::min<uint32_t>((full & 0xFFu) + 1u, 0xFFu));
        return false;
    }
    // RX header (GBATEK "DS Wifi Hardware Headers").
    const uint16_t control = static_cast<uint16_t>(frame[0] | (frame[1] << 8u));
    const uint32_t type = (control >> 2u) & 3u;
    const uint32_t subtype = (control >> 4u) & 15u;
    uint16_t kind = 0u;
    if (control == 0x0228u) {
        kind = 0x0Cu;
    } else if (control == 0x0218u) {
        kind = 0x0Du;
    } else if (control == 0x0118u) {
        kind = 0x0Eu;
    } else if (control == 0x0158u || frame.size() <= kIeeeHeaderBytes) {
        kind = 0x0Fu;
    } else if (type == 0u) {
        kind = subtype == 8u ? 0x01u : 0x00u;
    } else if (type == 1u) {
        kind = 0x05u;
    } else {
        kind = 0x08u;
    }
    const uint16_t header[6] = {
        static_cast<uint16_t>(kind | 0x10u | (same_bss ? 0x8000u : 0u)), 0x0040u, 0u, rate,
        static_cast<uint16_t>(frame.size()), 0x2041u};
    const uint32_t begin = Reg(kRxBegin) & 0x1FFEu;
    const uint32_t end = Reg(kRxEnd) & 0x1FFEu;
    uint32_t write = (Reg(kRxWrcsr) & 0x0FFFu) * 2u;
    const auto put = [&](uint16_t value, bool keep) {
        if (!keep) {
            Ram(write) = value;
        }
        write += 2u;
        if (write >= end) {
            write = begin;
        }
    };
    for (uint32_t i = 0u; i < 6u; ++i) {
        put(header[i], i == 2u); // header[04h] keeps the old RAM content
    }
    for (uint32_t i = 0u; i < total - kTxHeaderBytes; i += 2u) {
        const uint8_t low = i < frame.size() ? frame[i] : 0u;
        const uint8_t high = i + 1u < frame.size() ? frame[i + 1u] : 0u;
        put(static_cast<uint16_t>(low | (high << 8u)), false);
    }
    Reg(kRxWrcsr) = static_cast<uint16_t>((write / 2u) & 0x0FFFu);
    uint16_t& received = Reg(0x1B6u); // "Packet Received Okay" counter (high byte)
    received = static_cast<uint16_t>(std::min<uint32_t>(received + 0x0100u, 0xFF00u) | (received & 0xFFu));
    Ram(0x1F6Eu) = 0x0F01u; // the hardware's "received something" mark
    SetIrq(kIrqRxStart | kIrqRxDone);
    return true;
}


std::vector<std::vector<uint8_t>> Wifi::TakeTransmitted() {
    std::vector<std::vector<uint8_t>> frames(transmitted_.begin(), transmitted_.end());
    transmitted_.clear();
    return frames;
}


uint16_t Wifi::RxRead() {
    // W_RXBUF_RD_DATA: the halfword at W_RXBUF_RD_ADDR, which then advances with END/GAP wrapping.
    const uint32_t address = Reg(kRxRdAddr) & 0x1FFEu;
    const uint16_t value = Ram(address);
    uint32_t next = (address + 2u) & 0x1FFEu;
    const uint32_t begin = Reg(kRxBegin) & 0x1FFEu;
    const uint32_t end = Reg(kRxEnd) & 0x1FFEu;
    if (next == end) {
        next = begin;
    }
    const uint32_t gap = Reg(kRxGap) & 0x1FFEu;
    if (gap != 0u && next == gap) {
        next = (gap + (Reg(kRxGapDisp) & 0x0FFFu) * 2u) & 0x1FFEu;
        if (end > begin && (next >= end || next < begin)) {
            // Past the end: wrap into the ring however far the displacement went.
            next = begin + (next >= end ? (next - end) % (end - begin) : 0u);
        }
    }
    Reg(kRxRdAddr) = static_cast<uint16_t>(next);
    if (Reg(kRxCount) != 0u && --Reg(kRxCount) == 0u) {
        SetIrq(kIrqRxCount);
    }
    rx_read_latch_ = value;
    return value;
}


void Wifi::TxWrite(uint16_t value) {
    const uint32_t address = Reg(kTxWrAddr) & 0x1FFEu;
    Ram(address) = value;
    uint32_t next = (address + 2u) & 0x1FFEu;
    if (next == (Reg(kTxGap) & 0x1FFEu)) {
        next = (next + (Reg(kTxGapDisp) & 0x0FFFu) * 2u) & 0x1FFEu;
    }
    Reg(kTxWrAddr) = static_cast<uint16_t>(next);
    if (Reg(kTxCount) != 0u && --Reg(kTxCount) == 0u) {
        SetIrq(kIrqTxCount);
    }
}


uint16_t Wifi::Read16(uint32_t offset) {
    offset &= 0x7FFFu; // 4808000h mirrors 4800000h
    if (offset >= kRamFirst && offset < kRamEnd) {
        return ram_[(offset - kRamFirst) / 2u];
    }
    if (offset >= kRamFirst) {
        return 0u;
    }
    const uint32_t reg = offset & 0x0FFFu;
    if (reg == kRxRdData && offset != kRxRdData) {
        return rx_read_latch_; // passive mirrors: the last value, no read
    }
    switch (reg) {
    case kId: return kChipId;
    case kRandom: return NextRandom();
    case kRxRdData: return RxRead();
    case kBbBusy:
    case kRfBusy: return 0u; // serial transfers finish at once
    case kUsCount:
    case kUsCount + 2u:
    case kUsCount + 4u:
    case kUsCount + 6u:
        return static_cast<uint16_t>(us_count_ >> ((reg - kUsCount) * 8u));
    case 0x078u: return Reg(kTxWrAddr); // mirror of W_TXBUF_WR_ADDR
    default:
        break;
    }
    // Statistics counters reset when read.
    if ((reg >= kRxStatFirst && reg <= kRxStatLast) || reg == kTxErrCount || reg == kRxCountStat ||
        (reg >= kCmdStatFirst && reg <= kCmdStatLast)) {
        const uint16_t value = Reg(reg);
        Reg(reg) = 0u;
        return value;
    }
    return Reg(reg);
}


void Wifi::Write16(uint32_t offset, uint16_t value) {
    offset &= 0x7FFFu;
    if (offset >= kRamFirst && offset < kRamEnd) {
        ram_[(offset - kRamFirst) / 2u] = value;
        return;
    }
    if (offset >= kRamFirst) {
        return;
    }
    const uint32_t reg = offset & 0x0FFFu;
    switch (reg) {
    case kId:
    case kRandom:
    case kRxWrcsr:
    case kRxRdData:
    case kReply2:
    case kTxReqRead:
    case kTxBusy:
    case kTxStat:
    case kBbRead:
    case kBbBusy:
    case kRfBusy:
    case kRfPins:
    case kTxSeqNo:
    case kRfStatus:
    case kRxTxAddr:
        return; // read-only
    case kModeRst: {
        const uint16_t old = Reg(kModeRst);
        if ((value & 0x2000u) != 0u) {
            ResetPorts(13u);
        }
        if ((value & 0x4000u) != 0u) {
            ResetPorts(14u);
        }
        Reg(kModeRst) = static_cast<uint16_t>(value & 0x9FFFu);
        if ((old & 1u) == 0u && (value & 1u) != 0u) {
            Reg(0x034u) = 0x0002u;
            Reg(kRfPins) = 0x0046u;
            Reg(kRfStatus) = 0x0009u;
            Reg(0x27Cu) = 0x0005u;
        } else if ((old & 1u) != 0u && (value & 1u) == 0u) {
            Reg(0x27Cu) = 0x000Au;
        }
        StartNextTransmit();
        return;
    }
    case kModeWep: Reg(reg) = static_cast<uint16_t>(value & 0x7Fu); return;
    case kIf:
        Reg(kIf) = static_cast<uint16_t>(Reg(kIf) & ~value); // write 1 to clear
        UpdateIrqLine();
        return;
    case kIe:
        Reg(kIe) = value;
        UpdateIrqLine();
        return;
    case kIfSet: SetIrq(value); return;
    case kRxCnt:
        if ((value & 1u) != 0u) {
            Reg(kRxWrcsr) = static_cast<uint16_t>(Reg(kRxWrAddr) & 0x0FFFu); // empty the RX buffer
        }
        if ((value & 0x80u) != 0u) {
            Reg(kReply2) = Reg(kReply1);
            Reg(kReply1) = 0u;
        }
        Reg(kRxCnt) = static_cast<uint16_t>(value & 0xFF0Eu);
        return;
    case kPowerState:
        Reg(kPowerState) = static_cast<uint16_t>((Reg(kPowerState) & 0x0300u) | (value & 3u));
        if ((value & 2u) != 0u && (Reg(kPowerState) & 0x0200u) != 0u && power_wake_us_ == 0u) {
            power_wake_us_ = now_us_ + kWakeupUs; // power-up completes with IRQ11
        }
        return;
    case kPowerForce:
        Reg(kPowerForce) = static_cast<uint16_t>(value & 0x8001u);
        if ((value & 0x8000u) != 0u) {
            if ((value & 1u) != 0u) {
                Reg(kPowerState) = static_cast<uint16_t>(Reg(kPowerState) | 0x0200u); // power down at once
                Reg(kTxReqRead) = 0u;
                Reg(kRfPins) = 0x0046u;
                Reg(kRfStatus) = 0x0009u;
            } else {
                Reg(kPowerState) = static_cast<uint16_t>(Reg(kPowerState) & ~0x0200u);
                StartNextTransmit();
            }
        }
        return;
    case kRxWrAddr:
    case kRxReadcsr:
    case kRxCount:
    case kRxGapDisp:
    case kTxCount:
        Reg(reg) = static_cast<uint16_t>(value & 0x0FFFu);
        return;
    case kRxRdAddr:
    case kRxGap:
    case kTxWrAddr:
    case kTxGap:
        Reg(reg) = static_cast<uint16_t>(value & 0x1FFEu);
        return;
    case kTxGapDisp: Reg(reg) = static_cast<uint16_t>(value & 0x0FFFu); return;
    case kTxWrData: TxWrite(value); return;
    case kTxCmd:
        // A CMD can be requested only while W_CMD_COUNT runs.
        Reg(kTxCmd) = Reg(kCmdCount) == 0u ? static_cast<uint16_t>(value & 0x7FFFu) : value;
        StartNextTransmit();
        return;
    case kLoc1:
    case kLoc2:
    case kLoc3:
        Reg(reg) = value;
        StartNextTransmit();
        return;
    case kTxReqReset:
        Reg(kTxReqRead) = static_cast<uint16_t>(Reg(kTxReqRead) & ~(value & 0x0Fu));
        return;
    case kTxReqSet:
        Reg(kTxReqRead) = static_cast<uint16_t>(Reg(kTxReqRead) | (value & 0x0Fu));
        StartNextTransmit();
        return;
    case kTxBufReset: {
        static constexpr std::pair<uint32_t, uint32_t> kSlots[] = {
            {0u, kLoc1}, {1u, kTxCmd}, {2u, kLoc2}, {3u, kLoc3}, {6u, kReply2}, {7u, kReply1}};
        for (const auto& [bit, port] : kSlots) {
            if ((value & (1u << bit)) != 0u) {
                Reg(port) = static_cast<uint16_t>(Reg(port) & 0x7FFFu);
            }
        }
        return;
    }
    case kUsCompareCnt:
        Reg(kUsCompareCnt) = static_cast<uint16_t>(value & 1u);
        if ((value & 2u) != 0u) {
            BeaconInterrupt(true); // forced IRQ14
        }
        return;
    case kUsCompare: Reg(reg) = static_cast<uint16_t>(value & 0xFC00u); return;
    case kUsCount:
    case kUsCount + 2u:
    case kUsCount + 4u:
    case kUsCount + 6u: {
        const uint32_t shift = (reg - kUsCount) * 8u;
        us_count_ = (us_count_ & ~(uint64_t{0xFFFFu} << shift)) | (static_cast<uint64_t>(value) << shift);
        return;
    }
    case kBbCnt: {
        Reg(kBbCnt) = value;
        const uint32_t index = value & 0xFFu;
        const uint32_t direction = value >> 12u;
        if (direction == 5u && index != 0x00u && index != 0x5Du) {
            baseband_[index] = static_cast<uint8_t>(Reg(kBbWrite));
        } else if (direction == 6u) {
            Reg(kBbRead) = baseband_[index];
        }
        return;
    }
    case kRfData2: {
        Reg(kRfData2) = value;
        if ((Reg(kRfCnt) & 0x0100u) != 0u) { // Type3 RF chip: 8-bit registers, command in bits 0-3
            const uint32_t index = (Reg(kRfData1) >> 8u) & 0x3Fu;
            if ((value & 0x0Fu) == 5u) {
                rf_[index] = Reg(kRfData1) & 0xFFu;
            } else if ((value & 0x0Fu) == 6u) {
                Reg(kRfData1) = static_cast<uint16_t>((Reg(kRfData1) & 0xFF00u) | (rf_[index] & 0xFFu));
            }
            return;
        }
        const uint32_t index = (value >> 2u) & 0x1Fu; // Type2: 18-bit registers
        if ((value & 0x80u) != 0u) {
            Reg(kRfData1) = static_cast<uint16_t>(rf_[index]);
            Reg(kRfData2) = static_cast<uint16_t>((value & ~3u) | ((rf_[index] >> 16u) & 3u));
        } else {
            rf_[index] = (static_cast<uint32_t>(value & 3u) << 16u) | Reg(kRfData1);
        }
        return;
    }
    default:
        Reg(reg) = value;
        return;
    }
}


uint32_t Wifi::ReadWord(uint32_t address) {
    Sync();
    const uint16_t low = Read16(address);
    return low | (static_cast<uint32_t>(Read16(address + 2u)) << 16u);
}


void Wifi::WriteWord(uint32_t address, uint32_t value, uint32_t mask) {
    Sync();
    // Only 16/32-bit writes reach the wifi bus; STRB is ignored.
    if ((mask & 0xFFFFu) == 0xFFFFu) {
        Write16(address, static_cast<uint16_t>(value));
    }
    if ((mask & 0xFFFF0000u) == 0xFFFF0000u) {
        Write16(address + 2u, static_cast<uint16_t>(value >> 16u));
    }
}


void Wifi::SyncState(core::StateStream& s) {
    s.Tag("WIFI");
    s.Value(regs_);
    s.Value(ram_);
    s.Value(baseband_);
    s.Value(rf_);
    s.Value(us_count_);
    s.Value(now_us_);
    s.Value(cycle_remainder_);
    s.Value(pending_cycles_);
    s.Value(cmd_us_);
    s.Value(random_);
    s.Value(random_latch_);
    s.Value(random_cycles_);
    s.Value(power_wake_us_);
    s.Value(rx_read_latch_);
    s.Value(tx_);
    tx_.padding = {}; // before version 10 it held whatever was there
    tx_.padding_end = {};
    s.Value(tx_last_slot_);
    s.Value(cmd_wait_);
    cmd_wait_.padding = 0u;
    cmd_wait_.padding_middle = 0u;
    s.Value(cmd_ack_due_);
    s.Value(reply_due_);
    s.Value(tx_retries_left_);
    s.Value(irq_line_);
    s.Value(irq_raised_);
    s.Require(tx_.slot <= TxSlot::None && tx_last_slot_ <= TxSlot::None && cycle_remainder_ < kCyclesPerSecond);
    s.Require(pending_cycles_ < kBatchCycles && now_us_ < uint64_t{1} << 62);
    if (s.loading()) {
        if (link_ != nullptr) link_->Leave(); // host sessions cannot be rewound with guest sequence numbers
        transmitted_.clear();
        sent_.clear();
        next_exchange_us_ = now_us_ + kQuantumUs; // now_us_ jumped, and the other consoles did not
    }
}

} // namespace emugbds::inds
