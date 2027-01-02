#include "emugbds/arm/ArmCpu.h"
#include "emugbds/core/StateStream.h"
#include "emugbds/arm/CpuConstants.h"
#include "emugbds/arm/DebugTrace.h"

namespace emugbds::arm {

void ArmCpu::Reset() noexcept {
    cpu_ = {};
    pipeline_ = {};
    pipeline_pc_ = 0u;
    pipeline_thumb_ = false;
    pipeline_valid_ = false;
    unknown_arm_instruction_count_ = 0;
    unsupported_arm_stats_ = {};
    last_error_.clear();
}


bool ArmCpu::Step(std::string& error) {
    if (StepFast()) {
        return true;
    }
    error = last_error_;
    return false;
}


bool ArmCpu::StepFast() {
    if (prefetch_pipeline_) {
        return StepPrefetchFast();
    }
    const bool thumb = (cpu_.cpsr & kCpsrThumbBit) != 0u;
    cpu_.thumb = thumb;
    const uint32_t pc = cpu_.r[15];

    if (thumb) {
        const bool ok = ExecuteThumbInstruction(bus_.Fetch16(pc), pc, pc + 4u);
        if (cpu_.r[15] != pc + 2u) {
            pipeline_valid_ = false;
            bus_.Refill(cpu_.r[15], (cpu_.cpsr & kCpsrThumbBit) != 0u ? 2u : 4u, pc, 2u);
        }
        return ok;
    }
    const uint32_t instruction = bus_.Fetch32(pc);
    bool ok = true;
    const uint32_t fetch_pc = pc + 8u;
    const uint32_t next_pc = pc + 4u;
    const uint32_t cond = instruction >> 28u;

    if (cond != 0xEu) {
        if (cond == 0xFu) {
            if (v5_) {
                ok = ExecuteArmUnconditional(instruction, fetch_pc, next_pc);
                const uint32_t next_width = (cpu_.cpsr & kCpsrThumbBit) != 0u ? 2u : 4u;
                if (cpu_.r[15] != next_pc) {
                    pipeline_valid_ = false;
                    bus_.Refill(cpu_.r[15], next_width, pc, 4u);
                }
                return ok;
            }
            cpu_.r[15] = next_pc;
            return true;
        }
        if (!ConditionPassedCond(cond)) {
            cpu_.r[15] = next_pc;
            return true;
        }
    }

    const uint32_t key = ((instruction >> 16u) & 0xFF0u) | ((instruction >> 4u) & 0xFu);
    const detail::ArmOp op = (v5_ ? detail::kArmTableV5 : detail::kArmTableV4)[key];

    switch (op) {
    case detail::ArmOp::DpImmNoFlags:
        ok = ExecuteArmDpImmNoFlags(instruction, fetch_pc, next_pc);
        break;
    case detail::ArmOp::DpImmFlags:
        ok = ExecuteArmDpImmFlags(instruction, fetch_pc, next_pc);
        break;
    case detail::ArmOp::DpRegShiftImmNoFlags:
        ok = ExecuteArmDpRegShiftImmNoFlags(instruction, fetch_pc, next_pc);
        break;
    case detail::ArmOp::DpRegShiftImmFlags:
        ok = ExecuteArmDpRegShiftImmFlags(instruction, fetch_pc, next_pc);
        break;
    case detail::ArmOp::DpRegShiftReg:
        ok = ExecuteArmDataProcessing(instruction, fetch_pc, next_pc);
        break;
    case detail::ArmOp::SingleDataTransferImm:
        ok = ExecuteArmSingleDataTransferImm(instruction, fetch_pc, next_pc);
        break;
    case detail::ArmOp::SingleDataTransferReg:
        ok = ExecuteArmSingleDataTransfer(instruction, fetch_pc, next_pc);
        break;
    case detail::ArmOp::Branch: {
        const int32_t signed_offset = static_cast<int32_t>(instruction << 8u) >> 6;
        cpu_.r[15] = fetch_pc + static_cast<uint32_t>(signed_offset);
#ifndef NDEBUG
        RecordPcFlowEvent("ARM.B/BL", pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
#endif
        break;
    }
    case detail::ArmOp::BranchLink: {
        const int32_t signed_offset = static_cast<int32_t>(instruction << 8u) >> 6;
        cpu_.r[14] = next_pc;
        cpu_.r[15] = fetch_pc + static_cast<uint32_t>(signed_offset);
#ifndef NDEBUG
        RecordPcFlowEvent("ARM.B/BL", pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
#endif
        break;
    }
    case detail::ArmOp::BlockDataTransfer:
        if (!ExecuteArmBlockDataTransfer(instruction, fetch_pc, next_pc)) {
            ok = HandleUnsupportedArm(UnsupportedArmClass::BlockTransfer, next_pc);
        }
        break;
    case detail::ArmOp::BranchExchange:
        if ((instruction & 0x0FFFFFF0u) == 0x012FFF10u) {
            const uint32_t rn = instruction & 0xFu;
            const uint32_t target = ReadArmRegister(rn, fetch_pc);
            const bool next_thumb = (target & 1u) != 0u;
            SetThumbState(next_thumb);
            cpu_.r[15] = next_thumb ? (target & ~1u) : (target & ~3u);
#ifndef NDEBUG
            RecordPcFlowEvent("ARM.BX", pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
#endif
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
    case detail::ArmOp::V5Coprocessor: {
        bool handled = false;
        const bool v5_ok = ExecuteArmV5Instruction(instruction, fetch_pc, next_pc, handled);
        if (handled) {
            ok = v5_ok || HandleUnsupportedArm(UnsupportedArmClass::Generic, next_pc);
        } else {
            ok = ExecuteArmDataProcessing(instruction, fetch_pc, next_pc);
        }
        break;
    }
    case detail::ArmOp::Unsupported:
    default:
        ok = HandleUnsupportedArm(UnsupportedArmClass::Generic, next_pc);
        break;
    }

    if (cpu_.r[15] != next_pc) {
        pipeline_valid_ = false;
        bus_.Refill(cpu_.r[15], (cpu_.cpsr & kCpsrThumbBit) != 0u ? 2u : 4u, pc, 4u);
    }
    return ok;
}


bool ArmCpu::StepPrefetchFast() {
    const bool thumb = (cpu_.cpsr & kCpsrThumbBit) != 0u;
    cpu_.thumb = thumb;
    const uint32_t pc = cpu_.r[15];

    if (thumb) {
        if (!pipeline_valid_ || pipeline_pc_ != pc || !pipeline_thumb_) {
            pipeline_[0] = bus_.CodeFetch16(pc);
            pipeline_[1] = bus_.CodeFetch16(pc + 2u);
            pipeline_pc_ = pc;
            pipeline_thumb_ = true;
            pipeline_valid_ = true;
        }
        const uint16_t instruction = static_cast<uint16_t>(pipeline_[0]);
        bus_.ChargeFetchAhead<2u>(pc + 4u);
        pipeline_[0] = pipeline_[1];
        pipeline_[1] = bus_.CodeFetch16(pc + 4u);
        pipeline_pc_ = pc + 2u;

        const bool ok = ExecuteThumbInstruction(instruction, pc, pc + 4u);
        bus_.EndInstruction();
        if (cpu_.r[15] != pc + 2u || !cpu_.thumb || !pipeline_valid_) {
            pipeline_valid_ = false;
            bus_.ChargeBranch(cpu_.r[15], cpu_.thumb ? 2u : 4u);
        }
        return ok;
    }

    if (!pipeline_valid_ || pipeline_pc_ != pc || pipeline_thumb_) {
        pipeline_[0] = bus_.CodeFetch32(pc);
        pipeline_[1] = bus_.CodeFetch32(pc + 4u);
        pipeline_pc_ = pc;
        pipeline_thumb_ = false;
        pipeline_valid_ = true;
    }
    const uint32_t instruction = pipeline_[0];
    bus_.ChargeFetchAhead<4u>(pc + 8u);
    pipeline_[0] = pipeline_[1];
    pipeline_[1] = bus_.CodeFetch32(pc + 8u);
    pipeline_pc_ = pc + 4u;

    const uint32_t fetch_pc = pc + 8u;
    const uint32_t next_pc = pc + 4u;
    const uint32_t cond = instruction >> 28u;
    if (cond != 0xEu) {
        if (!ConditionPassedCond(cond)) {
            cpu_.r[15] = next_pc;
            return true;
        }
    }

    bool ok = true;
    const uint32_t key = ((instruction >> 16u) & 0xFF0u) | ((instruction >> 4u) & 0xFu);
    switch (detail::kArmTableV4[key]) {
    case detail::ArmOp::DpImmNoFlags: ok = ExecuteArmDpImmNoFlags(instruction, fetch_pc, next_pc); break;
    case detail::ArmOp::DpImmFlags: ok = ExecuteArmDpImmFlags(instruction, fetch_pc, next_pc); break;
    case detail::ArmOp::DpRegShiftImmNoFlags: ok = ExecuteArmDpRegShiftImmNoFlags(instruction, fetch_pc, next_pc); break;
    case detail::ArmOp::DpRegShiftImmFlags: ok = ExecuteArmDpRegShiftImmFlags(instruction, fetch_pc, next_pc); break;
    case detail::ArmOp::DpRegShiftReg: ok = ExecuteArmDataProcessing(instruction, fetch_pc, next_pc); break;
    case detail::ArmOp::SingleDataTransferImm: ok = ExecuteArmSingleDataTransferImm(instruction, fetch_pc, next_pc); break;
    case detail::ArmOp::SingleDataTransferReg: ok = ExecuteArmSingleDataTransfer(instruction, fetch_pc, next_pc); break;
    case detail::ArmOp::Branch:
        JumpTo(fetch_pc + static_cast<uint32_t>(static_cast<int32_t>(instruction << 8u) >> 6));
        break;
    case detail::ArmOp::BranchLink:
        cpu_.r[14] = next_pc;
        JumpTo(fetch_pc + static_cast<uint32_t>(static_cast<int32_t>(instruction << 8u) >> 6));
        break;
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
            JumpTo(next_thumb ? (target & ~1u) : (target & ~3u));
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
    default:
        ok = HandleUnsupportedArm(UnsupportedArmClass::Generic, next_pc);
        break;
    }

    bus_.EndInstruction();
    if (cpu_.r[15] != next_pc || cpu_.thumb || !pipeline_valid_) {
        pipeline_valid_ = false;
        bus_.ChargeBranch(cpu_.r[15], cpu_.thumb ? 2u : 4u);
    }
    return ok;
}


uint32_t ArmCpu::PrefetchedOpcode() const {
    const uint32_t latest = pipeline_[1]; // [$+8] in ARM code, [$+4] in Thumb
    if (!pipeline_thumb_) {
        return latest;
    }
    const uint32_t pc = pipeline_pc_ - 2u;
    const bool aligned = (pc & 2u) == 0u;
    switch (pc >> 24u) {
    case 0x00u: // BIOS and OAM fetch whole words
    case 0x07u: {
        // Note: if pc+6 is unmapped, CodeFetch16 bounces right back into open bus -> PrefetchedOpcode()
        // and blows the stack. Guard against re-entry so a rogue Thumb jump just gets the latched halfword.
        if (!aligned) return pipeline_[0] | (latest << 16u);
        if (in_prefetch_) return latest * 0x00010001u;
        in_prefetch_ = true;
        const uint16_t hi = bus_.CodeFetch16(pc + 6u);
        in_prefetch_ = false;
        return latest | (static_cast<uint32_t>(hi) << 16u);
    }
    case 0x03u: // IWRAM leaves the other half as the previous fetch left it
        // shortcut: a data read just before would replace that half; no known game depends on it.
        return aligned ? latest | (pipeline_[0] << 16u) : pipeline_[0] | (latest << 16u);
    default: // 16-bit memory puts the halfword on both halves
        return latest * 0x00010001u;
    }
}


bool ArmCpu::HandleUnsupportedArm(UnsupportedArmClass unsupported_class, uint32_t next_pc) {
    RecordUnsupportedArm(unsupported_class);
    cpu_.r[15] = next_pc;
    if (unknown_arm_instruction_count_ > 10'000'000u) {
        const std::string top_class = DominantUnsupportedClassName();
        last_error_ = "CPU halted: too many unsupported instructions (top class: " +
            top_class +
            ", total=" + std::to_string(unknown_arm_instruction_count_) + ")";
        if (top_class == "software-interrupt") {
            last_error_ += "; this usually means the BIOS file is missing";
        }
        return false;
    }
    return true;
}


void ArmCpu::RecordUnsupportedArm(UnsupportedArmClass unsupported_class) noexcept {
    ++unknown_arm_instruction_count_;
    switch (unsupported_class) {
    case UnsupportedArmClass::Generic:
        ++unsupported_arm_stats_.generic;
        break;
    case UnsupportedArmClass::Thumb:
        ++unsupported_arm_stats_.thumb;
        break;
    case UnsupportedArmClass::Multiply:
        ++unsupported_arm_stats_.multiply;
        break;
    case UnsupportedArmClass::BlockTransfer:
        ++unsupported_arm_stats_.block_transfer;
        break;
    case UnsupportedArmClass::SoftwareInterrupt:
        ++unsupported_arm_stats_.software_interrupt;
        break;
    }
}


const char* ArmCpu::DominantUnsupportedClassName() const noexcept {
    const uint64_t generic = unsupported_arm_stats_.generic;
    const uint64_t thumb = unsupported_arm_stats_.thumb;
    const uint64_t multiply = unsupported_arm_stats_.multiply;
    const uint64_t block_transfer = unsupported_arm_stats_.block_transfer;
    const uint64_t software_interrupt = unsupported_arm_stats_.software_interrupt;

    uint64_t best = generic;
    const char* name = "generic";
    if (thumb > best) {
        best = thumb;
        name = "thumb";
    }
    if (multiply > best) {
        best = multiply;
        name = "multiply";
    }
    if (block_transfer > best) {
        best = block_transfer;
        name = "block-transfer";
    }
    if (software_interrupt > best) {
        name = "software-interrupt";
    }
    return name;
}


bool ArmCpu::DecodeArmOperand2(
    uint32_t instruction, uint32_t fetch_pc, uint32_t& operand2, bool& shifter_carry) const noexcept {
    if ((instruction & (1u << 25)) != 0u) {
        const uint32_t imm8 = instruction & 0xFFu;
        const uint32_t rotate = ((instruction >> 8) & 0xFu) * 2u;
        operand2 = Ror(imm8, rotate);
        if (rotate != 0u) {
            shifter_carry = (operand2 & 0x80000000u) != 0;
        }
        return true;
    }

    operand2 = DecodeShiftedRegister(instruction, fetch_pc, shifter_carry);
    return true;
}


uint32_t ArmCpu::DecodeShiftedRegister(uint32_t instruction, uint32_t fetch_pc, bool& shifter_carry) const noexcept {
    const uint32_t rm = instruction & 0xFu;
    const uint32_t shift_type = (instruction >> 5) & 0x3u;
    const bool shift_by_register = (instruction & (1u << 4)) != 0u;

    uint32_t shift_amount = 0;
    if (shift_by_register) {
        const uint32_t rs = (instruction >> 8) & 0xFu;
        shift_amount = ReadArmRegister(rs, fetch_pc) & 0xFFu;
    } else {
        shift_amount = (instruction >> 7) & 0x1Fu;
    }

    const uint32_t value = ReadArmRegister(rm, fetch_pc);
    const bool carry_in = (cpu_.cpsr & (1u << 29)) != 0;

    switch (shift_type) {
    case 0x0: // LSL
        if (shift_amount == 0) {
            shifter_carry = carry_in;
            return value;
        }
        if (shift_amount < 32u) {
            shifter_carry = ((value >> (32u - shift_amount)) & 1u) != 0u;
            return value << shift_amount;
        }
        if (shift_amount == 32u) {
            shifter_carry = (value & 1u) != 0u;
            return 0u;
        }
        shifter_carry = false;
        return 0u;
    case 0x1: { // LSR
        uint32_t amount = shift_amount;
        if (!shift_by_register && amount == 0) {
            amount = 32;
        }
        if (amount == 0) {
            shifter_carry = carry_in;
            return value;
        }
        if (amount < 32u) {
            shifter_carry = ((value >> (amount - 1u)) & 1u) != 0u;
            return value >> amount;
        }
        if (amount == 32u) {
            shifter_carry = ((value >> 31u) & 1u) != 0u;
            return 0u;
        }
        shifter_carry = false;
        return 0u;
    }
    case 0x2: { // ASR
        uint32_t amount = shift_amount;
        if (!shift_by_register && amount == 0) {
            amount = 32;
        }
        if (amount == 0) {
            shifter_carry = carry_in;
            return value;
        }
        if (amount < 32u) {
            shifter_carry = ((value >> (amount - 1u)) & 1u) != 0u;
            return static_cast<uint32_t>(static_cast<int32_t>(value) >> amount);
        }
        const bool sign = (value & 0x80000000u) != 0u;
        shifter_carry = sign;
        return sign ? 0xFFFFFFFFu : 0u;
    }
    case 0x3: { // ROR / RRX
        if (shift_amount == 0) {
            if (!shift_by_register) {
                shifter_carry = (value & 1u) != 0u;
                return (carry_in ? 0x80000000u : 0u) | (value >> 1);
            }
            shifter_carry = carry_in;
            return value;
        }

        const uint32_t amount = shift_amount & 31u;
        if (amount == 0u) {
            shifter_carry = ((value >> 31u) & 1u) != 0u;
            return value;
        }
        const uint32_t rotated = Ror(value, amount);
        shifter_carry = ((rotated >> 31u) & 1u) != 0u;
        return rotated;
    }
    default:
        shifter_carry = carry_in;
        return value;
    }
}


uint32_t ArmCpu::ReadArmUserRegister(uint32_t reg_index, uint32_t fetch_pc) const noexcept {
    reg_index &= 0xFu;
    if (reg_index == 15u) {
        return fetch_pc;
    }
    if (reg_index >= 8u && reg_index <= 12u) {
        return CurrentMode() == kCpuModeFiq ? cpu_.shared_r8_r12[reg_index - 8u] : cpu_.r[reg_index];
    }
    if (reg_index == 13u || reg_index == 14u) {
        if (CurrentMode() != kCpuModeUser && CurrentMode() != kCpuModeSystem) {
            return cpu_.banked_r13_r14_usr[reg_index - 13u];
        }
    }
    return cpu_.r[reg_index];
}


void ArmCpu::WriteArmUserRegister(uint32_t reg_index, uint32_t value) noexcept {
    reg_index &= 0xFu;
    if (reg_index == 15u) {
        WriteArmRegister(reg_index, value);
        return;
    }
    if (reg_index >= 8u && reg_index <= 12u) {
        if (CurrentMode() == kCpuModeFiq) {
            cpu_.shared_r8_r12[reg_index - 8u] = value;
        } else {
            cpu_.r[reg_index] = value;
        }
        return;
    }
    if ((reg_index == 13u || reg_index == 14u) &&
        CurrentMode() != kCpuModeUser && CurrentMode() != kCpuModeSystem) {
        cpu_.banked_r13_r14_usr[reg_index - 13u] = value;
        return;
    }
    cpu_.r[reg_index] = value;
}

void ArmCpu::SetThumbState(bool enabled) noexcept {
    cpu_.thumb = enabled;
    if (enabled) {
        cpu_.cpsr |= kCpsrThumbBit;
    } else {
        cpu_.cpsr &= ~kCpsrThumbBit;
    }
}


bool ArmCpu::IsValidCpuMode(uint32_t mode) noexcept {
    switch (mode) {
    case kCpuModeUser:
    case kCpuModeFiq:
    case kCpuModeIrq:
    case kCpuModeSupervisor:
    case kCpuModeAbort:
    case kCpuModeUndefined:
    case kCpuModeSystem:
        return true;
    default:
        return false;
    }
}


bool ArmCpu::ModeHasSpsr(uint32_t mode) noexcept {
    return mode == kCpuModeFiq ||
        mode == kCpuModeIrq ||
        mode == kCpuModeSupervisor ||
        mode == kCpuModeAbort ||
        mode == kCpuModeUndefined;
}


void ArmCpu::SaveBankedRegistersForMode(uint32_t mode) noexcept {
    if (mode != kCpuModeFiq && IsValidCpuMode(mode)) {
        for (uint32_t reg = 8u; reg <= 12u; ++reg) {
            cpu_.shared_r8_r12[reg - 8u] = cpu_.r[reg];
        }
    }

    switch (mode) {
    case kCpuModeUser:
    case kCpuModeSystem:
        cpu_.banked_r13_r14_usr[0] = cpu_.r[13];
        cpu_.banked_r13_r14_usr[1] = cpu_.r[14];
        break;
    case kCpuModeFiq:
        for (uint32_t reg = 8u; reg <= 14u; ++reg) {
            cpu_.banked_r8_r14_fiq[reg - 8u] = cpu_.r[reg];
        }
        break;
    case kCpuModeIrq:
        cpu_.banked_r13_r14_irq[0] = cpu_.r[13];
        cpu_.banked_r13_r14_irq[1] = cpu_.r[14];
        break;
    case kCpuModeSupervisor:
        cpu_.banked_r13_r14_svc[0] = cpu_.r[13];
        cpu_.banked_r13_r14_svc[1] = cpu_.r[14];
        break;
    case kCpuModeAbort:
        cpu_.banked_r13_r14_abt[0] = cpu_.r[13];
        cpu_.banked_r13_r14_abt[1] = cpu_.r[14];
        break;
    case kCpuModeUndefined:
        cpu_.banked_r13_r14_und[0] = cpu_.r[13];
        cpu_.banked_r13_r14_und[1] = cpu_.r[14];
        break;
    default:
        break;
    }
}


void ArmCpu::RestoreBankedRegistersForMode(uint32_t mode) noexcept {
    if (mode != kCpuModeFiq && IsValidCpuMode(mode)) {
        for (uint32_t reg = 8u; reg <= 12u; ++reg) {
            cpu_.r[reg] = cpu_.shared_r8_r12[reg - 8u];
        }
    }

    switch (mode) {
    case kCpuModeUser:
    case kCpuModeSystem:
        cpu_.r[13] = cpu_.banked_r13_r14_usr[0];
        cpu_.r[14] = cpu_.banked_r13_r14_usr[1];
        break;
    case kCpuModeFiq:
        for (uint32_t reg = 8u; reg <= 14u; ++reg) {
            cpu_.r[reg] = cpu_.banked_r8_r14_fiq[reg - 8u];
        }
        break;
    case kCpuModeIrq:
        cpu_.r[13] = cpu_.banked_r13_r14_irq[0];
        cpu_.r[14] = cpu_.banked_r13_r14_irq[1];
        break;
    case kCpuModeSupervisor:
        cpu_.r[13] = cpu_.banked_r13_r14_svc[0];
        cpu_.r[14] = cpu_.banked_r13_r14_svc[1];
        break;
    case kCpuModeAbort:
        cpu_.r[13] = cpu_.banked_r13_r14_abt[0];
        cpu_.r[14] = cpu_.banked_r13_r14_abt[1];
        break;
    case kCpuModeUndefined:
        cpu_.r[13] = cpu_.banked_r13_r14_und[0];
        cpu_.r[14] = cpu_.banked_r13_r14_und[1];
        break;
    default:
        break;
    }
}


void ArmCpu::SwitchCpuMode(uint32_t new_mode) noexcept {
    const uint32_t current_mode = CurrentMode();
    if (new_mode == current_mode || !IsValidCpuMode(new_mode)) {
        return;
    }

    SaveBankedRegistersForMode(current_mode);
    cpu_.cpsr = (cpu_.cpsr & ~kCpuModeMask) | new_mode;
    RestoreBankedRegistersForMode(new_mode);
}


uint32_t ArmCpu::ReadSpsrForMode(uint32_t mode) const noexcept {
    switch (mode) {
    case kCpuModeFiq:
        return cpu_.spsr_fiq;
    case kCpuModeIrq:
        return cpu_.spsr_irq;
    case kCpuModeSupervisor:
        return cpu_.spsr_svc;
    case kCpuModeAbort:
        return cpu_.spsr_abt;
    case kCpuModeUndefined:
        return cpu_.spsr_und;
    default:
        return 0u;
    }
}


void ArmCpu::WriteSpsrForMode(uint32_t mode, uint32_t value) noexcept {
    switch (mode) {
    case kCpuModeFiq:
        cpu_.spsr_fiq = value;
        break;
    case kCpuModeIrq:
        cpu_.spsr_irq = value;
        break;
    case kCpuModeSupervisor:
        cpu_.spsr_svc = value;
        break;
    case kCpuModeAbort:
        cpu_.spsr_abt = value;
        break;
    case kCpuModeUndefined:
        cpu_.spsr_und = value;
        break;
    default:
        break;
    }
}


uint32_t ArmCpu::ReadCurrentSpsr() const noexcept {
    return ReadSpsrForMode(CurrentMode());
}


bool ArmCpu::WriteCurrentSpsr(uint32_t value) noexcept {
    const uint32_t mode = CurrentMode();
    if (!ModeHasSpsr(mode)) {
        return false;
    }
    WriteSpsrForMode(mode, value);
    return true;
}


void ArmCpu::WriteCpsr(uint32_t value) noexcept {
    const uint32_t current_mode = CurrentMode();
    uint32_t next_mode = value & kCpuModeMask;
    if (!IsValidCpuMode(next_mode)) {
        next_mode = current_mode;
        value = (value & ~kCpuModeMask) | next_mode;
    }

    if (next_mode != current_mode) {
        SaveBankedRegistersForMode(current_mode);
        RestoreBankedRegistersForMode(next_mode);
    }

    cpu_.cpsr = value;
    cpu_.thumb = (cpu_.cpsr & kCpsrThumbBit) != 0u;
}


void ArmCpu::EnterException(
    uint32_t target_mode,
    uint32_t handler_address,
    bool handler_thumb,
    uint32_t return_address,
    bool mask_irq) noexcept {
    const uint32_t saved_cpsr = cpu_.cpsr;
    WriteSpsrForMode(target_mode, saved_cpsr);

    uint32_t exception_cpsr = (saved_cpsr & ~kCpuModeMask) | target_mode;
    if (mask_irq) {
        exception_cpsr |= kCpsrIrqDisableBit;
    }
    if (handler_thumb) {
        exception_cpsr |= kCpsrThumbBit;
    } else {
        exception_cpsr &= ~kCpsrThumbBit;
    }

    WriteCpsr(exception_cpsr);
    cpu_.r[14] = return_address;
    const uint32_t old_pc = cpu_.r[15];
    JumpTo(handler_thumb ? (handler_address & ~1u) : (handler_address & ~3u));
#ifndef NDEBUG
    const char* site = "EXC";
    if (target_mode == kCpuModeIrq) {
        site = "EXC.IRQ";
    } else if (target_mode == kCpuModeSupervisor) {
        site = "EXC.SVC";
    }
    RecordPcFlowEvent(site, old_pc, cpu_.r[15], 0u, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
#endif
}


void ArmCpu::SyncState(core::StateStream& s) {
    s.Tag("ARM_");
    s.Value(cpu_);
    s.Require(IsValidCpuMode(cpu_.cpsr & 0x1Fu));
    if (s.loading()) { // fetches may cross the end of a memory page otherwise; a real one is aligned already
        cpu_.r[15] &= (cpu_.cpsr & kCpsrThumbBit) != 0u ? ~1u : ~3u;
    }
    cpu_.padding = {}; // before version 8 it held whatever was there
    if (s.version() >= 8u) {
        // The next fetch is sequential or not, and may already sit in the pipeline although its memory changed.
        s.Value(bus_.next_address());
        if (s.version() < 13u && prefetch_pipeline_ && bus_.next_address() == cpu_.r[15]) {
            bus_.next_address() += (cpu_.cpsr & kCpsrThumbBit) != 0u ? 4u : 8u; // they counted an opcode when it ran, not when it was fetched
        }
        s.Value(pipeline_);
        s.Value(pipeline_pc_);
        s.Value(pipeline_thumb_);
        s.Value(pipeline_valid_);
    } else if (s.loading()) {
        bus_.next_address() = 0xFFFFFFFFu;
        pipeline_valid_ = false;
    }
    if (prefetch_pipeline_) {
        bus_.SyncPrefetch(s);
    }
}


void ArmCpu::TimedBus::SyncPrefetch(core::StateStream& s) {
    uint32_t ahead = std::min(cycles_ - prefetch_start_, 255u); // more than 8 halfwords ever take
    if (s.version() >= 13u) {
        s.Value(cartridge_next_);
        s.Value(ahead);
        s.Value(fetched_ahead_);
    } else {
        cartridge_next_ = next_;
        ahead = 0u;
        fetched_ahead_ = false;
    }
    if (s.loading()) {
        prefetch_start_ = cycles_ - ahead;
    }
}


void ArmCpu::FetchAhead() {
    if ((cpu_.cpsr & kCpsrThumbBit) != 0u) {
        bus_.FetchAhead<2u>(cpu_.r[15] + 4u);
    } else {
        bus_.FetchAhead<4u>(cpu_.r[15] + 8u);
    }
}


void ArmCpu::TakeInterrupt(uint32_t handler_address, uint32_t return_address) noexcept {
    // The instruction that does not run any more has had its cycle, in which the next opcode came in.
    FetchAhead();
    EnterException(kCpuModeIrq, handler_address, false, return_address, true);
    bus_.ChargeBranch(handler_address, 4u);
}

} // namespace emugbds::arm
