#include "emugbds/arm/ArmCpu.h"
#include "emugbds/arm/CpuConstants.h"
#include "emugbds/arm/DebugTrace.h"

namespace emugbds::arm {

bool ArmCpu::ExecuteArmDpImmNoFlags(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc) {
    const uint32_t opcode = (instruction >> 21u) & 0xFu;
    const uint32_t rd = (instruction >> 12u) & 0xFu;
    const uint32_t rotate = ((instruction >> 8u) & 0xFu) * 2u;
    const uint32_t imm8 = instruction & 0xFFu;
    const uint32_t operand2 = rotate != 0u ? Ror(imm8, rotate) : imm8;

    uint32_t result = 0u;
    if (opcode == 0xDu) { // MOV
        result = operand2;
    } else if (opcode == 0xFu) { // MVN
        result = ~operand2;
    } else {
        const uint32_t rn = (instruction >> 16u) & 0xFu;
        const uint32_t operand1 = ReadArmRegister(rn, fetch_pc);
        switch (opcode) {
        case 0x0u: result = operand1 & operand2; break; // AND
        case 0x1u: result = operand1 ^ operand2; break; // EOR
        case 0x2u: result = operand1 - operand2; break; // SUB
        case 0x3u: result = operand2 - operand1; break; // RSB
        case 0x4u: result = operand1 + operand2; break; // ADD
        case 0x5u: result = operand1 + operand2 + ((cpu_.cpsr >> 29u) & 1u); break; // ADC
        case 0x6u: result = operand1 + ~operand2 + ((cpu_.cpsr >> 29u) & 1u); break; // SBC
        case 0x7u: result = operand2 + ~operand1 + ((cpu_.cpsr >> 29u) & 1u); break; // RSC
        case 0xCu: result = operand1 | operand2; break; // ORR
        case 0xEu: result = operand1 & ~operand2; break; // BIC
        default: // TST/TEQ/CMP/CMN with S=0: no write
            cpu_.r[15] = next_pc;
            return true;
        }
    }

    if (rd == 15u) {
        const uint32_t old_pc = cpu_.r[15];
        JumpTo(result & ~3u);
        RecordPcFlowEvent("ARM.DP.PC", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
        return true;
    }
    cpu_.r[rd] = result;
    cpu_.r[15] = next_pc;
    return true;
}


bool ArmCpu::ExecuteArmDpImmFlags(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc) {
    const uint32_t opcode = (instruction >> 21u) & 0xFu;
    const uint32_t rd = (instruction >> 12u) & 0xFu;
    const uint32_t rotate = ((instruction >> 8u) & 0xFu) * 2u;
    const uint32_t imm8 = instruction & 0xFFu;
    const uint32_t operand2 = rotate != 0u ? Ror(imm8, rotate) : imm8;
    const bool shifter_carry = rotate != 0u ? ((operand2 & 0x80000000u) != 0u) : ((cpu_.cpsr & (1u << 29)) != 0u);

    uint32_t result = 0u;
    bool write_result = true;
    bool use_logic_flags = false;
    bool carry_out = false;
    bool overflow_out = false;

    if (opcode == 0xDu) { // MOVS
        result = operand2;
        use_logic_flags = true;
    } else if (opcode == 0xFu) { // MVNS
        result = ~operand2;
        use_logic_flags = true;
    } else {
        const uint32_t rn = (instruction >> 16u) & 0xFu;
        const uint32_t operand1 = ReadArmRegister(rn, fetch_pc);
        switch (opcode) {
        case 0x0u: result = operand1 & operand2; use_logic_flags = true; break;
        case 0x1u: result = operand1 ^ operand2; use_logic_flags = true; break;
        case 0x2u: // SUBS
            result = operand1 - operand2;
            carry_out = operand1 >= operand2;
            overflow_out = (((operand1 ^ operand2) & (operand1 ^ result)) & 0x80000000u) != 0u;
            break;
        case 0x3u: // RSBS
            result = operand2 - operand1;
            carry_out = operand2 >= operand1;
            overflow_out = (((operand2 ^ operand1) & (operand2 ^ result)) & 0x80000000u) != 0u;
            break;
        case 0x4u: // ADDS
            result = operand1 + operand2;
            carry_out = result < operand1;
            overflow_out = (((operand1 ^ result) & (operand2 ^ result)) & 0x80000000u) != 0u;
            break;
        case 0x5u: { // ADCS
            const AddResult add = AddWithCarry(operand1, operand2, (cpu_.cpsr & (1u << 29)) != 0u);
            result = add.value; carry_out = add.carry; overflow_out = add.overflow;
            break;
        }
        case 0x6u: { // SBCS
            const AddResult add = AddWithCarry(operand1, ~operand2, (cpu_.cpsr & (1u << 29)) != 0u);
            result = add.value; carry_out = add.carry; overflow_out = add.overflow;
            break;
        }
        case 0x7u: { // RSCS
            const AddResult add = AddWithCarry(operand2, ~operand1, (cpu_.cpsr & (1u << 29)) != 0u);
            result = add.value; carry_out = add.carry; overflow_out = add.overflow;
            break;
        }
        case 0x8u: result = operand1 & operand2; write_result = false; use_logic_flags = true; break;
        case 0x9u: result = operand1 ^ operand2; write_result = false; use_logic_flags = true; break;
        case 0xAu: // CMP
            result = operand1 - operand2;
            write_result = false;
            carry_out = operand1 >= operand2;
            overflow_out = (((operand1 ^ operand2) & (operand1 ^ result)) & 0x80000000u) != 0u;
            break;
        case 0xBu: // CMN
            result = operand1 + operand2;
            write_result = false;
            carry_out = result < operand1;
            overflow_out = (((operand1 ^ result) & (operand2 ^ result)) & 0x80000000u) != 0u;
            break;
        case 0xCu: result = operand1 | operand2; use_logic_flags = true; break;
        case 0xEu: result = operand1 & ~operand2; use_logic_flags = true; break;
        default: return false;
        }
    }

    if (rd != 15u) {
        if (use_logic_flags) {
            SetNZCFlags(result, shifter_carry);
        } else {
            SetNZCVFlags(result, carry_out, overflow_out);
        }
        if (write_result) {
            cpu_.r[rd] = result;
        }
        cpu_.r[15] = next_pc;
        return true;
    }

    if (ModeHasSpsr(CurrentMode())) {
        const uint32_t old_pc = cpu_.r[15];
        const uint32_t mode_before_restore = CurrentMode();
        const uint32_t spsr = ReadCurrentSpsr();
        const uint32_t exception_lr = cpu_.r[14];
        WriteCpsr(spsr);
        if (write_result) {
            JumpTo((spsr & kCpsrThumbBit) != 0u ? (result & ~1u) : (result & ~3u));
            RecordPcFlowEvent("ARM.DP.PC", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
#ifndef NDEBUG
            if (mode_before_restore == kCpuModeIrq) {
                ReportFirstIrqReturn(trace_frame_, old_pc, instruction, cpu_.r[15], spsr, exception_lr);
            }
#endif
        } else {
            cpu_.r[15] = next_pc;
        }
        return true;
    }

    if (write_result) {
        const uint32_t old_pc = cpu_.r[15];
        JumpTo(result & ~3u);
        RecordPcFlowEvent("ARM.DP.PC", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
        return true;
    }
    cpu_.r[15] = next_pc;
    return true;
}


bool ArmCpu::ExecuteArmDpRegShiftImmNoFlags(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc) {
    const uint32_t rm = instruction & 0xFu;
    uint32_t operand2 = ReadArmRegister(rm, fetch_pc);
    if ((instruction & 0x00000FF0u) != 0u) {
        const uint32_t shift_type = (instruction >> 5u) & 0x3u;
        const uint32_t imm5 = (instruction >> 7u) & 0x1Fu;
        switch (shift_type) {
        case 0x0u: operand2 <<= imm5; break;
        case 0x1u: operand2 = imm5 == 0u ? 0u : (operand2 >> imm5); break;
        case 0x2u: operand2 = imm5 == 0u
            ? ((operand2 & 0x80000000u) != 0u ? 0xFFFFFFFFu : 0u)
            : static_cast<uint32_t>(static_cast<int32_t>(operand2) >> imm5);
            break;
        default: operand2 = imm5 == 0u
            ? (((cpu_.cpsr & (1u << 29)) != 0u ? 0x80000000u : 0u) | (operand2 >> 1u))
            : Ror(operand2, imm5);
            break;
        }
    }

    const uint32_t opcode = (instruction >> 21u) & 0xFu;
    const uint32_t rd = (instruction >> 12u) & 0xFu;
    uint32_t result = 0u;
    if (opcode == 0xDu) {
        result = operand2;
    } else if (opcode == 0xFu) {
        result = ~operand2;
    } else {
        const uint32_t rn = (instruction >> 16u) & 0xFu;
        const uint32_t operand1 = ReadArmRegister(rn, fetch_pc);
        switch (opcode) {
        case 0x0u: result = operand1 & operand2; break;
        case 0x1u: result = operand1 ^ operand2; break;
        case 0x2u: result = operand1 - operand2; break;
        case 0x3u: result = operand2 - operand1; break;
        case 0x4u: result = operand1 + operand2; break;
        case 0x5u: result = operand1 + operand2 + ((cpu_.cpsr >> 29u) & 1u); break;
        case 0x6u: result = operand1 + ~operand2 + ((cpu_.cpsr >> 29u) & 1u); break;
        case 0x7u: result = operand2 + ~operand1 + ((cpu_.cpsr >> 29u) & 1u); break;
        case 0xCu: result = operand1 | operand2; break;
        case 0xEu: result = operand1 & ~operand2; break;
        default:
            cpu_.r[15] = next_pc;
            return true;
        }
    }

    if (rd == 15u) {
        const uint32_t old_pc = cpu_.r[15];
        JumpTo(result & ~3u);
        RecordPcFlowEvent("ARM.DP.PC", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
        return true;
    }
    cpu_.r[rd] = result;
    cpu_.r[15] = next_pc;
    return true;
}


bool ArmCpu::ExecuteArmDpRegShiftImmFlags(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc) {
    const uint32_t rm = instruction & 0xFu;
    uint32_t operand2 = ReadArmRegister(rm, fetch_pc);
    bool shifter_carry = (cpu_.cpsr & (1u << 29)) != 0u;
    if ((instruction & 0x00000FF0u) != 0u) {
        const uint32_t shift_type = (instruction >> 5u) & 0x3u;
        const uint32_t imm5 = (instruction >> 7u) & 0x1Fu;
        switch (shift_type) {
        case 0x0u: // LSL (imm5 != 0 here)
            shifter_carry = ((operand2 >> (32u - imm5)) & 1u) != 0u;
            operand2 <<= imm5;
            break;
        case 0x1u: // LSR
            if (imm5 == 0u) {
                shifter_carry = (operand2 >> 31u) != 0u;
                operand2 = 0u;
            } else {
                shifter_carry = ((operand2 >> (imm5 - 1u)) & 1u) != 0u;
                operand2 >>= imm5;
            }
            break;
        case 0x2u: // ASR
            if (imm5 == 0u) {
                shifter_carry = (operand2 >> 31u) != 0u;
                operand2 = shifter_carry ? 0xFFFFFFFFu : 0u;
            } else {
                shifter_carry = ((operand2 >> (imm5 - 1u)) & 1u) != 0u;
                operand2 = static_cast<uint32_t>(static_cast<int32_t>(operand2) >> imm5);
            }
            break;
        default: // ROR / RRX
            if (imm5 == 0u) {
                const bool old_c = shifter_carry;
                shifter_carry = (operand2 & 1u) != 0u;
                operand2 = (old_c ? 0x80000000u : 0u) | (operand2 >> 1u);
            } else {
                operand2 = Ror(operand2, imm5);
                shifter_carry = (operand2 >> 31u) != 0u;
            }
            break;
        }
    }

    const uint32_t opcode = (instruction >> 21u) & 0xFu;
    const uint32_t rd = (instruction >> 12u) & 0xFu;
    uint32_t result = 0u;
    bool write_result = true;
    bool use_logic_flags = false;
    bool carry_out = false;
    bool overflow_out = false;

    if (opcode == 0xDu) {
        result = operand2;
        use_logic_flags = true;
    } else if (opcode == 0xFu) {
        result = ~operand2;
        use_logic_flags = true;
    } else {
        const uint32_t rn = (instruction >> 16u) & 0xFu;
        const uint32_t operand1 = ReadArmRegister(rn, fetch_pc);
        switch (opcode) {
        case 0x0u: result = operand1 & operand2; use_logic_flags = true; break;
        case 0x1u: result = operand1 ^ operand2; use_logic_flags = true; break;
        case 0x2u:
            result = operand1 - operand2;
            carry_out = operand1 >= operand2;
            overflow_out = (((operand1 ^ operand2) & (operand1 ^ result)) & 0x80000000u) != 0u;
            break;
        case 0x3u:
            result = operand2 - operand1;
            carry_out = operand2 >= operand1;
            overflow_out = (((operand2 ^ operand1) & (operand2 ^ result)) & 0x80000000u) != 0u;
            break;
        case 0x4u:
            result = operand1 + operand2;
            carry_out = result < operand1;
            overflow_out = (((operand1 ^ result) & (operand2 ^ result)) & 0x80000000u) != 0u;
            break;
        case 0x5u: {
            const AddResult add = AddWithCarry(operand1, operand2, (cpu_.cpsr & (1u << 29)) != 0u);
            result = add.value; carry_out = add.carry; overflow_out = add.overflow;
            break;
        }
        case 0x6u: {
            const AddResult add = AddWithCarry(operand1, ~operand2, (cpu_.cpsr & (1u << 29)) != 0u);
            result = add.value; carry_out = add.carry; overflow_out = add.overflow;
            break;
        }
        case 0x7u: {
            const AddResult add = AddWithCarry(operand2, ~operand1, (cpu_.cpsr & (1u << 29)) != 0u);
            result = add.value; carry_out = add.carry; overflow_out = add.overflow;
            break;
        }
        case 0x8u: result = operand1 & operand2; write_result = false; use_logic_flags = true; break;
        case 0x9u: result = operand1 ^ operand2; write_result = false; use_logic_flags = true; break;
        case 0xAu:
            result = operand1 - operand2;
            write_result = false;
            carry_out = operand1 >= operand2;
            overflow_out = (((operand1 ^ operand2) & (operand1 ^ result)) & 0x80000000u) != 0u;
            break;
        case 0xBu:
            result = operand1 + operand2;
            write_result = false;
            carry_out = result < operand1;
            overflow_out = (((operand1 ^ result) & (operand2 ^ result)) & 0x80000000u) != 0u;
            break;
        case 0xCu: result = operand1 | operand2; use_logic_flags = true; break;
        case 0xEu: result = operand1 & ~operand2; use_logic_flags = true; break;
        default: return false;
        }
    }

    if (rd != 15u) {
        if (use_logic_flags) {
            SetNZCFlags(result, shifter_carry);
        } else {
            SetNZCVFlags(result, carry_out, overflow_out);
        }
        if (write_result) {
            cpu_.r[rd] = result;
        }
        cpu_.r[15] = next_pc;
        return true;
    }

    if (ModeHasSpsr(CurrentMode())) {
        const uint32_t old_pc = cpu_.r[15];
        const uint32_t mode_before_restore = CurrentMode();
        const uint32_t spsr = ReadCurrentSpsr();
        const uint32_t exception_lr = cpu_.r[14];
        WriteCpsr(spsr);
        if (write_result) {
            JumpTo((spsr & kCpsrThumbBit) != 0u ? (result & ~1u) : (result & ~3u));
            RecordPcFlowEvent("ARM.DP.PC", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
#ifndef NDEBUG
            if (mode_before_restore == kCpuModeIrq) {
                ReportFirstIrqReturn(trace_frame_, old_pc, instruction, cpu_.r[15], spsr, exception_lr);
            }
#endif
        } else {
            cpu_.r[15] = next_pc;
        }
        return true;
    }

    if (write_result) {
        const uint32_t old_pc = cpu_.r[15];
        JumpTo(result & ~3u);
        RecordPcFlowEvent("ARM.DP.PC", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
        return true;
    }
    cpu_.r[15] = next_pc;
    return true;
}


bool ArmCpu::ExecuteArmDataProcessing(
    uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc) {
    const uint32_t opcode = (instruction >> 21) & 0xFu;
    const bool set_flags = (instruction & (1u << 20)) != 0;
    const uint32_t rn = (instruction >> 16) & 0xFu;
    const uint32_t rd = (instruction >> 12) & 0xFu;

    const bool reg_shift = (instruction & 0x02000010u) == 0x00000010u;
    const uint32_t operand_pc = reg_shift ? (fetch_pc + 4u) : fetch_pc;

    uint32_t operand2 = 0;
    bool shifter_carry = (cpu_.cpsr & (1u << 29)) != 0;
    if (!DecodeArmOperand2(instruction, operand_pc, operand2, shifter_carry)) {
        return false;
    }

    const uint32_t operand1 = ReadArmRegister(rn, operand_pc);
    if (reg_shift) {
        bus_.AddInternal(1u); // shift by register: +1I
    }

    uint32_t result = 0;
    bool write_result = true;
    bool use_logic_flags = false;
    bool carry_out = false;
    bool overflow_out = false;

    switch (opcode) {
    case 0x0: // AND
        result = operand1 & operand2;
        use_logic_flags = true;
        break;
    case 0x1: // EOR
        result = operand1 ^ operand2;
        use_logic_flags = true;
        break;
    case 0x2: { // SUB
        const AddResult add = AddWithCarry(operand1, ~operand2, true);
        result = add.value;
        carry_out = add.carry;
        overflow_out = add.overflow;
        break;
    }
    case 0x3: { // RSB
        const AddResult add = AddWithCarry(operand2, ~operand1, true);
        result = add.value;
        carry_out = add.carry;
        overflow_out = add.overflow;
        break;
    }
    case 0x4: { // ADD
        const AddResult add = AddWithCarry(operand1, operand2, false);
        result = add.value;
        carry_out = add.carry;
        overflow_out = add.overflow;
        break;
    }
    case 0x5: { // ADC
        const bool carry_in = (cpu_.cpsr & (1u << 29)) != 0;
        const AddResult add = AddWithCarry(operand1, operand2, carry_in);
        result = add.value;
        carry_out = add.carry;
        overflow_out = add.overflow;
        break;
    }
    case 0x6: { // SBC
        const bool carry_in = (cpu_.cpsr & (1u << 29)) != 0;
        const AddResult add = AddWithCarry(operand1, ~operand2, carry_in);
        result = add.value;
        carry_out = add.carry;
        overflow_out = add.overflow;
        break;
    }
    case 0x7: { // RSC
        const bool carry_in = (cpu_.cpsr & (1u << 29)) != 0;
        const AddResult add = AddWithCarry(operand2, ~operand1, carry_in);
        result = add.value;
        carry_out = add.carry;
        overflow_out = add.overflow;
        break;
    }
    case 0x8: // TST
        result = operand1 & operand2;
        write_result = false;
        use_logic_flags = true;
        break;
    case 0x9: // TEQ
        result = operand1 ^ operand2;
        write_result = false;
        use_logic_flags = true;
        break;
    case 0xA: { // CMP
        const AddResult add = AddWithCarry(operand1, ~operand2, true);
        result = add.value;
        write_result = false;
        carry_out = add.carry;
        overflow_out = add.overflow;
        break;
    }
    case 0xB: { // CMN
        const AddResult add = AddWithCarry(operand1, operand2, false);
        result = add.value;
        write_result = false;
        carry_out = add.carry;
        overflow_out = add.overflow;
        break;
    }
    case 0xC: // ORR
        result = operand1 | operand2;
        use_logic_flags = true;
        break;
    case 0xD: // MOV
        result = operand2;
        use_logic_flags = true;
        break;
    case 0xE: // BIC
        result = operand1 & ~operand2;
        use_logic_flags = true;
        break;
    case 0xF: // MVN
        result = ~operand2;
        use_logic_flags = true;
        break;
    default:
        return false;
    }

    if (set_flags && rd != 15u) {
        if (use_logic_flags) {
            SetNZCFlags(result, shifter_carry);
        } else {
            SetNZCVFlags(result, carry_out, overflow_out);
        }
    }

    if (rd == 15u && set_flags && ModeHasSpsr(CurrentMode())) {
        const uint32_t old_pc = cpu_.r[15];
        const uint32_t mode_before_restore = CurrentMode();
        const uint32_t spsr = ReadCurrentSpsr();
        const uint32_t exception_lr = cpu_.r[14];
        WriteCpsr(spsr);
        if (write_result) {
            JumpTo((spsr & kCpsrThumbBit) != 0u
                ? (result & ~1u)
                : (result & ~3u));
            RecordPcFlowEvent("ARM.DP.PC", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
#ifndef NDEBUG
            if (mode_before_restore == kCpuModeIrq) {
                ReportFirstIrqReturn(trace_frame_, old_pc, instruction, cpu_.r[15], spsr, exception_lr);
            }
#endif
        } else {
            cpu_.r[15] = next_pc;
        }
        return true;
    }

    if (write_result) {
        const uint32_t old_pc = cpu_.r[15];
        WriteArmRegister(rd, result);
        if (rd == 15u) {
            RecordPcFlowEvent("ARM.DP.PC", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
            return true;
        }
    }

    cpu_.r[15] = next_pc;
    return true;
}


bool ArmCpu::ExecuteArmPsrTransfer(
    uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc) {
    const bool is_mrs = (instruction & 0x0FBF0FFFu) == 0x010F0000u;
    if (is_mrs) {
        const bool use_spsr = (instruction & (1u << 22)) != 0u;
        const uint32_t rd = (instruction >> 12u) & 0xFu;
        if (use_spsr) {
            if (!ModeHasSpsr(CurrentMode())) {
                WriteArmRegister(rd, cpu_.cpsr);
                cpu_.r[15] = next_pc;
                return true;
            }
            WriteArmRegister(rd, ReadCurrentSpsr());
        } else {
            WriteArmRegister(rd, cpu_.cpsr);
        }
        cpu_.r[15] = next_pc;
        return true;
    }

    const bool is_msr_reg = (instruction & 0x0FB0FFF0u) == 0x0120F000u;
    const bool is_msr_imm = (instruction & 0x0FB0F000u) == 0x0320F000u;
    if (!is_msr_reg && !is_msr_imm) {
        return false;
    }

    const bool use_spsr = (instruction & (1u << 22)) != 0u;
    uint32_t value = 0u;
    if (is_msr_reg) {
        const uint32_t rm = instruction & 0xFu;
        value = ReadArmRegister(rm, fetch_pc);
    } else {
        const uint32_t imm8 = instruction & 0xFFu;
        const uint32_t rotate = ((instruction >> 8u) & 0xFu) * 2u;
        value = Ror(imm8, rotate);
    }

    const uint32_t field_mask = (instruction >> 16u) & 0xFu;
    uint32_t byte_mask = 0u;
    if ((field_mask & 0x8u) != 0u) {
        byte_mask |= 0xFF000000u;
    }
    if ((field_mask & 0x4u) != 0u) {
        byte_mask |= 0x00FF0000u;
    }
    if ((field_mask & 0x2u) != 0u) {
        byte_mask |= 0x0000FF00u;
    }
    if ((field_mask & 0x1u) != 0u) {
        byte_mask |= 0x000000FFu;
    }

    if (!CurrentModeIsPrivileged()) {
        byte_mask &= 0xFFFFFF00u;
    }

    if (use_spsr) {
        if (!ModeHasSpsr(CurrentMode())) {
            cpu_.r[15] = next_pc;
            return true;
        }
        const uint32_t merged_spsr = (ReadCurrentSpsr() & ~byte_mask) | (value & byte_mask);
        if (!WriteCurrentSpsr(merged_spsr)) {
            return false;
        }
        cpu_.r[15] = next_pc;
        return true;
    }

    const uint32_t merged_cpsr = (cpu_.cpsr & ~byte_mask) | (value & byte_mask);
    WriteCpsr(merged_cpsr);
    cpu_.r[15] = next_pc;
    return true;
}


bool ArmCpu::ExecuteArmSingleDataTransferImm(
    uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc) {
    const bool pre_index = (instruction & (1u << 24)) != 0u;
    const bool add_offset = (instruction & (1u << 23)) != 0u;
    const bool byte_transfer = (instruction & (1u << 22)) != 0u;
    const bool write_back = (instruction & (1u << 21)) != 0u;
    const bool load = (instruction & (1u << 20)) != 0u;
    const uint32_t rn = (instruction >> 16u) & 0xFu;
    const uint32_t rd = (instruction >> 12u) & 0xFu;
    const uint32_t offset = instruction & 0xFFFu;

    const uint32_t base = ReadArmRegister(rn, fetch_pc);
    const uint32_t updated_base = add_offset ? (base + offset) : (base - offset);
    const uint32_t address = pre_index ? updated_base : base;

    if (load) {
        uint32_t value = 0u;
        if (byte_transfer) {
            value = bus_.Read8(address);
        } else if ((address & 3u) == 0u) {
            value = bus_.Read32(address);
        } else {
            value = Ror(bus_.Read32Unaligned(address), (address & 3u) * 8u);
        }

        if (rd == 15u) {
            const uint32_t old_pc = cpu_.r[15];
            LoadPcInterworking(value);
            RecordPcFlowEvent("ARM.LDR.PC", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
            if ((!pre_index || write_back) && rn != 15u) {
                cpu_.r[rn] = updated_base;
            }
            return true;
        }
        cpu_.r[rd] = value;
    } else {
        const uint32_t value = ReadArmRegister(rd, fetch_pc + 4u);
        if (byte_transfer) {
            bus_.Write8(address, static_cast<uint8_t>(value));
        } else if ((address & 3u) == 0u) {
            bus_.Write32(address, value);
        } else {
            bus_.Write32Unaligned(address, value);
        }
    }

    if ((!pre_index || write_back) && !(load && rd == rn)) {
        WriteArmRegister(rn, updated_base);
    }

    cpu_.r[15] = next_pc;
    return true;
}


bool ArmCpu::ExecuteArmSingleDataTransfer(
    uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc) {
    const bool immediate_offset = (instruction & (1u << 25)) == 0;
    const bool pre_index = (instruction & (1u << 24)) != 0;
    const bool add_offset = (instruction & (1u << 23)) != 0;
    const bool byte_transfer = (instruction & (1u << 22)) != 0;
    const bool write_back = (instruction & (1u << 21)) != 0;
    const bool load = (instruction & (1u << 20)) != 0;
    const uint32_t rn = (instruction >> 16) & 0xFu;
    const uint32_t rd = (instruction >> 12) & 0xFu;

    uint32_t offset = 0;
    if (immediate_offset) {
        offset = instruction & 0xFFFu;
    } else {
        bool discard_carry = false;
        offset = DecodeShiftedRegister(instruction, fetch_pc, discard_carry);
    }

    const uint32_t base = ReadArmRegister(rn, fetch_pc);
    const uint32_t updated_base = add_offset ? (base + offset) : (base - offset);
    const uint32_t address = pre_index ? updated_base : base;

    if (load) {
        uint32_t value = 0;
        if (byte_transfer) {
            value = bus_.Read8(address);
        } else if ((address & 3u) == 0u) {
            value = bus_.Read32(address);
        } else {
            value = Ror(bus_.Read32Unaligned(address), (address & 3u) * 8u); // Misaligned LDR rotates.
        }

        const uint32_t old_pc = cpu_.r[15];
        if (rd == 15u) {
            LoadPcInterworking(value);
            RecordPcFlowEvent("ARM.LDR.PC", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
            if ((!pre_index || write_back) && rn != 15u) {
                WriteArmRegister(rn, updated_base);
            }
            return true;
        }
        cpu_.r[rd] = value;
    } else {
        uint32_t value = ReadArmRegister(rd, fetch_pc + 4u);
        if (byte_transfer) {
            bus_.Write8(address, static_cast<uint8_t>(value & 0xFFu));
        } else if ((address & 3u) == 0u) {
            bus_.Write32(address, value);
        } else {
            bus_.Write32Unaligned(address, value);
        }
    }

    if ((!pre_index || write_back) && !(load && rd == rn)) {
        WriteArmRegister(rn, updated_base);
    }

    cpu_.r[15] = next_pc;
    return true;
}


bool ArmCpu::ExecuteArmHalfwordTransfer(
    uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc) {
    const bool pre_index = (instruction & (1u << 24)) != 0u;
    const bool add_offset = (instruction & (1u << 23)) != 0u;
    const bool immediate_offset = (instruction & (1u << 22)) != 0u;
    const bool write_back = (instruction & (1u << 21)) != 0u;
    const bool load = (instruction & (1u << 20)) != 0u;
    const uint32_t rn = (instruction >> 16) & 0xFu;
    const uint32_t rd = (instruction >> 12) & 0xFu;
    const uint32_t op = (instruction >> 5) & 0x3u; // 01=H,10=SB,11=SH

    uint32_t offset = 0u;
    if (immediate_offset) {
        offset = ((instruction >> 8u) & 0xFu) << 4u;
        offset |= (instruction & 0xFu);
    } else {
        const uint32_t rm = instruction & 0xFu;
        offset = ReadArmRegister(rm, fetch_pc);
    }

    const uint32_t base = ReadArmRegister(rn, fetch_pc);
    uint32_t address = base;
    uint32_t updated_base = base;

    if (pre_index) {
        address = add_offset ? (base + offset) : (base - offset);
        updated_base = address;
    } else {
        updated_base = add_offset ? (base + offset) : (base - offset);
    }

    if (!load && v5_ && op >= 0x2u) {
        // LDRD (op 2) / STRD (op 3) use an even Rd and its successor.
        if ((rd & 1u) != 0u) {
            return false;
        }
        if (op == 0x2u) {
            WriteArmRegister(rd, bus_.Read32(address & ~3u));
            WriteArmRegister(rd + 1u, bus_.Read32((address + 4u) & ~3u));
        } else {
            bus_.Write32(address & ~3u, ReadArmRegister(rd, fetch_pc));
            bus_.Write32((address + 4u) & ~3u, ReadArmRegister(rd + 1u, fetch_pc));
        }
    } else if (!load) {
        if (op != 0x1u) {
            return false;
        }
        const uint16_t value = static_cast<uint16_t>(ReadArmRegister(rd, fetch_pc + 4u) & 0xFFFFu);
        bus_.Write16Unaligned(address, value);
    } else {
        uint32_t value = 0u;
        switch (op) {
        case 0x1u: // LDRH
            value = bus_.Read16Unaligned(address);
            if (!v5_ && (address & 1u) != 0u) {
                value = Ror(value, 8u);
            }
            break;
        case 0x2u: { // LDRSB
            const int8_t signed_byte = static_cast<int8_t>(bus_.Read8(address));
            value = static_cast<uint32_t>(static_cast<int32_t>(signed_byte));
            break;
        }
        case 0x3u: { // LDRSH
            const uint16_t raw = bus_.Read16Unaligned(address);
            const int32_t signed_val = (!v5_ && (address & 1u) != 0u)
                ? static_cast<int32_t>(static_cast<int8_t>(raw >> 8u))
                : static_cast<int32_t>(static_cast<int16_t>(raw));
            value = static_cast<uint32_t>(signed_val);
            break;
        }
        default:
            return false;
        }
        const uint32_t old_pc = cpu_.r[15];
        WriteArmRegister(rd, value);
        if (rd == 15u) {
            RecordPcFlowEvent("ARM.LDRH.PC", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
            if ((!pre_index || write_back) && rn != 15u) {
                WriteArmRegister(rn, updated_base);
            }
            return true;
        }
    }

    if ((!pre_index || write_back) && !(load && rd == rn)) {
        WriteArmRegister(rn, updated_base);
    }
    cpu_.r[15] = next_pc;
    return true;
}


// How the ARM7TDMI multiplies was worked out by zaydlang ("The ARM7TDMI's Multiplication Algorithm",
// https://bmchtech.github.io/post/multiply/), from ARM's patents and tests on consoles; the code is our own.
// Eight bits of the multiplier a cycle become four Booth digits (-2 to 2). Each adds its multiple of the multiplicand to a
// number kept as two, sums and carries, so that nothing has to ripple. The flag is the top bit of the carries.
bool ArmCpu::MultiplyCarry(uint32_t multiplicand, uint32_t multiplier, uint64_t accumulate, bool is_signed, bool is_long) noexcept {
    constexpr uint64_t kRow = (1ull << 33u) - 1u; // a row of adders is 33 bits wide
    const uint64_t m = is_signed ? static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(multiplicand))) : multiplicand;
    int64_t digits = is_signed ? static_cast<int64_t>(static_cast<int32_t>(multiplier)) : static_cast<int64_t>(multiplier);
    const uint64_t negated = (digits & 1) != 0 ? ~m : 0u; // bit 0 counts as -1 here, and as 2 in the first digit
    uint64_t sums = (accumulate >> 1u) & kRow;
    uint64_t carries = (negated >> 1u) & kRow;
    uint64_t rest = accumulate >> 34u; // comes in from above, two bits a row
    uint64_t done = negated & 1u;      // the carries that no later row can change
    uint32_t position = 1u;
    do {
        for (uint32_t row = 0u; row < 4u; ++row, digits >>= 2u) {
            const uint32_t digit = static_cast<uint32_t>(digits) & 7u;
            const uint64_t size = digit == 0u || digit == 7u ? 0u : digit == 3u || digit == 4u ? m << 1u : m;
            const bool minus = digit >= 4u && digit != 7u;
            const uint64_t addend = minus ? ~size : size;
            const uint64_t sum = sums ^ carries ^ (addend & kRow);
            const uint64_t carry = (((sums & carries) | (carries & addend) | (sums & addend)) << 1u) | (minus ? 1u : 0u);
            done |= (carry & 3u) << position;
            position += 2u;
            // Signs are not extended: these bits make up for it.
            sums = ((sum >> 2u) + (((rest & 1u) + ((~carries >> 32u) & 1u) + ((~addend >> 33u) & 1u)) << 31u)) & kRow;
            carries = (carry >> 2u) | (((~rest >> 1u) & 1u) << 32u);
            rest >>= 2u;
        }
    } while (position < 33u && digits != 0 && digits != -1);
    done |= carries << position;
    return ((done >> (is_long && position == 33u ? 63u : 31u)) & 1u) != 0u;
}


bool ArmCpu::ExecuteArmMultiply(
    uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc) {
    const bool accumulate = (instruction & (1u << 21)) != 0u;
    const bool set_flags = (instruction & (1u << 20)) != 0u;

    const uint32_t rd = (instruction >> 16) & 0xFu;
    const uint32_t rn = (instruction >> 12) & 0xFu;
    const uint32_t rs = (instruction >> 8) & 0xFu;
    const uint32_t rm = instruction & 0xFu;

    if (rd == 15u) {
        return false;
    }

    const uint32_t lhs = ReadArmRegister(rm, fetch_pc);
    const uint32_t rhs = ReadArmRegister(rs, fetch_pc);
    uint32_t result = lhs * rhs;
    bus_.AddInternal(MultiplyCycles(rhs) + (accumulate ? 1u : 0u)); // MUL 1S+mI, MLA 1S+(m+1)I

    const uint32_t addend = accumulate ? ReadArmRegister(rn, fetch_pc) : 0u;
    result += addend;

    cpu_.r[rd] = result;
    if (set_flags) {
        SetNZFlags(result);
        if (!v5_) {
            SetCFlag(MultiplyCarry(lhs, rhs, addend, true, false));
        }
    }

    cpu_.r[15] = next_pc;
    return true;
}


bool ArmCpu::ExecuteArmMultiplyLong(
    uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc) {
    const bool signed_multiply = (instruction & (1u << 22)) != 0u;
    const bool accumulate = (instruction & (1u << 21)) != 0u;
    const bool set_flags = (instruction & (1u << 20)) != 0u;

    const uint32_t rd_hi = (instruction >> 16) & 0xFu;
    const uint32_t rd_lo = (instruction >> 12) & 0xFu;
    const uint32_t rs = (instruction >> 8) & 0xFu;
    const uint32_t rm = instruction & 0xFu;

    if (rd_hi == 15u || rd_lo == 15u || rd_hi == rd_lo) {
        return false;
    }
    const uint32_t rhs_raw = ReadArmRegister(rs, fetch_pc);
    bus_.AddInternal(MultiplyCycles(rhs_raw, signed_multiply) + (accumulate ? 2u : 1u)); // MULL (m+1)I, MLAL (m+2)I

    const uint32_t lhs_raw = ReadArmRegister(rm, fetch_pc);
    uint64_t wide_result = 0;
    if (signed_multiply) {
        const int64_t lhs = static_cast<int64_t>(static_cast<int32_t>(lhs_raw));
        const int64_t rhs = static_cast<int64_t>(static_cast<int32_t>(rhs_raw));
        wide_result = static_cast<uint64_t>(lhs * rhs);
    } else {
        wide_result = static_cast<uint64_t>(lhs_raw) * static_cast<uint64_t>(rhs_raw);
    }

    const uint64_t addend = accumulate ? (static_cast<uint64_t>(cpu_.r[rd_hi]) << 32u) | static_cast<uint64_t>(cpu_.r[rd_lo]) : 0u;
    wide_result += addend;

    cpu_.r[rd_lo] = static_cast<uint32_t>(wide_result);
    cpu_.r[rd_hi] = static_cast<uint32_t>(wide_result >> 32u);

    if (set_flags) {
        cpu_.cpsr = (cpu_.cpsr & 0x3FFFFFFFu) |
            ((wide_result & (1ull << 63u)) ? (1u << 31) : 0u) |
            (wide_result == 0u ? (1u << 30) : 0u);
        if (!v5_) {
            SetCFlag(MultiplyCarry(lhs_raw, rhs_raw, addend, signed_multiply, true));
        }
    }

    cpu_.r[15] = next_pc;
    return true;
}


bool ArmCpu::ExecuteArmBlockDataTransfer(
    uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc) {
    const bool pre_index = (instruction & (1u << 24)) != 0u;
    const bool add_offset = (instruction & (1u << 23)) != 0u;
    const bool psr_and_force_user = (instruction & (1u << 22)) != 0u;
    const bool write_back = (instruction & (1u << 21)) != 0u;
    const bool load = (instruction & (1u << 20)) != 0u;
    const uint32_t rn = (instruction >> 16) & 0xFu;
    const uint32_t reg_list = instruction & 0xFFFFu;
    const bool force_user_registers = psr_and_force_user &&
        CurrentModeIsPrivileged() && (reg_list & (1u << 15u)) == 0u;

    const uint32_t base = ReadArmRegister(rn, fetch_pc);
    if (reg_list == 0u) {
        // GBATEK: empty Rlist transfers R15 on ARMv4 only, and adjusts Rb by +/-40h on ARMv4-v5.
        const uint32_t updated_base = add_offset ? (base + 0x40u) : (base - 0x40u);
        const uint32_t transfer_address = add_offset
            ? (pre_index ? (base + 4u) : base)
            : (pre_index ? updated_base : (updated_base + 4u));
        bool loaded_pc = false;
        uint32_t loaded_pc_value = 0u;
        const uint32_t old_pc = cpu_.r[15];
        if (!v5_) {
            if (load) {
                loaded_pc = true;
                loaded_pc_value = bus_.Read32(transfer_address & ~3u);
            } else {
                bus_.Write32(transfer_address & ~3u, fetch_pc + 4u);
            }
        }
        if (write_back) {
            WriteArmRegister(rn, updated_base);
        }
        if (loaded_pc) {
            if (psr_and_force_user && ModeHasSpsr(CurrentMode())) {
                const uint32_t restored_cpsr = ReadCurrentSpsr();
                const uint32_t restored_pc = (restored_cpsr & kCpsrThumbBit) != 0u
                    ? (loaded_pc_value & ~1u)
                    : (loaded_pc_value & ~3u);
                WriteCpsr(restored_cpsr);
                JumpTo(restored_pc);
            } else {
                LoadPcInterworking(loaded_pc_value);
            }
            RecordPcFlowEvent("ARM.LDM.PC", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
        } else {
            cpu_.r[15] = next_pc;
        }
        return true;
    }

    const uint32_t reg_count = PopCount16(reg_list);
    uint32_t start_address = base;
    uint32_t updated_base = base;

    if (add_offset) {
        start_address = pre_index ? (base + 4u) : base;
        updated_base = base + (4u * reg_count);
    } else {
        start_address = pre_index ? (base - (4u * reg_count)) : (base - (4u * (reg_count - 1u)));
        updated_base = base - (4u * reg_count);
    }

    const uint32_t aligned_start = start_address & ~3u;
    const uint32_t page_offset = aligned_start & FastMemory::kPageMask;
    bool loaded_pc = false;
    uint32_t loaded_pc_value = 0u;
    const uint32_t old_pc = cpu_.r[15];

    const bool can_fast_page = !force_user_registers && bus_.HasAccessTable() &&
        (page_offset + reg_count * 4u <= FastMemory::kPageSize);
    bool fast_done = false;

    if (can_fast_page) {
        if (load) {
            if (const uint8_t* page = bus_.FastReadPage(aligned_start)) {
                bus_.ChargeBlockRead(aligned_start, reg_count);
                const uint8_t* ptr = page + page_offset;
                uint32_t mask = reg_list & 0x7FFFu;
                while (mask != 0u) {
                    const uint32_t reg = Ctz32(mask);
                    mask &= mask - 1u;
                    std::memcpy(&cpu_.r[reg], ptr, 4u);
                    ptr += 4u;
                }
                if ((reg_list & 0x8000u) != 0u) {
                    loaded_pc = true;
                    std::memcpy(&loaded_pc_value, ptr, 4u);
                }
                fast_done = true;
            }
        } else {
            const bool v4_base_quirk = !v5_ && write_back &&
                ((reg_list & (1u << rn)) != 0u) && ((reg_list & ((1u << rn) - 1u)) != 0u);
            if (!v4_base_quirk) {
                if (uint8_t* page = bus_.FastWritePage(aligned_start)) {
                    bus_.ChargeBlockWrite(aligned_start, reg_count);
                    uint8_t* ptr = page + page_offset;
                    uint32_t mask = reg_list & 0x7FFFu;
                    while (mask != 0u) {
                        const uint32_t reg = Ctz32(mask);
                        mask &= mask - 1u;
                        std::memcpy(ptr, &cpu_.r[reg], 4u);
                        ptr += 4u;
                    }
                    if ((reg_list & 0x8000u) != 0u) {
                        const uint32_t pc_val = fetch_pc + 4u;
                        std::memcpy(ptr, &pc_val, 4u);
                    }
                    fast_done = true;
                }
            }
        }
    }

    if (!fast_done) {
        uint32_t address = start_address; // its low bits reach a GBA cartridge's 8-bit save memory
        uint32_t mask = reg_list;
        while (mask != 0u) {
            const uint32_t reg = Ctz32(mask);
            mask &= mask - 1u;
            if (load) {
                const uint32_t value = bus_.Read32Unaligned(address);
                if (reg == 15u) {
                    loaded_pc = true;
                    loaded_pc_value = value;
                } else if (force_user_registers) {
                    WriteArmUserRegister(reg, value);
                } else {
                    cpu_.r[reg] = value;
                }
            } else {
                uint32_t value = force_user_registers
                    ? ReadArmUserRegister(reg, fetch_pc + 4u)
                    : ReadArmRegister(reg, fetch_pc + 4u);
                // ARMv4 stores the written-back base unless the base is the first listed register.
                if (!v5_ && write_back && reg == rn && (reg_list & ((1u << rn) - 1u)) != 0u) {
                    value = updated_base;
                }
                bus_.Write32Unaligned(address, value);
            }
            address += 4u;
        }
    }

    // A loaded base register wins over writeback on ARMv4. ARMv5 still writes back
    // when the base is the only register or not the last one in the list.
    const bool base_loaded = load && (reg_list & (1u << rn)) != 0u;
    const bool v5_base_writeback = v5_ && ((reg_list >> rn) != 1u || reg_list == (1u << rn));
    if (write_back && (!base_loaded || v5_base_writeback)) {
        WriteArmRegister(rn, updated_base);
    }

    if (loaded_pc) {
        if (load && psr_and_force_user && ModeHasSpsr(CurrentMode())) {
            const uint32_t restored_cpsr = ReadCurrentSpsr();
            const uint32_t restored_pc = (restored_cpsr & kCpsrThumbBit) != 0u
                ? (loaded_pc_value & ~1u)
                : (loaded_pc_value & ~3u);
            WriteCpsr(restored_cpsr);
            JumpTo(restored_pc);
        } else {
            LoadPcInterworking(loaded_pc_value);
        }
        RecordPcFlowEvent("ARM.LDM.PC", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
    } else {
        cpu_.r[15] = next_pc;
    }
    return true;
}


bool ArmCpu::ExecuteArmSoftwareInterrupt(uint32_t instruction, uint32_t next_pc) {
    const uint8_t swi_imm = static_cast<uint8_t>(instruction & 0xFFu);
    return ExecuteSoftwareInterrupt(swi_imm, next_pc, false);
}


bool ArmCpu::ExecuteArmSwap(uint32_t instruction, uint32_t next_pc) {
    const bool byte_swap = (instruction & (1u << 22)) != 0u;
    const uint32_t rn = (instruction >> 16) & 0xFu;
    const uint32_t rd = (instruction >> 12) & 0xFu;
    const uint32_t source = cpu_.r[instruction & 0xFu]; // Read before Rd changes; Rm may equal Rd.
    const uint32_t address = cpu_.r[rn];

    uint32_t loaded = 0u;
    if (byte_swap) {
        loaded = bus_.Read8(address);
        bus_.Write8(address, static_cast<uint8_t>(source));
    } else if ((address & 3u) == 0u) {
        loaded = bus_.Read32(address);
        bus_.Write32(address, source);
    } else {
        loaded = Ror(bus_.Read32Unaligned(address), (address & 3u) * 8u);
        bus_.Write32Unaligned(address, source);
    }
    WriteArmRegister(rd, loaded);
    cpu_.r[15] = next_pc;
    return true;
}


bool ArmCpu::ExecuteArmUnconditional(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc) {
    if ((instruction & 0x0E000000u) == 0x0A000000u) { // BLX label: always switches to Thumb.
        const int32_t offset = static_cast<int32_t>(SignExtend24(instruction & 0x00FFFFFFu) << 2) +
            static_cast<int32_t>((instruction >> 23) & 0x2u); // H bit (24) adds a halfword.
        const uint32_t old_pc = cpu_.r[15];
        cpu_.r[14] = next_pc;
        SetThumbState(true);
        JumpTo((fetch_pc + static_cast<uint32_t>(offset)) & ~1u);
        RecordPcFlowEvent("ARM.BLX", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
        return true;
    }
    if ((instruction & 0x0D70F000u) == 0x0550F000u) { // PLD: a cache hint with no architectural effect.
        cpu_.r[15] = next_pc;
        return true;
    }
    return HandleUnsupportedArm(UnsupportedArmClass::Generic, next_pc);
}


bool ArmCpu::ExecuteArmV5Instruction(uint32_t instruction, uint32_t fetch_pc, uint32_t next_pc, bool& handled) {
    handled = true;
    const uint32_t rd = (instruction >> 12) & 0xFu;
    const uint32_t rm = instruction & 0xFu;

    if ((instruction & 0x0FFFFFF0u) == 0x012FFF30u) { // BLX Rm
        const uint32_t target = ReadArmRegister(rm, fetch_pc);
        const uint32_t old_pc = cpu_.r[15];
        cpu_.r[14] = next_pc;
        const bool thumb = (target & 1u) != 0u;
        SetThumbState(thumb);
        JumpTo(thumb ? (target & ~1u) : (target & ~3u));
        RecordPcFlowEvent("ARM.BLX", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
        return true;
    }

    if ((instruction & 0x0FFF0FF0u) == 0x016F0F10u) { // CLZ
        const uint32_t value = ReadArmRegister(rm, fetch_pc);
        uint32_t zeros = 32u;
        if (value != 0u) {
#ifdef _MSC_VER
            unsigned long idx = 0;
            _BitScanReverse(&idx, value);
            zeros = 31u - static_cast<uint32_t>(idx);
#else
            zeros = static_cast<uint32_t>(__builtin_clz(value));
#endif
        }
        WriteArmRegister(rd, zeros);
        cpu_.r[15] = next_pc;
        return true;
    }

    constexpr uint32_t kQFlag = 1u << 27;
    const auto signed_reg = [&](uint32_t reg) {
        return static_cast<int64_t>(static_cast<int32_t>(ReadArmRegister(reg, fetch_pc)));
    };
    const uint32_t rn = (instruction >> 16) & 0xFu;

    if ((instruction & 0x0F900FF0u) == 0x01000050u) { // QADD, QSUB, QDADD, QDSUB
        const uint32_t op = (instruction >> 21) & 0x3u;
        bool saturated = false;
        const auto saturate = [&](int64_t value) {
            if (value > INT32_MAX || value < INT32_MIN) {
                saturated = true;
                return static_cast<int64_t>(value > 0 ? INT32_MAX : INT32_MIN);
            }
            return value;
        };
        int64_t second = signed_reg(rn);
        if ((op & 0x2u) != 0u) {
            second = saturate(second * 2); // The doubling saturates on its own.
        }
        const int64_t result = saturate((op & 0x1u) != 0u ? signed_reg(rm) - second : signed_reg(rm) + second);
        WriteArmRegister(rd, static_cast<uint32_t>(result));
        if (saturated) {
            cpu_.cpsr |= kQFlag;
        }
        cpu_.r[15] = next_pc;
        return true;
    }

    if ((instruction & 0x0F900090u) == 0x01000080u) { // Signed halfword multiplies
        const uint32_t op = (instruction >> 21) & 0x3u;
        const uint32_t rs = (instruction >> 8) & 0xFu;
        const bool x_top = (instruction & (1u << 5)) != 0u;
        const bool y_top = (instruction & (1u << 6)) != 0u;
        const auto half = [&](uint32_t reg, bool top) {
            const uint32_t value = ReadArmRegister(reg, fetch_pc);
            return static_cast<int64_t>(static_cast<int16_t>(top ? (value >> 16) : value));
        };
        // Fields 19-16 and 15-12 are Rd/Rn, or RdHi/RdLo for SMLALxy.
        const uint32_t dest = rn;
        const uint32_t accumulate = rd;
        const auto write_with_q = [&](int64_t value) {
            WriteArmRegister(dest, static_cast<uint32_t>(value));
            if (value != static_cast<int32_t>(value)) {
                cpu_.cpsr |= kQFlag; // Overflow sets Q but the result is not saturated.
            }
        };
        switch (op) {
        case 0x0u: // SMLAxy
            write_with_q(half(rm, x_top) * half(rs, y_top) + signed_reg(accumulate));
            break;
        case 0x1u: { // SMLAWy (x=0) / SMULWy (x=1)
            const int64_t product = (signed_reg(rm) * half(rs, y_top)) >> 16;
            if (x_top) {
                WriteArmRegister(dest, static_cast<uint32_t>(product));
            } else {
                write_with_q(product + signed_reg(accumulate));
            }
            break;
        }
        case 0x2u: { // SMLALxy: 64-bit accumulate in RdHi:RdLo, Q unaffected.
            const uint64_t current = (static_cast<uint64_t>(cpu_.r[dest]) << 32u) | cpu_.r[accumulate];
            const uint64_t sum = current + static_cast<uint64_t>(half(rm, x_top) * half(rs, y_top));
            WriteArmRegister(accumulate, static_cast<uint32_t>(sum));
            WriteArmRegister(dest, static_cast<uint32_t>(sum >> 32u));
            break;
        }
        default: // SMULxy
            WriteArmRegister(dest, static_cast<uint32_t>(half(rm, x_top) * half(rs, y_top)));
            break;
        }
        cpu_.r[15] = next_pc;
        return true;
    }

    if ((instruction & 0x0F000010u) == 0x0E000010u) { // MRC / MCR
        const uint32_t coprocessor = (instruction >> 8) & 0xFu;
        const uint32_t opcode1 = (instruction >> 21) & 0x7u;
        const uint32_t crn = (instruction >> 16) & 0xFu;
        const uint32_t opcode2 = (instruction >> 5) & 0x7u;
        const uint32_t crm = instruction & 0xFu;
        if ((instruction & (1u << 20)) != 0u) {
            uint32_t value = 0u;
            if (!host_.OnCoprocessorRead(coprocessor, opcode1, crn, crm, opcode2, value)) {
                return false;
            }
            if (rd == 15u) {
                cpu_.cpsr = (cpu_.cpsr & 0x0FFFFFFFu) | (value & 0xF0000000u); // MRC to R15 sets NZCV only.
            } else {
                WriteArmRegister(rd, value);
            }
        } else {
            const uint32_t value = rd == 15u ? fetch_pc + 4u : ReadArmRegister(rd, fetch_pc);
            if (!host_.OnCoprocessorWrite(coprocessor, opcode1, crn, crm, opcode2, value)) {
                return false;
            }
        }
        cpu_.r[15] = next_pc;
        return true;
    }

    handled = false;
    return true;
}


void ArmCpu::LoadPcInterworking(uint32_t value) noexcept {
    if (v5_ && load_interworking_) {
        const bool thumb = (value & 1u) != 0u;
        SetThumbState(thumb);
        JumpTo(thumb ? (value & ~1u) : (value & ~3u));
        return;
    }
    JumpTo(cpu_.thumb ? (value & ~1u) : (value & ~3u));
}


} // namespace emugbds::arm
