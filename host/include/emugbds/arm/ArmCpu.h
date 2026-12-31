#pragma once

// ARM interpreter shared by the in-house GBA core and the DS CPUs: ARMv4T for the
// ARM7TDMI (GBA, DS ARM7) and ARMv5TE for the ARM946E-S (DS ARM9).
// Memory goes through IBus; system-specific behavior goes through ICpuHost.

#include "emugbds/arm/Bus.h"
#include "emugbds/arm/CpuConstants.h"
#include "emugbds/arm/CpuState.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace emugbds::core {
class StateStream;
}

namespace emugbds::arm {

namespace detail {

enum class ArmOp : uint8_t {
    Unsupported,
    Branch,
    BranchLink,
    BranchExchange,
    SoftwareInterrupt,
    Swap,
    PsrTransfer,
    HalfwordTransfer,
    Multiply,
    MultiplyLong,
    BlockDataTransfer,
    SingleDataTransferImm,
    SingleDataTransferReg,
    DpImmNoFlags,
    DpImmFlags,
    DpRegShiftImmNoFlags,
    DpRegShiftImmFlags,
    DpRegShiftReg,
    V5Misc,
    V5Coprocessor,
};

template <bool V5>
constexpr std::array<ArmOp, 4096u> BuildArmDecodeTable() noexcept {
    std::array<ArmOp, 4096u> table{};
    for (uint32_t key = 0u; key < 4096u; ++key) {
        const uint32_t hi = (key >> 4u) & 0xFFu; // bits 27-20
        const uint32_t lo = key & 0xFu;          // bits 7-4
        if constexpr (V5) {
            if ((hi & 0xF9u) == 0x10u &&
                ((hi == 0x12u && lo == 0x3u) ||
                 (hi == 0x16u && lo == 0x1u) ||
                 lo == 0x5u ||
                 (lo & 0x9u) == 0x8u)) {
                table[key] = ArmOp::V5Misc;
                continue;
            }
            if ((hi & 0xF0u) == 0xE0u && (lo & 0x1u) == 0x1u) {
                table[key] = ArmOp::V5Coprocessor;
                continue;
            }
        }
        if (hi == 0x12u && lo == 0x1u) {
            table[key] = ArmOp::BranchExchange;
            continue;
        }
        if ((hi & 0xF0u) == 0xA0u) {
            table[key] = ArmOp::Branch;
            continue;
        }
        if ((hi & 0xF0u) == 0xB0u) {
            table[key] = ArmOp::BranchLink;
            continue;
        }
        if ((hi & 0xF0u) == 0xF0u) {
            table[key] = ArmOp::SoftwareInterrupt;
            continue;
        }
        const uint32_t top2 = hi >> 6u;
        if (top2 == 0x0u) {
            if ((hi & 0xFBu) == 0x10u && lo == 0x9u) {
                table[key] = ArmOp::Swap;
            } else if (((hi & 0xFBu) == 0x10u && lo == 0x0u) ||
                       ((hi & 0xFBu) == 0x12u && lo == 0x0u) ||
                       (hi & 0xFBu) == 0x32u) {
                table[key] = ArmOp::PsrTransfer;
            } else if ((hi & 0xE0u) == 0x00u && (lo & 0x9u) == 0x9u && (lo & 0x6u) != 0u) {
                table[key] = ArmOp::HalfwordTransfer;
            } else if ((hi & 0xF8u) == 0x08u && lo == 0x9u) {
                table[key] = ArmOp::MultiplyLong;
            } else if ((hi & 0xFCu) == 0x00u && lo == 0x9u) {
                table[key] = ArmOp::Multiply;
            } else if ((hi & 0x20u) != 0u) {
                table[key] = (hi & 0x01u) != 0u ? ArmOp::DpImmFlags : ArmOp::DpImmNoFlags;
            } else if ((lo & 0x1u) != 0u) {
                table[key] = ArmOp::DpRegShiftReg;
            } else {
                table[key] = (hi & 0x01u) != 0u ? ArmOp::DpRegShiftImmFlags : ArmOp::DpRegShiftImmNoFlags;
            }
        } else if (top2 == 0x1u) {
            table[key] = (hi & 0x20u) == 0u ? ArmOp::SingleDataTransferImm : ArmOp::SingleDataTransferReg;
        } else if ((hi & 0xE0u) == 0x80u) {
            table[key] = ArmOp::BlockDataTransfer;
        } else {
            table[key] = ArmOp::Unsupported;
        }
    }
    return table;
}

inline constexpr std::array<ArmOp, 4096u> kArmTableV4 = BuildArmDecodeTable<false>();
inline constexpr std::array<ArmOp, 4096u> kArmTableV5 = BuildArmDecodeTable<true>();

} // namespace detail

enum class ArmArchitecture {
    V4T,  // ARM7TDMI
    V5TE, // ARM946E-S
};

class ICpuHost {
public:
    virtual ~ICpuHost() = default;
    // Called for every SWI: the host enters its BIOS vector or emulates the call.
    // Returns false when the call is unsupported.
    virtual bool OnSoftwareInterrupt(uint8_t swi_imm, uint32_t next_pc, bool from_thumb, std::string& error) = 0;
    // MRC/MCR (ARMv5TE only). Return false when the coprocessor or register does not exist.
    virtual bool OnCoprocessorRead(uint32_t /*coprocessor*/, uint32_t /*opcode1*/, uint32_t /*crn*/,
                                   uint32_t /*crm*/, uint32_t /*opcode2*/, uint32_t& /*value*/) {
        return false;
    }
    virtual bool OnCoprocessorWrite(uint32_t /*coprocessor*/, uint32_t /*opcode1*/, uint32_t /*crn*/,
                                    uint32_t /*crm*/, uint32_t /*opcode2*/, uint32_t /*value*/) {
        return false;
    }
};

class ArmCpu {
public:
    // Saves or loads this part of a save state (see core/StateStream.h).
    void SyncState(core::StateStream& s);
    struct UnsupportedArmStats {
        uint64_t generic = 0;
        uint64_t thumb = 0;
        uint64_t multiply = 0;
        uint64_t block_transfer = 0;
        uint64_t software_interrupt = 0;
    };

    ArmCpu(IBus& bus, ICpuHost& host, ArmArchitecture architecture, bool prefetch_pipeline = false) noexcept
        : bus_(bus, prefetch_pipeline), host_(host), v5_(architecture == ArmArchitecture::V5TE), prefetch_pipeline_(prefetch_pipeline) {}
    // Cycles the instructions since the last call took (at least 1 per instruction), and resets the count.
    uint32_t TakeCycles(uint32_t least = 1u) noexcept { return bus_.TakeCycles(least); }
    // While an instruction accesses memory: its cycles before the last one of that access, which are then taken.
    uint32_t TakeCyclesBeforeAccess() noexcept { return bus_.TakeCyclesBeforeAccess(); }
    // The access being made takes longer.
    void Stall(uint32_t cycles) noexcept { bus_.AddInternal(cycles); }
    // GBA: DMA had the bus. `cartridge`: also the cartridge's, which loses what was prefetched from it.
    // Only the fetch that begins the next instruction: what else it does comes after a DMA that is due by then.
    void FetchAhead();
    // DMA had the bus. It takes the cartridge from the prefetcher, `elapsed` cycles after it began: returns what that costs.
    void OnDma(uint32_t cycles) noexcept { bus_.OnDma(cycles); }
    uint32_t OnCartridgeDma(uint32_t elapsed) noexcept { return bus_.OnCartridgeDma(elapsed); }
    ArmCpu(const ArmCpu&) = delete;
    ArmCpu& operator=(const ArmCpu&) = delete;

    // Clears registers and diagnostics counters; the caller sets the reset CPSR/PC.
    void Reset() noexcept;
    // Executes one instruction. Interrupts are the caller's job (see EnterException).
    bool Step(std::string& error);
    // Same as Step without error-string plumbing on the hot path; inspect last_error() on false.
    bool StepFast();
    // Specialized step for ARMv4T with prefetch pipeline (GBA).
    bool StepPrefetchFast();
    // Runs a non-prefetch CPU slice (DS ARM9/ARM7) keeping fetch page and costs in locals.
    template <bool V5, typename CheckIrq, typename CheckStop>
    bool RunNoPrefetch(int64_t& balance, CheckIrq&& check_irq, CheckStop&& check_stop);
    const std::string& last_error() const noexcept { return last_error_; }

    // What an undriven bus returns while the current instruction runs: the prefetched opcode
    // (GBATEK "GBA Unpredictable Things"). GBA pipeline only.
    uint32_t PrefetchedOpcode() const;

    CpuState& state() noexcept { return cpu_; }
    const CpuState& state() const noexcept { return cpu_; }
    uint64_t unknown_arm_instruction_count() const noexcept { return unknown_arm_instruction_count_; }
    const UnsupportedArmStats& unsupported_arm_stats() const noexcept { return unsupported_arm_stats_; }
    // Frame number stamped on debug trace events.
    void set_trace_frame(uint64_t frame) noexcept { trace_frame_ = frame; }
    // ARMv5 only: false restores ARMv4 loads into PC (the ARM946 CP15 control bit 15).
    void set_load_interworking(bool enabled) noexcept { load_interworking_ = enabled; }

    void SetThumbState(bool enabled) noexcept;
    void WriteCpsr(uint32_t value) noexcept;
    void WriteSpsrForMode(uint32_t mode, uint32_t value) noexcept;
    void EnterException(
        uint32_t target_mode,
        uint32_t handler_address,
        bool handler_thumb,
        uint32_t return_address,
        bool mask_irq) noexcept;
    // GBA: EnterException between two instructions, with the time it takes.
    void TakeInterrupt(uint32_t handler_address, uint32_t return_address) noexcept;

    // What an ARM7 multiplication takes beyond the fetch: it goes over the multiplier a byte at a time and stops early.
    static uint32_t MultiplyCycles(uint32_t multiplier, bool is_signed = true) noexcept {
        const uint32_t top = is_signed ? multiplier ^ static_cast<uint32_t>(static_cast<int32_t>(multiplier) >> 31) : multiplier;
        return top < 0x100u ? 1u : top < 0x10000u ? 2u : top < 0x1000000u ? 3u : 4u;
    }

private:
    enum class UnsupportedArmClass {
        Generic,
        Thumb,
        Multiply,
        BlockTransfer,
        SoftwareInterrupt,
    };

    struct AddResult {
        uint32_t value = 0;
        bool carry = false;
        bool overflow = false;
    };

    // Multiplier timing: m = 1-4 by how many top bytes of the multiplier are all 0s or, unless it is an unsigned long multiply,
    // all 1s (GBATEK).
    // The carry flag a multiplication leaves behind on an ARM7. ARM calls it meaningless; it is a leftover of the adder.
    EMUGBDS_NEVER_INLINE static bool MultiplyCarry(uint32_t multiplicand, uint32_t multiplier, uint64_t accumulate, bool is_signed, bool is_long) noexcept;
    bool ExecuteThumbInstruction(uint16_t instruction, uint32_t pc, uint32_t fetch_pc);
    bool ExecuteArmPsrTransfer(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc);
    bool ExecuteArmDataProcessing(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc);
    bool ExecuteArmDpImmNoFlags(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc);
    bool ExecuteArmDpImmFlags(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc);
    bool ExecuteArmDpRegShiftImmNoFlags(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc);
    // Keep the common scalar register operations in the dispatch loop. Shifted
    // operands and writes to PC use the full handler, including pipeline behavior.
    EMUGBDS_ALWAYS_INLINE bool ExecuteSimpleArmRegister(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc) {
        const uint32_t rd = (instruction >> 12u) & 15u;
        if ((instruction & 0xFF0u) != 0u || rd == 15u) return false;
        const uint32_t a = ReadArmRegister((instruction >> 16u) & 15u, fetch_pc);
        const uint32_t b = ReadArmRegister(instruction & 15u, fetch_pc);
        uint32_t result;
        switch ((instruction >> 21u) & 15u) {
        case 0: result = a & b; break;
        case 1: result = a ^ b; break;
        case 2: result = a - b; break;
        case 3: result = b - a; break;
        case 4: result = a + b; break;
        case 5: result = a + b + ((cpu_.cpsr >> 29u) & 1u); break;
        case 6: result = a + ~b + ((cpu_.cpsr >> 29u) & 1u); break;
        case 7: result = b + ~a + ((cpu_.cpsr >> 29u) & 1u); break;
        case 12: result = a | b; break;
        case 13: result = b; break;
        case 14: result = a & ~b; break;
        case 15: result = ~b; break;
        default: return false;
        }
        cpu_.r[rd] = result;
        cpu_.r[15] = next_pc;
        return true;
    }
    bool ExecuteArmDpRegShiftImmFlags(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc);
    bool ExecuteArmSingleDataTransfer(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc);
    bool ExecuteArmSingleDataTransferImm(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc);
    EMUGBDS_ALWAYS_INLINE bool ExecuteSimpleArmLoad(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc) {
        const uint32_t rd = (instruction >> 12u) & 15u;
        // Pre-indexed word LDR, without writeback, to an ordinary register.
        if ((instruction & 0x01700000u) != 0x01100000u || rd == 15u) return false;
        const uint32_t base = ReadArmRegister((instruction >> 16u) & 15u, fetch_pc);
        const uint32_t offset = instruction & 0xFFFu;
        const uint32_t address = (instruction & (1u << 23u)) ? base + offset : base - offset;
        if (address & 3u) return false;
        cpu_.r[rd] = bus_.Read32(address);
        cpu_.r[15] = next_pc;
        return true;
    }
    bool ExecuteArmHalfwordTransfer(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc);
    bool ExecuteArmMultiply(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc);
    bool ExecuteArmMultiplyLong(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc);
    bool ExecuteArmBlockDataTransfer(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc);
    bool ExecuteArmSoftwareInterrupt(uint32_t instruction, uint32_t next_pc);
    bool ExecuteArmSwap(uint32_t instruction, uint32_t next_pc);
    // ARMv5TE: cond=1111 space (BLX immediate, PLD).
    bool ExecuteArmUnconditional(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc);
    // ARMv5TE: BLX reg, CLZ, QADD family, halfword multiplies, MRC/MCR. Sets handled when it decoded one.
    bool ExecuteArmV5Instruction(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc, bool& handled);
    // Writes a loaded value to PC; ARMv5 switches to Thumb when bit 0 is set, ARMv4 keeps the state.
    // Every write to the PC refills the pipeline, also when it goes to the next instruction.
    void JumpTo(uint32_t target) noexcept {
        cpu_.r[15] = target;
        pipeline_valid_ = false;
    }
    void LoadPcInterworking(uint32_t value) noexcept;
    bool ExecuteSoftwareInterrupt(uint8_t swi_imm, uint32_t next_pc, bool from_thumb) {
        return host_.OnSoftwareInterrupt(swi_imm, next_pc, from_thumb, last_error_);
    }
    bool HandleUnsupportedArm(UnsupportedArmClass unsupported_class, uint32_t next_pc);
    void RecordUnsupportedArm(UnsupportedArmClass unsupported_class) noexcept;
    const char* DominantUnsupportedClassName() const noexcept;
    bool DecodeArmOperand2(uint32_t instruction, uint32_t fetch_pc, uint32_t& operand2, bool& shifter_carry) const noexcept;
    uint32_t DecodeShiftedRegister(uint32_t instruction, uint32_t fetch_pc, bool& shifter_carry) const noexcept;
    uint32_t ReadArmRegister(uint32_t reg_index, uint32_t fetch_pc) const noexcept {
        return reg_index == 15u ? fetch_pc : cpu_.r[reg_index & 0xFu];
    }
    void WriteArmRegister(uint32_t reg_index, uint32_t value) noexcept {
        if (reg_index == 15u) {
            JumpTo(cpu_.thumb ? (value & ~1u) : (value & ~3u));
            return;
        }
        cpu_.r[reg_index & 0xFu] = value;
    }
    uint32_t ReadArmUserRegister(uint32_t reg_index, uint32_t fetch_pc) const noexcept;
    void WriteArmUserRegister(uint32_t reg_index, uint32_t value) noexcept;
    uint32_t ReadThumbRegister(uint32_t reg_index, uint32_t fetch_pc) const noexcept {
        return reg_index == 15u ? fetch_pc : cpu_.r[reg_index & 0xFu];
    }
    void WriteThumbRegister(uint32_t reg_index, uint32_t value) noexcept {
        if (reg_index == 15u) {
            cpu_.r[15] = value & ~1u;
            return;
        }
        cpu_.r[reg_index & 0xFu] = value;
    }
    void SetNFlag(bool value) noexcept {
        cpu_.cpsr = (cpu_.cpsr & ~(1u << 31)) | (value ? (1u << 31) : 0u);
    }
    void SetZFlag(bool value) noexcept {
        cpu_.cpsr = (cpu_.cpsr & ~(1u << 30)) | (value ? (1u << 30) : 0u);
    }
    void SetCFlag(bool value) noexcept {
        cpu_.cpsr = (cpu_.cpsr & ~(1u << 29)) | (value ? (1u << 29) : 0u);
    }
    void SetVFlag(bool value) noexcept {
        cpu_.cpsr = (cpu_.cpsr & ~(1u << 28)) | (value ? (1u << 28) : 0u);
    }
    void SetNZFlags(uint32_t value) noexcept {
        cpu_.cpsr = (cpu_.cpsr & 0x3FFFFFFFu) | (value & 0x80000000u) | (value == 0u ? (1u << 30) : 0u);
    }
    void SetNZCFlags(uint32_t value, bool carry) noexcept {
        cpu_.cpsr = (cpu_.cpsr & 0x1FFFFFFFu) | (value & 0x80000000u) | (value == 0u ? (1u << 30) : 0u) |
            (carry ? (1u << 29) : 0u);
    }
    void SetNZCVFlags(uint32_t value, bool carry, bool overflow) noexcept {
        cpu_.cpsr = (cpu_.cpsr & 0x0FFFFFFFu) | (value & 0x80000000u) | (value == 0u ? (1u << 30) : 0u) |
            (carry ? (1u << 29) : 0u) | (overflow ? (1u << 28) : 0u);
    }
    bool ConditionPassedCond(uint32_t cond) const noexcept {
        static constexpr std::array<uint16_t, 16> kCondTable = {
            0xF0F0u, 0x0F0Fu, 0xCCCCu, 0x3333u, 0xFF00u, 0x00FFu, 0xAAAAu, 0x5555u,
            0x0C0Cu, 0xF3F3u, 0xAA55u, 0x55AAu, 0x0A05u, 0xF5FAu, 0xFFFFu, 0x0000u,
        };
        return ((kCondTable[cond & 0xFu] >> (cpu_.cpsr >> 28u)) & 1u) != 0u;
    }
    bool ConditionPassed(uint32_t instruction) const noexcept {
        return ConditionPassedCond(instruction >> 28u);
    }
    static uint32_t Ror(uint32_t value, uint32_t amount) noexcept {
#ifdef _MSC_VER
        return _rotr(value, static_cast<int>(amount));
#else
        const uint32_t rotated = amount & 31u;
        return rotated == 0u ? value : ((value >> rotated) | (value << (32u - rotated)));
#endif
    }
    static uint32_t Ctz32(uint32_t mask) noexcept {
#ifdef _MSC_VER
        unsigned long idx = 0;
        _BitScanForward(&idx, mask);
        return static_cast<uint32_t>(idx);
#else
        return static_cast<uint32_t>(__builtin_ctz(mask));
#endif
    }
    static uint32_t PopCount16(uint32_t mask) noexcept {
        mask = mask - ((mask >> 1u) & 0x5555u);
        mask = (mask & 0x3333u) + ((mask >> 2u) & 0x3333u);
        mask = (mask + (mask >> 4u)) & 0x0F0Fu;
        return (mask + (mask >> 8u)) & 0x1Fu;
    }
    static AddResult AddWithCarry(uint32_t lhs, uint32_t rhs, bool carry_in) noexcept {
        const uint64_t wide = static_cast<uint64_t>(lhs) + static_cast<uint64_t>(rhs) + (carry_in ? 1ull : 0ull);
        AddResult out;
        out.value = static_cast<uint32_t>(wide);
        out.carry = (wide >> 32u) != 0u;
        out.overflow = (((lhs ^ out.value) & (rhs ^ out.value)) & 0x80000000u) != 0u;
        return out;
    }
    static uint32_t SignExtend24(uint32_t value) noexcept {
        return static_cast<uint32_t>(static_cast<int32_t>(value << 8u) >> 8u);
    }
    static int32_t SignExtend(uint32_t value, uint32_t bits) noexcept {
        const uint32_t shift = 32u - bits;
        return static_cast<int32_t>(value << shift) >> shift;
    }
    static bool IsValidCpuMode(uint32_t mode) noexcept;
    static bool ModeHasSpsr(uint32_t mode) noexcept;
    uint32_t CurrentMode() const noexcept { return cpu_.cpsr & kCpuModeMask; }
    bool CurrentModeIsPrivileged() const noexcept { return CurrentMode() != kCpuModeUser; }
    void SaveBankedRegistersForMode(uint32_t mode) noexcept;
    void RestoreBankedRegistersForMode(uint32_t mode) noexcept;
    void SwitchCpuMode(uint32_t new_mode) noexcept;
    uint32_t ReadSpsrForMode(uint32_t mode) const noexcept;
    uint32_t ReadCurrentSpsr() const noexcept;
    bool WriteCurrentSpsr(uint32_t value) noexcept;

    // The system bus seen through the CPU's cycle counter: every access is charged the bus's
    // AccessCycles, sequential when it continues the previous access. One load instruction (LDR,
    // LDM, SWP, POP...) also costs one internal cycle, charged on its first data read.
    class TimedBus {
    public:
        TimedBus(IBus& bus, bool counts_accesses) noexcept : bus_(bus), early_internal_(counts_accesses ? 0u : 1u) {
            times_ = bus_.access_times();
            fast_ = bus_.fast_memory();
            if (fast_ != nullptr) {
                read_pages_ = fast_->read_pages;
                write_pages_ = fast_->write_pages;
            }
        }
        uint8_t Read8(uint32_t address) const {
            ChargeRead<1u>(address);
            return FastRead<uint8_t>(address);
        }
        uint16_t Read16(uint32_t address) const {
            ChargeRead<2u>(address);
            return FastRead<uint16_t>(address);
        }
        uint32_t Read32(uint32_t address) const {
            ChargeRead<4u>(address);
            return FastRead<uint32_t>(address);
        }
        uint16_t Read16Unaligned(uint32_t address) const {
            ChargeRead<2u>(address & ~1u);
            if ((address & 1u) == 0u) {
                return FastRead<uint16_t>(address);
            }
            return bus_.Read16Unaligned(address);
        }
        uint32_t Read32Unaligned(uint32_t address) const {
            ChargeRead<4u>(address & ~3u);
            if ((address & 3u) == 0u) {
                return FastRead<uint32_t>(address);
            }
            return bus_.Read32Unaligned(address);
        }
        void Write8(uint32_t address, uint8_t value) {
            Charge<1u, false, true>(address);
            FastWrite<uint8_t>(address, value);
        }
        void Write16(uint32_t address, uint16_t value) {
            Charge<2u, false, true>(address);
            FastWrite<uint16_t>(address, value);
        }
        void Write32(uint32_t address, uint32_t value) {
            Charge<4u, false, true>(address);
            FastWrite<uint32_t>(address, value);
        }
        void Write16Unaligned(uint32_t address, uint16_t value) {
            Charge<2u, false, true>(address & ~1u);
            if ((address & 1u) == 0u) {
                FastWrite<uint16_t>(address, value);
            } else {
                bus_.Write16Unaligned(address, value);
            }
        }
        void Write32Unaligned(uint32_t address, uint32_t value) {
            Charge<4u, false, true>(address & ~3u);
            if ((address & 3u) == 0u) {
                FastWrite<uint32_t>(address, value);
            } else {
                bus_.Write32Unaligned(address, value);
            }
        }
        uint32_t& next_address() noexcept { return next_; } // for save states
        uint16_t Fetch16(uint32_t address) const {
            loaded_ = false; // a new instruction
            Charge<2u, true>(address);
            return FastRead<uint16_t>(address);
        }
        uint32_t Fetch32(uint32_t address) const {
            loaded_ = false;
            Charge<4u, true>(address);
            return FastRead<uint32_t>(address);
        }
        void ChargeCachedFetch4(uint32_t address, uint32_t seq_cost, uint32_t nonseq_cost) const noexcept {
            loaded_ = false;
            RecordMainRamAccess(address);
            cycles_ += (address == next_) ? seq_cost : nonseq_cost;
            next_ = address + 4u;
        }
        // The ARM9 entered another 32-byte line of a directly mapped code page: true when the instruction
        // cache serves it, after charging the line load on a miss.
        bool EnterCodeLine(uint32_t address) const noexcept {
            if (times_->caches == nullptr || address < times_->itcm_end) {
                return false;
            }
            if (times_->caches->code.last == ((address & ~31u) | 1u)) {
                return true; // the refill of a branch just loaded it
            }
            const uint32_t cost = CachedCost<true, false>(*times_->caches, address);
            cycles_ += cost > 1u ? cost - 1u : 0u;
            return cost != 0u;
        }
        void ChargeCachedFetch2(uint32_t address, uint32_t seq_cost, uint32_t nonseq_cost) const noexcept {
            loaded_ = false;
            RecordMainRamAccess(address);
            cycles_ += (address == next_) ? seq_cost : nonseq_cost;
            next_ = address + 2u;
        }
        // The GBA's CPU: every instruction begins with the fetch of the opcode two ahead of it.
        template <uint32_t Width>
        EMUGBDS_ALWAYS_INLINE void ChargeFetchAhead(uint32_t address) const {
            if (fetched_ahead_) {
                fetched_ahead_ = false;
                return;
            }
            const uint32_t region = address >> 24u;
            if (region - 0x08u < 6u) {
                ChargeCartridgeFetch<Width>(address);
            } else {
                cycles_ += times_ != nullptr ? times_->cost[region & 0xFu][1][1][Width == 4u ? 1 : 0] : 1u;
            }
            next_ = address + Width;
        }
        template <uint32_t Width>
        void FetchAhead(uint32_t address) const {
            if (!fetched_ahead_) {
                ChargeFetchAhead<Width>(address);
                fetched_ahead_ = true;
            }
        }
        // Ends such an instruction: the internal cycle of a load comes after its accesses.
        void EndInstruction() const noexcept {
            cycles_ += loaded_ ? 1u : 0u;
            loaded_ = false;
        }
        // After a taken branch, the opcodes at its target and behind it.
        void ChargeBranch(uint32_t target, uint32_t width) const {
            next_ = kNowhere;
            cartridge_next_ = kNowhere;
            fetched_ahead_ = false;
            if (width == 2u) {
                ChargeFetchAhead<2u>(target);
                ChargeFetchAhead<2u>(target + 2u);
            } else {
                ChargeFetchAhead<4u>(target);
                ChargeFetchAhead<4u>(target + 4u);
            }
        }
        void OnDma(uint32_t cycles) noexcept {
            next_ = kNowhere;
            prefetch_start_ -= cycles; // the prefetcher does not stop for it
        }
        uint32_t OnCartridgeDma(uint32_t elapsed) noexcept { return StopPrefetch(taken_ + elapsed); }
        uint16_t CodeFetch16(uint32_t address) const {
            if (read_pages_ != nullptr && (address >> 28u) == 0u && (address & 1u) == 0u) {
                if (fast_->read_hole_size == 0u ||
                    static_cast<uint32_t>(address - fast_->read_hole_start) >= fast_->read_hole_size) {
                    if (const uint8_t* page = read_pages_[address >> FastMemory::kPageShift]) {
                        uint16_t value;
                        std::memcpy(&value, page + (address & FastMemory::kPageMask), sizeof(value));
                        return value;
                    }
                }
            }
            return bus_.Fetch16(address);
        }
        uint32_t CodeFetch32(uint32_t address) const {
            if (read_pages_ != nullptr && (address >> 28u) == 0u && (address & 3u) == 0u) {
                if (fast_->read_hole_size == 0u ||
                    static_cast<uint32_t>(address - fast_->read_hole_start) >= fast_->read_hole_size) {
                    if (const uint8_t* page = read_pages_[address >> FastMemory::kPageShift]) {
                        uint32_t value;
                        std::memcpy(&value, page + (address & FastMemory::kPageMask), sizeof(value));
                        return value;
                    }
                }
            }
            return bus_.Fetch32(address);
        }
        // A taken branch (2S + 1N) refills the pipeline. Every instruction pays for the fetch of its own opcode, so what is left are the
        // two opcodes behind the branch, fetched for nothing: one before it is known to be taken, at `from`, and one that takes as
        // long as the opcode after the target, whose fetch is the last cycle of the branch.
        void Refill(uint32_t target, uint32_t width, uint32_t from, uint32_t from_width) const {
            if (times_ != nullptr && times_->caches != nullptr && times_->caches->code.last == ((from & ~31u) | 1u)) {
                cycles_ += 1u;
            } else {
                cycles_ += from_width == 2u ? Cost<2u, true>(from, true) : Cost<4u, true>(from, true);
            }
            if (times_ != nullptr && times_->caches != nullptr) {
                if (times_->caches->code.last == (((target + width) & ~31u) | 1u)) {
                    cycles_ += 1u;
                    return;
                }
                const uint32_t cached = DirectCachedCost<true, false>(target + width);
                cycles_ += cached != 0u ? cached : width == 2u ? Cost<2u, true>(target + 2u, true) : Cost<4u, true>(target + 4u, true);
            } else if (width == 2u) {
                cycles_ += Cost<2u, true>(target + 2u, true);
            } else {
                cycles_ += Cost<4u, true>(target + 4u, true);
            }
        }
        void AddInternal(uint32_t cycles) const noexcept {
            cycles_ += cycles;
            if (early_internal_ == 0u) {
                next_ = kNowhere; // without prefetch, the GBA's cartridge is addressed anew after a pause
            }
        }
        uint32_t TakeCycles(uint32_t least = 1u) noexcept {
            const uint32_t cycles = std::max(cycles_ - taken_, least);
            taken_ = cycles_;
            return cycles;
        }
        uint32_t TakeCyclesBeforeAccess() noexcept {
            const uint32_t cycles = cycles_ - taken_;
            if (cycles <= 1u) {
                return 0u;
            }
            taken_ = cycles_ - 1u;
            return cycles - 1u;
        }
        // For save states: how far ahead of the CPU the cartridge has been read.
        void SyncPrefetch(core::StateStream& s);
        const FastMemory* fast_memory() const noexcept { return fast_; }
        const AccessTimes* access_times() const noexcept { return times_; }
        const uint8_t* FastCodePage(uint32_t address, uint32_t& mask) const noexcept {
            mask = FastMemory::kPageMask;
            if (!fast_ || fast_->read_hole_size) return nullptr;
            if ((address >> 28u) == 0u) return read_pages_[address >> FastMemory::kPageShift];
            if (address - 0xFFFF0000u < fast_->high_bios_size && fast_->high_bios) {
                mask = std::min(mask, fast_->high_bios_mask);
                return fast_->high_bios + ((address & ~FastMemory::kPageMask) & fast_->high_bios_mask);
            }
            return nullptr;
        }
        template <uint32_t Width>
        uint32_t TableCodeCost(uint32_t address, bool sequential) const noexcept {
            return TableCost<Width, true>(*times_, address, sequential);
        }
        const uint8_t* FastReadPage(uint32_t address) const noexcept {
            if (read_pages_ == nullptr || (address >> 28u) != 0u) {
                return nullptr;
            }
            if (fast_->read_hole_size != 0u &&
                (address >> FastMemory::kPageShift) == (fast_->read_hole_start >> FastMemory::kPageShift)) {
                return nullptr;
            }
            return read_pages_[address >> FastMemory::kPageShift];
        }
        uint8_t* FastWritePage(uint32_t address) const noexcept {
            return (write_pages_ != nullptr && (address >> 28u) == 0u)
                ? write_pages_[address >> FastMemory::kPageShift]
                : nullptr;
        }
        bool HasAccessTable() const noexcept { return times_ != nullptr; }
        void ChargeBlockRead(uint32_t start_address, uint32_t count) const noexcept {
            if (!loaded_) {
                loaded_ = true;
                cycles_ += early_internal_;
            }
            if (!ChargeCachedBlock<false>(start_address, count)) {
                ChargeUncachedBlock(start_address, count);
            }
            next_ = start_address + count * 4u;
        }
        void ChargeBlockWrite(uint32_t start_address, uint32_t count) const noexcept {
            if (!ChargeCachedBlock<true>(start_address, count)) {
                ChargeUncachedBlock(start_address, count);
            }
            next_ = start_address + count * 4u;
        }

    private:
        static constexpr uint32_t kNowhere = 0xFFFFFFFFu;

        // GBATEK "GamePak Prefetch": the cartridge goes on with the next halfwords whenever the CPU does not use its bus, up
        // to 8 of them. From `prefetch_start_` on it reads the one at `cartridge_next_`.
        // Something else needs the cartridge. Returns 1 when a halfword is in its last cycle, which cannot be stopped any more.
        uint32_t StopPrefetch(uint32_t now) const noexcept {
            if (cartridge_next_ == kNowhere) {
                return 0u;
            }
            const uint32_t sequential = times_->cost[(cartridge_next_ >> 24u) & 0xFu][1][1][0];
            const uint32_t ahead = now - prefetch_start_;
            cartridge_next_ = kNowhere;
            return times_->cartridge_prefetch && ahead < 8u * sequential && ahead % sequential == sequential - 1u ? 1u : 0u;
        }
        template <uint32_t Width>
        EMUGBDS_NEVER_INLINE void ChargeCartridgeFetch(uint32_t address) const noexcept {
            constexpr uint32_t kHalfwords = Width / 2u;
            const auto& cost = times_->cost[(address >> 24u) & 0xFu][1];
            const uint32_t sequential = cost[1][0];
            const bool prefetch = times_->cartridge_prefetch;
            // A new 128 KiB block always begins with a non-sequential access.
            if (address == (prefetch ? cartridge_next_ : next_) && (address & 0x1FFFFu) != 0u) {
                const uint32_t needed = kHalfwords * sequential;
                if (prefetch) {
                    const uint32_t ahead = std::min(cycles_ - prefetch_start_, 8u * sequential);
                    if (ahead >= needed) { // all of it is in the buffer
                        prefetch_start_ = cycles_ - ahead + needed;
                        cycles_ += 1u;
                    } else {
                        cycles_ += needed - ahead;
                        prefetch_start_ = cycles_;
                    }
                } else {
                    cycles_ += needed;
                }
            } else {
                cycles_ += cost[0][Width == 4u ? 1 : 0];
                prefetch_start_ = cycles_;
            }
            cartridge_next_ = address + Width;
        }
        void ChargeUncachedBlock(uint32_t start_address, uint32_t count) const noexcept {
            const uint32_t end = start_address + count * 4u - 4u;
            if (early_internal_ == 0u && end >= 0x08000000u) { // also a block that runs from OAM into the cartridge
                cycles_ += StopPrefetch(cycles_);
                for (uint32_t address = start_address; address != end + 4u; address += 4u) {
                    cycles_ += TableCost<4u, false>(*times_, address, address != start_address && (address & 0x1FFFFu) != 0u);
                }
                return;
            }
            cycles_ += TableCost<4u, false>(*times_, start_address, start_address == next_);
            if (count > 1u) {
                cycles_ += (count - 1u) * TableCost<4u, false>(*times_, start_address + 4u, true);
            }
        }
        // `count` words of cached memory: a cycle each, plus the line loads. False when it is not cached.
        template <bool Write>
        bool ChargeCachedBlock(uint32_t start_address, uint32_t count) const noexcept {
            const uint32_t first = DirectCachedCost<false, Write>(start_address);
            if (first == 0u) {
                return false;
            }
            cycles_ += first + count - 1u;
            if constexpr (!Write) {
                const uint32_t end = start_address + count * 4u;
                for (uint32_t line = (start_address | 31u) + 1u; line < end; line += 32u) {
                    const uint32_t cost = CachedCost<false, false>(*times_->caches, line);
                    cycles_ += cost > 1u ? cost - 1u : 0u;
                }
            }
            return true;
        }
        template <typename T>
        T FastRead(uint32_t address) const {
            if (read_pages_ != nullptr && (address >> 28u) == 0u) {
                if (fast_->read_hole_size == 0u ||
                    static_cast<uint32_t>(address - fast_->read_hole_start) >= fast_->read_hole_size) {
                    if constexpr (sizeof(T) == 1u) {
                        if (const uint8_t* page = read_pages_[address >> FastMemory::kPageShift]) {
                            return page[address & FastMemory::kPageMask];
                        }
                    } else if ((address & (sizeof(T) - 1u)) == 0u) {
                        if (const uint8_t* page = read_pages_[address >> FastMemory::kPageShift]) {
                            T value;
                            std::memcpy(&value, page + (address & FastMemory::kPageMask), sizeof(T));
                            return value;
                        }
                    }
                }
            }
            if constexpr (sizeof(T) == 1u) {
                return bus_.Read8(address);
            } else if constexpr (sizeof(T) == 2u) {
                return bus_.Read16(address);
            } else {
                return bus_.Read32(address);
            }
        }
        template <typename T>
        void FastWrite(uint32_t address, T value) {
            if (write_pages_ != nullptr && (address >> 28u) == 0u) {
                if constexpr (sizeof(T) == 1u) {
                    if (uint8_t* page = write_pages_[address >> FastMemory::kPageShift]) {
                        page[address & FastMemory::kPageMask] = value;
                        return;
                    }
                } else if ((address & (sizeof(T) - 1u)) == 0u) {
                    if (uint8_t* page = write_pages_[address >> FastMemory::kPageShift]) {
                        std::memcpy(page + (address & FastMemory::kPageMask), &value, sizeof(T));
                        return;
                    }
                }
            }
            if constexpr (sizeof(T) == 1u) {
                bus_.Write8(address, value);
            } else if constexpr (sizeof(T) == 2u) {
                bus_.Write16(address, value);
            } else {
                bus_.Write32(address, value);
            }
        }
        template <uint32_t Width, bool Code>
        uint32_t Cost(uint32_t address, bool sequential) const {
            return times_ != nullptr ? TableCost<Width, Code>(*times_, address, sequential)
                                     : bus_.AccessCycles(address, Width, sequential, Code);
        }
        template <uint32_t Width, bool Code>
        EMUGBDS_ALWAYS_INLINE static uint32_t TableCost(const AccessTimes& times, uint32_t address, bool sequential) noexcept {
            if constexpr (Code) {
                if (address < times.itcm_end) {
                    return times.tcm_cost;
                }
            } else {
                if (address < times.itcm_end || address - times.dtcm_base < times.dtcm_size) {
                    return times.tcm_cost;
                }
            }
            if (times.main_ram_accessed != nullptr && (address >> 24u) == 2u) {
                *times.main_ram_accessed = true;
            }
            return times.cost[(address >> 24u) & 0xFu][Code ? 1 : 0][sequential ? 1 : 0][Width == 4u ? 1 : 0];
        }
        void RecordMainRamAccess(uint32_t address) const noexcept {
            if (times_ != nullptr && times_->main_ram_accessed != nullptr && (address >> 24u) == 2u) {
                *times_->main_ram_accessed = true;
            }
        }
        // An access to memory the ARM9's caches may hold; returns 0 when it is not cached.
        // shortcut: the write buffer never fills, so writes to cached memory cost one cycle.
        template <bool Code, bool Write>
        EMUGBDS_ALWAYS_INLINE static uint32_t CachedCost(CacheModel& caches, uint32_t address) noexcept {
            if ((address >> 24u) == 0x02u) {
                if ((caches.cacheable[(address >> 12u) & 0xFFFu] & (Code ? CacheModel::kCacheCode : CacheModel::kCacheData)) == 0u) {
                    return 0u;
                }
                if constexpr (Write) {
                    return 1u;
                } else if constexpr (Code) {
                    return caches.code.Touch(address) ? 1u : CacheModel::kMainRamMiss;
                } else {
                    return caches.data.Touch(address) ? 1u : CacheModel::kMainRamMiss;
                }
            }
            if (Code && caches.bios_cacheable && address >= 0xFFFF0000u) {
                return caches.code.Touch(address) ? 1u : CacheModel::kBiosMiss;
            }
            return 0u;
        }
        // CachedCost for any address and CPU: 0 as well on CPUs without caches and in the TCMs, which come first.
        template <bool Code, bool Write>
        uint32_t DirectCachedCost(uint32_t address) const noexcept {
            if (times_ == nullptr || times_->caches == nullptr || address < times_->itcm_end ||
                (!Code && address - times_->dtcm_base < times_->dtcm_size)) {
                return 0u;
            }
            return CachedCost<Code, Write>(*times_->caches, address);
        }
        template <uint32_t Width, bool Code, bool Write = false>
        void Charge(uint32_t address) const {
            if (times_ != nullptr && times_->caches != nullptr) {
                if constexpr (!Code) { // stacks live in the DTCM
                    if (address - times_->dtcm_base < times_->dtcm_size) {
                        cycles_ += times_->tcm_cost;
                        next_ = address + Width;
                        return;
                    }
                }
                const uint32_t last = Code ? times_->caches->code.last : times_->caches->data.last;
                if (last == ((address & ~31u) | 1u)) { // still the same cache line
                    cycles_ += 1u;
                    next_ = address + Width;
                    return;
                }
                ChargeWithCaches<Width, Code, Write>(address);
                return;
            }
            if (address >= 0x08000000u) {
                cycles_ += StopPrefetch(cycles_);
            }
            cycles_ += Cost<Width, Code>(address, address == next_);
            next_ = address + Width;
            if (next_ >= 0x08000000u && (next_ & 0x1FFFFu) == 0u) {
                next_ = kNowhere; // a cartridge address counter does not carry into the next 128 KiB
            }
        }
        template <uint32_t Width, bool Code, bool Write>
        EMUGBDS_NEVER_INLINE void ChargeWithCaches(uint32_t address) const {
            const uint32_t cost = DirectCachedCost<Code, Write>(address);
            cycles_ += cost != 0u ? cost : Cost<Width, Code>(address, address == next_);
            next_ = address + Width;
        }
        template <uint32_t Width>
        void ChargeRead(uint32_t address) const {
            if (!loaded_) {
                loaded_ = true;
                cycles_ += early_internal_; // the load's internal cycle
            }
            Charge<Width, false>(address);
        }

        IBus& bus_;
        mutable uint32_t cycles_ = 0u; // runs on, and wraps
        uint32_t taken_ = 0u;          // what TakeCycles has given of it
        mutable uint32_t next_ = kNowhere; // the address a sequential access would use
        mutable uint32_t cartridge_next_ = kNowhere;
        mutable uint32_t prefetch_start_ = 0u;
        mutable bool fetched_ahead_ = false; // the next instruction's fetch has been charged
        mutable bool loaded_ = false;
        const uint32_t early_internal_; // the GBA counts a load's internal cycle where it happens, the DS with its first access
        const AccessTimes* times_ = nullptr;
        const FastMemory* fast_ = nullptr;
        const uint8_t* const* read_pages_ = nullptr;
        uint8_t* const* write_pages_ = nullptr;
    };

    // RunNoPrefetch's current code page and its fetch costs; stale once FastMemory::revision moves on.
    struct CodePage {
        const uint8_t* bytes = nullptr;
        uint32_t tag = 0xFFFFFFFFu;
        uint32_t revision = 0u;
        uint32_t seq_cost4 = 1u;
        uint32_t nonseq_cost4 = 1u;
        uint32_t seq_cost2 = 1u;
        uint32_t nonseq_cost2 = 1u;
        uint32_t mask = FastMemory::kPageMask;
    };

    TimedBus bus_;
    CodePage code_page_{};
    ICpuHost& host_;
    bool v5_ = false;
    bool prefetch_pipeline_ = false;
    bool load_interworking_ = true;
    CpuState cpu_{};
    std::array<uint32_t, 2> pipeline_{};
    uint32_t pipeline_pc_ = 0u;
    bool pipeline_thumb_ = false;
    bool pipeline_valid_ = false;
    uint64_t trace_frame_ = 0;
    uint64_t unknown_arm_instruction_count_ = 0;
    UnsupportedArmStats unsupported_arm_stats_{};
    std::string last_error_;
};

template <bool V5, typename CheckIrq, typename CheckStop>
bool ArmCpu::RunNoPrefetch(int64_t& balance, CheckIrq&& check_irq, CheckStop&& check_stop) {
    constexpr auto& kArmTable = V5 ? detail::kArmTableV5 : detail::kArmTableV4;
    const FastMemory* fast = bus_.fast_memory();
    const AccessTimes* times = bus_.access_times();

    CodePage code = code_page_; // slices are short, so the page usually is still the one from the last slice
    uint32_t code_line = 0xFFFFFFFFu; // the ARM9's current instruction cache line
    bool code_line_cached = false;

    cpu_.thumb = (cpu_.cpsr & kCpsrThumbBit) != 0u;

    while (balance > 0) {
        check_irq();
        if (balance <= 0) {
            break; // a shared-bus grant may have to wait for the next slice
        }

        const uint32_t pc = cpu_.r[15];
        bool ok = true;
        if (cpu_.thumb) {
            uint16_t thumb_instruction = 0u;
            const uint32_t page_idx = pc >> FastMemory::kPageShift;
            if (page_idx == code.tag && fast->revision == code.revision && (pc & 1u) == 0u) {
                std::memcpy(&thumb_instruction, code.bytes + (pc & code.mask), sizeof(thumb_instruction));
                if constexpr (V5) {
                    if ((pc >> 5u) != code_line) {
                        code_line = pc >> 5u;
                        code_line_cached = bus_.EnterCodeLine(pc);
                    }
                }
                bus_.ChargeCachedFetch2(pc, code_line_cached ? 1u : code.seq_cost2, code_line_cached ? 1u : code.nonseq_cost2);
            } else {
                thumb_instruction = bus_.Fetch16(pc);
                if (fast != nullptr && times != nullptr) {
                    uint32_t mask;
                    if (const uint8_t* p = bus_.FastCodePage(pc, mask)) {
                        code = {p, page_idx, fast->revision, bus_.TableCodeCost<4u>(pc, true), bus_.TableCodeCost<4u>(pc, false),
                            bus_.TableCodeCost<2u>(pc, true), bus_.TableCodeCost<2u>(pc, false), mask};
                        code_page_ = code;
                    }
                }
            }
            ok = ExecuteThumbInstruction(thumb_instruction, pc, pc + 4u);
            if (cpu_.r[15] != pc + 2u) {
                pipeline_valid_ = false;
                bus_.Refill(cpu_.r[15], cpu_.thumb ? 2u : 4u, pc, 2u);
            }
        } else {
            uint32_t instruction = 0u;
            const uint32_t page_idx = pc >> FastMemory::kPageShift;
            if (page_idx == code.tag && fast->revision == code.revision && (pc & 3u) == 0u) {
                std::memcpy(&instruction, code.bytes + (pc & code.mask), sizeof(instruction));
                if constexpr (V5) {
                    if ((pc >> 5u) != code_line) {
                        code_line = pc >> 5u;
                        code_line_cached = bus_.EnterCodeLine(pc);
                    }
                }
                bus_.ChargeCachedFetch4(pc, code_line_cached ? 1u : code.seq_cost4, code_line_cached ? 1u : code.nonseq_cost4);
            } else {
                instruction = bus_.Fetch32(pc);
                if (fast != nullptr && times != nullptr) {
                    uint32_t mask;
                    if (const uint8_t* p = bus_.FastCodePage(pc, mask)) {
                        code = {p, page_idx, fast->revision, bus_.TableCodeCost<4u>(pc, true), bus_.TableCodeCost<4u>(pc, false),
                            bus_.TableCodeCost<2u>(pc, true), bus_.TableCodeCost<2u>(pc, false), mask};
                        code_page_ = code;
                    }
                }
            }

            const uint32_t fetch_pc = pc + 8u;
            const uint32_t next_pc = pc + 4u;
            const uint32_t cond = instruction >> 28u;

            if (cond != 0xEu) {
                if (cond == 0xFu) {
                    if constexpr (V5) {
                        ok = ExecuteArmUnconditional(instruction, fetch_pc, next_pc);
                        if (cpu_.r[15] != next_pc) {
                            pipeline_valid_ = false;
                            bus_.Refill(cpu_.r[15], cpu_.thumb ? 2u : 4u, pc, 4u);
                        }
                    } else {
                        cpu_.r[15] = next_pc;
                    }
                    if (!ok) {
                        return false;
                    }
                    balance -= bus_.TakeCycles();
                    if (check_stop(balance)) {
                        return true;
                    }
                    continue;
                }
                if (!ConditionPassedCond(cond)) {
                    cpu_.r[15] = next_pc;
                    balance -= bus_.TakeCycles();
                    if (check_stop(balance)) {
                        return true;
                    }
                    continue;
                }
            }

            const uint32_t key = ((instruction >> 16u) & 0xFF0u) | ((instruction >> 4u) & 0xFu);
            switch (kArmTable[key]) {
            case detail::ArmOp::DpImmNoFlags:
                ok = ExecuteArmDpImmNoFlags(instruction, fetch_pc, next_pc);
                break;
            case detail::ArmOp::DpImmFlags:
                ok = ExecuteArmDpImmFlags(instruction, fetch_pc, next_pc);
                break;
            case detail::ArmOp::DpRegShiftImmNoFlags:
                if (!ExecuteSimpleArmRegister(instruction, fetch_pc, next_pc))
                    ok = ExecuteArmDpRegShiftImmNoFlags(instruction, fetch_pc, next_pc);
                break;
            case detail::ArmOp::DpRegShiftImmFlags:
                ok = ExecuteArmDpRegShiftImmFlags(instruction, fetch_pc, next_pc);
                break;
            case detail::ArmOp::DpRegShiftReg:
                ok = ExecuteArmDataProcessing(instruction, fetch_pc, next_pc);
                break;
            case detail::ArmOp::SingleDataTransferImm:
                if (!ExecuteSimpleArmLoad(instruction, fetch_pc, next_pc))
                    ok = ExecuteArmSingleDataTransferImm(instruction, fetch_pc, next_pc);
                break;
            case detail::ArmOp::SingleDataTransferReg:
                ok = ExecuteArmSingleDataTransfer(instruction, fetch_pc, next_pc);
                break;
            case detail::ArmOp::Branch: {
                const int32_t signed_offset = static_cast<int32_t>(instruction << 8u) >> 6;
                cpu_.r[15] = fetch_pc + static_cast<uint32_t>(signed_offset);
                break;
            }
            case detail::ArmOp::BranchLink: {
                const int32_t signed_offset = static_cast<int32_t>(instruction << 8u) >> 6;
                cpu_.r[14] = next_pc;
                cpu_.r[15] = fetch_pc + static_cast<uint32_t>(signed_offset);
                break;
            }
            case detail::ArmOp::BlockDataTransfer:
                if (!ExecuteArmBlockDataTransfer(instruction, fetch_pc, next_pc)) {
                    ok = HandleUnsupportedArm(UnsupportedArmClass::BlockTransfer, next_pc);
                }
                break;
            case detail::ArmOp::BranchExchange:
                if ((instruction & 0x0FFFFFF0u) == 0x012FFF10u) {
                    const uint32_t target = ReadArmRegister(instruction & 0xFu, fetch_pc);
                    const bool next_thumb = (target & 1u) != 0u;
                    SetThumbState(next_thumb);
                    cpu_.r[15] = next_thumb ? (target & ~1u) : (target & ~3u);
                } else {
                    ok = ExecuteArmDataProcessing(instruction, fetch_pc, next_pc);
                }
                break;
            case detail::ArmOp::HalfwordTransfer:
                if (!ExecuteArmHalfwordTransfer(instruction, fetch_pc, next_pc)) {
                    ok = HandleUnsupportedArm(UnsupportedArmClass::Generic, next_pc);
                }
                break;
            case detail::ArmOp::PsrTransfer:
                if ((instruction & 0x0FBF0FFFu) == 0x010F0000u ||
                    (instruction & 0x0FB0FFF0u) == 0x0120F000u ||
                    (instruction & 0x0FB0F000u) == 0x0320F000u) {
                    if (!ExecuteArmPsrTransfer(instruction, fetch_pc, next_pc)) {
                        ok = HandleUnsupportedArm(UnsupportedArmClass::Generic, next_pc);
                    }
                } else {
                    ok = ExecuteArmDataProcessing(instruction, fetch_pc, next_pc);
                }
                break;
            case detail::ArmOp::Multiply:
                if (!ExecuteArmMultiply(instruction, fetch_pc, next_pc)) {
                    ok = HandleUnsupportedArm(UnsupportedArmClass::Multiply, next_pc);
                }
                break;
            case detail::ArmOp::MultiplyLong:
                if (!ExecuteArmMultiplyLong(instruction, fetch_pc, next_pc)) {
                    ok = HandleUnsupportedArm(UnsupportedArmClass::Multiply, next_pc);
                }
                break;
            case detail::ArmOp::Swap:
                if ((instruction & 0x00000F00u) == 0u) {
                    ok = ExecuteArmSwap(instruction, next_pc);
                } else {
                    ok = ExecuteArmDataProcessing(instruction, fetch_pc, next_pc);
                }
                break;
            case detail::ArmOp::SoftwareInterrupt:
                if (!ExecuteArmSoftwareInterrupt(instruction, next_pc)) {
                    ok = HandleUnsupportedArm(UnsupportedArmClass::SoftwareInterrupt, next_pc);
                }
                break;
            case detail::ArmOp::V5Misc:
            case detail::ArmOp::V5Coprocessor:
                if constexpr (V5) {
                    bool handled = false;
                    const bool v5_ok = ExecuteArmV5Instruction(instruction, fetch_pc, next_pc, handled);
                    if (handled) {
                        ok = v5_ok || HandleUnsupportedArm(UnsupportedArmClass::Generic, next_pc);
                    } else {
                        ok = ExecuteArmDataProcessing(instruction, fetch_pc, next_pc);
                    }
                } else {
                    ok = HandleUnsupportedArm(UnsupportedArmClass::Generic, next_pc);
                }
                break;
            case detail::ArmOp::Unsupported:
            default:
                ok = HandleUnsupportedArm(UnsupportedArmClass::Generic, next_pc);
                break;
            }

            if (cpu_.r[15] != next_pc) {
                pipeline_valid_ = false;
                bus_.Refill(cpu_.r[15], cpu_.thumb ? 2u : 4u, pc, 4u);
            }
        }

        if (!ok) {
            return false;
        }
        balance -= bus_.TakeCycles();
        if (check_stop(balance)) {
            return true;
        }

    }
    return true;
}

} // namespace emugbds::arm
