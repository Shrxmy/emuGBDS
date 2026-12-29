#pragma once

// ARM7 wireless hardware (4800000h-480FFFFh, GBATEK "DS Wifi"): the MAC registers, the 8 KiB
// Wifi RAM, interrupts, the microsecond/beacon/multiplay timers, the RX circular buffer with its
// read port, the TX write port, transmits from LOC1-3/CMD/BEACON with their air time, sequence
// numbers, status words, ACKs and retries, power states, the random generator, and the baseband
// and RF chips' serial registers.
// With a WifiLink, frames go to and come from the other consoles on it, and a frame to one
// console is ACKed when a console with that address is on the link. Without one, transmitted
// frames leave through TakeTransmitted() and received ones enter through Receive(); a frame to
// one console then gets no ACK (it fails after its retries), as for a lone DS.
// Multiplay (GBATEK "DS Wifi Multiplay Master/Slave"): a CMD waits for the slaves named in its
// body to reply (or for W_CMD_COUNT to run out), then the hardware sends the CMD ACK and raises
// IRQ12; a slave with W_AID_LOW set answers each CMD naming it from W_TXBUF_REPLY2 (or with an
// empty reply), after moving REPLY1 there.
// shortcut: timing is kept in batches of a few microseconds; replies go out at once rather than
// in their slot; no RX gap for writes, no WEP.

#include "emugbds/inds/WifiLink.h"

#include <array>
#include <cstdint>
#include <deque>
#include <vector>

namespace emugbds::core {
class StateStream;
}

namespace emugbds::inds {

class Wifi {
public:
    static constexpr uint32_t kIrq = 1u << 24; // ARM7 IF bit 24
    static constexpr uint64_t kQuantumUs = 256u; // link exchanges, in microseconds of this console's time

    // The air shared with other consoles (nullptr: alone). The link must outlive this object.
    void set_link(WifiLink* link) noexcept { link_ = link; }
    // The firmware's per-channel RF chip settings (GBATEK "DS Firmware Wifi Calibration Data").
    // With them the tuned channel is read back from the RF registers, and frames only reach
    // consoles on the same channel; without them every console hears every channel.
    void LoadChannelTable(const std::vector<uint8_t>& firmware);
    uint8_t Channel() const noexcept; // 1..14, 0 = unknown

    void Reset() noexcept;
    // address within 4800000h-480FFFFh, word aligned; mask selects byte lanes.
    uint32_t ReadWord(uint32_t address);
    void WriteWord(uint32_t address, uint32_t value, uint32_t mask);
    // ARM7 cycles of emulated time.
    void Advance(uint32_t cycles) {
        pending_cycles_ += cycles;
        if (pending_cycles_ >= kBatchCycles) {
            Sync();
        }
    }
    uint32_t CyclesUntilSync() const noexcept { return kBatchCycles - pending_cycles_; }
    // True once each time (W_IF AND W_IE) turns non-zero (GBATEK: IF.Bit24 is edge-triggered).
    bool ConsumeIrq() noexcept {
        const bool raised = irq_raised_;
        irq_raised_ = false;
        return raised;
    }
    // A frame from the air: IEEE header + body (without FCS) at `rate` (10 = 1 Mbit/s, 20 = 2 Mbit/s).
    // Returns true when it was accepted into the RX buffer.
    bool Receive(const std::vector<uint8_t>& frame, uint16_t rate);
    // Frames sent since the last call (IEEE header + body, without FCS).
    std::vector<std::vector<uint8_t>> TakeTransmitted();
    void SyncState(core::StateStream& s);

private:
    static constexpr uint32_t kBatchCycles = 256u; // ~7.6 us
    enum class TxSlot : uint8_t { Loc1, Cmd, Loc2, Loc3, Beacon, Reply, CmdAck, None };
    struct CmdWait { // a multiplay CMD sent, waiting for its replies
        bool active = false;
        uint8_t padding = 0; // no gap whose leftovers would get into save states
        uint16_t expected = 0; // slave bits from the CMD body
        uint16_t replied = 0;
        uint16_t padding_middle = 0;
        uint32_t header = 0;   // byte address of the CMD's TX header
    };
    struct Transmit { // the frame on the air
        TxSlot slot = TxSlot::None;
        std::array<uint8_t, 3> padding{}; // no gap whose leftovers would get into save states
        uint32_t address = 0;     // halfword address of its TX header
        uint64_t start_us = 0;    // data phase start (IRQ07)
        uint64_t end_us = 0;      // transmit end (IRQ01)
        bool started = false;     // IRQ07 happened
        std::array<uint8_t, 7> padding_end{};
    };

    uint16_t Read16(uint32_t offset);
    void Write16(uint32_t offset, uint16_t value);
    uint16_t& Reg(uint32_t offset) noexcept { return regs_[(offset & 0xFFFu) / 2u]; }
    uint16_t Reg(uint32_t offset) const noexcept { return regs_[(offset & 0xFFFu) / 2u]; }
    uint16_t& Ram(uint32_t byte_address) noexcept { return ram_[(byte_address & 0x1FFEu) / 2u]; }
    void SetIrq(uint32_t bits) noexcept;
    void UpdateIrqLine() noexcept;
    void ResetPorts(uint32_t group) noexcept;
    void Sync();
    void AdvanceMicroseconds(uint64_t count);
    void AdvanceClock(uint64_t count); // the timers, without events
    void BeaconInterrupt(bool forced);
    void StartNextTransmit();
    void StartTransmit(TxSlot slot, uint32_t location);
    void TransmitStarted();
    void TransmitEnded();
    uint32_t RxSpace() const noexcept;
    uint16_t RxRead();
    void TxWrite(uint16_t value);
    uint16_t NextRandom() noexcept;
    bool Active() const noexcept; // powered and enabled: taking part in a link
    bool Accept(const std::vector<uint8_t>& frame, uint16_t rate, uint8_t aid, uint8_t channel);
    std::vector<uint8_t> GeneratedFrame(TxSlot slot);
    void FinishCmd(); // the CMD ACK went out: report the outcome
    void ExchangeWithLink();
    MacAddress Mac() const noexcept;

    std::array<uint16_t, 0x800> regs_{};   // 4808000h-4808FFFh
    std::array<uint16_t, 0x1000> ram_{};   // 4804000h-4805FFFh
    std::array<uint8_t, 0x100> baseband_{};
    std::array<uint32_t, 0x40> rf_{};      // RF chip registers (18-bit)
    struct ChannelTable {                  // host setting from the firmware, kept over Reset
        uint32_t count = 0;                // RF registers that select the channel (0 = no table)
        std::array<uint8_t, 2> index{};
        std::array<std::array<uint32_t, 2>, 14> values{}; // per channel 1..14
    } channels_{};
    uint64_t us_count_ = 0;                // W_US_COUNT
    uint64_t now_us_ = 0;                  // always-running microsecond clock for transmit/power events
    uint64_t cycle_remainder_ = 0;         // ARM7 cycles x 1000000 not yet a whole microsecond
    uint32_t pending_cycles_ = 0;
    uint32_t cmd_us_ = 0;                  // microseconds towards the next W_CMD_COUNT decrement
    uint16_t random_ = 0x7FFu;
    uint16_t random_latch_ = 0;
    uint64_t random_cycles_ = 0;           // ARM7 cycles since the generator last stepped
    uint64_t power_wake_us_ = 0;           // when a queued power enable completes (0 = none)
    uint16_t rx_read_latch_ = 0;
    Transmit tx_{};
    TxSlot tx_last_slot_ = TxSlot::None;   // the slot whose retries tx_retries_left_ counts
    CmdWait cmd_wait_{};
    bool cmd_ack_due_ = false;             // the CMD's replies are in (or its time is up)
    bool reply_due_ = false;               // a CMD named this slave
    uint32_t tx_retries_left_ = 0;
    bool irq_line_ = false;
    bool irq_raised_ = false;
    std::deque<std::vector<uint8_t>> transmitted_;
    // The link (none of this is saved: a loaded state joins the air again)
    WifiLink* link_ = nullptr;
    bool linked_ = false;
    uint64_t next_exchange_us_ = 0;
    std::vector<WifiPacket> sent_;
    std::vector<MacAddress> peers_;
};

} // namespace emugbds::inds
