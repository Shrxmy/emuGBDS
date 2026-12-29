#include "emugbds/arm/ArmCpu.h"
#include "emugbds/arm/DebugTrace.h"

namespace emugbds::arm {
namespace {

enum class ThumbOp : uint8_t {
    Unsupported,
    LslImm,
    LsrImm,
    AsrImm,
    AddReg,
    SubReg,
    AddImm3,
    SubImm3,
    MovImm8,
    CmpImm8,
    AddImm8,
    SubImm8,
    AluAnd,
    AluEor,
    AluLsl,
    AluLsr,
    AluAsr,
    AluAdc,
    AluSbc,
    AluRor,
    AluTst,
    AluNeg,
    AluCmp,
    AluCmn,
    AluOrr,
    AluMul,
    AluBic,
    AluMvn,
    HiAdd,
    HiCmp,
    HiMov,
    HiBx,
    LdrPc,
    StrReg,
    StrhReg,
    StrbReg,
    LdsbReg,
    LdrReg,
    LdrhReg,
    LdrbReg,
    LdshReg,
    StrImm,
    LdrImm,
    StrbImm,
    LdrbImm,
    StrhImm,
    LdrhImm,
    StrSp,
    LdrSp,
    AddPc,
    AddSp,
    AdjustSp,
    Push,
    Pop,
    Stmia,
    Ldmia,
    BranchCond,
    Swi,
    Branch,
    BlxSuffix,
    BlPrefix,
    BlSuffix,
};

constexpr std::array<ThumbOp, 1024u> BuildThumbDecodeTable() noexcept {
    std::array<ThumbOp, 1024u> t{};
    for (uint32_t i = 0u; i < 1024u; ++i) {
        const uint32_t instr = i << 6u;
        if ((instr & 0xF800u) == 0xF000u) {
            t[i] = ThumbOp::BlPrefix;
        } else if ((instr & 0xF800u) == 0xF800u) {
            t[i] = ThumbOp::BlSuffix;
        } else if ((instr & 0xF800u) == 0xE800u) {
            t[i] = ThumbOp::BlxSuffix;
        } else if ((instr & 0xF800u) == 0xE000u) {
            t[i] = ThumbOp::Branch;
        } else if ((instr & 0xF000u) == 0xD000u) {
            const uint32_t cond = (instr >> 8u) & 0xFu;
            if (cond == 0xFu) {
                t[i] = ThumbOp::Swi;
            } else if (cond == 0xEu) {
                t[i] = ThumbOp::Unsupported;
            } else {
                t[i] = ThumbOp::BranchCond;
            }
        } else if ((instr & 0xF800u) == 0xC000u) {
            t[i] = ThumbOp::Stmia;
        } else if ((instr & 0xF800u) == 0xC800u) {
            t[i] = ThumbOp::Ldmia;
        } else if ((instr & 0xFF00u) == 0xB000u) {
            t[i] = ThumbOp::AdjustSp;
        } else if ((instr & 0xFE00u) == 0xB400u) {
            t[i] = ThumbOp::Push;
        } else if ((instr & 0xFE00u) == 0xBC00u) {
            t[i] = ThumbOp::Pop;
        } else if ((instr & 0xF800u) == 0xA000u) {
            t[i] = ThumbOp::AddPc;
        } else if ((instr & 0xF800u) == 0xA800u) {
            t[i] = ThumbOp::AddSp;
        } else if ((instr & 0xF800u) == 0x9000u) {
            t[i] = ThumbOp::StrSp;
        } else if ((instr & 0xF800u) == 0x9800u) {
            t[i] = ThumbOp::LdrSp;
        } else if ((instr & 0xF800u) == 0x8000u) {
            t[i] = ThumbOp::StrhImm;
        } else if ((instr & 0xF800u) == 0x8800u) {
            t[i] = ThumbOp::LdrhImm;
        } else if ((instr & 0xF800u) == 0x6000u) {
            t[i] = ThumbOp::StrImm;
        } else if ((instr & 0xF800u) == 0x6800u) {
            t[i] = ThumbOp::LdrImm;
        } else if ((instr & 0xF800u) == 0x7000u) {
            t[i] = ThumbOp::StrbImm;
        } else if ((instr & 0xF800u) == 0x7800u) {
            t[i] = ThumbOp::LdrbImm;
        } else if ((instr & 0xF000u) == 0x5000u) {
            switch ((instr >> 9u) & 0x7u) {
            case 0u: t[i] = ThumbOp::StrReg; break;
            case 1u: t[i] = ThumbOp::StrhReg; break;
            case 2u: t[i] = ThumbOp::StrbReg; break;
            case 3u: t[i] = ThumbOp::LdsbReg; break;
            case 4u: t[i] = ThumbOp::LdrReg; break;
            case 5u: t[i] = ThumbOp::LdrhReg; break;
            case 6u: t[i] = ThumbOp::LdrbReg; break;
            default: t[i] = ThumbOp::LdshReg; break;
            }
        } else if ((instr & 0xF800u) == 0x4800u) {
            t[i] = ThumbOp::LdrPc;
        } else if ((instr & 0xFC00u) == 0x4400u) {
            switch ((instr >> 8u) & 0x3u) {
            case 0u: t[i] = ThumbOp::HiAdd; break;
            case 1u: t[i] = ThumbOp::HiCmp; break;
            case 2u: t[i] = ThumbOp::HiMov; break;
            default: t[i] = ThumbOp::HiBx; break;
            }
        } else if ((instr & 0xFC00u) == 0x4000u) {
            t[i] = static_cast<ThumbOp>(static_cast<uint8_t>(ThumbOp::AluAnd) + ((instr >> 6u) & 0xFu));
        } else if ((instr & 0xF800u) == 0x2000u) {
            t[i] = ThumbOp::MovImm8;
        } else if ((instr & 0xF800u) == 0x2800u) {
            t[i] = ThumbOp::CmpImm8;
        } else if ((instr & 0xF800u) == 0x3000u) {
            t[i] = ThumbOp::AddImm8;
        } else if ((instr & 0xF800u) == 0x3800u) {
            t[i] = ThumbOp::SubImm8;
        } else if ((instr & 0xFE00u) == 0x1800u) {
            t[i] = ThumbOp::AddReg;
        } else if ((instr & 0xFE00u) == 0x1A00u) {
            t[i] = ThumbOp::SubReg;
        } else if ((instr & 0xFE00u) == 0x1C00u) {
            t[i] = ThumbOp::AddImm3;
        } else if ((instr & 0xFE00u) == 0x1E00u) {
            t[i] = ThumbOp::SubImm3;
        } else if ((instr & 0xF800u) == 0x0000u) {
            t[i] = ThumbOp::LslImm;
        } else if ((instr & 0xF800u) == 0x0800u) {
            t[i] = ThumbOp::LsrImm;
        } else if ((instr & 0xF800u) == 0x1000u) {
            t[i] = ThumbOp::AsrImm;
        } else {
            t[i] = ThumbOp::Unsupported;
        }
    }
    return t;
}

constexpr std::array<ThumbOp, 1024u> kThumbTable = BuildThumbDecodeTable();

} // namespace

bool ArmCpu::ExecuteThumbInstruction(uint16_t instruction, uint32_t pc, uint32_t fetch_pc) {
    const uint32_t next_pc = pc + 2u;

    switch (kThumbTable[instruction >> 6u]) {
    case ThumbOp::LslImm: {
        const uint32_t imm5 = (instruction >> 6u) & 0x1Fu;
        const uint32_t rs = (instruction >> 3u) & 0x7u;
        const uint32_t rd = instruction & 0x7u;
        const uint32_t value = cpu_.r[rs];
        if (imm5 == 0u) {
            cpu_.r[rd] = value;
            SetNZFlags(value);
        } else {
            const bool carry = ((value >> (32u - imm5)) & 1u) != 0u;
            const uint32_t result = value << imm5;
            cpu_.r[rd] = result;
            SetNZCFlags(result, carry);
        }
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::LsrImm: {
        const uint32_t imm5 = (instruction >> 6u) & 0x1Fu;
        const uint32_t rs = (instruction >> 3u) & 0x7u;
        const uint32_t rd = instruction & 0x7u;
        const uint32_t value = cpu_.r[rs];
        if (imm5 == 0u) {
            cpu_.r[rd] = 0u;
            SetNZCFlags(0u, (value >> 31u) != 0u);
        } else {
            const bool carry = ((value >> (imm5 - 1u)) & 1u) != 0u;
            const uint32_t result = value >> imm5;
            cpu_.r[rd] = result;
            SetNZCFlags(result, carry);
        }
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AsrImm: {
        const uint32_t imm5 = (instruction >> 6u) & 0x1Fu;
        const uint32_t rs = (instruction >> 3u) & 0x7u;
        const uint32_t rd = instruction & 0x7u;
        const uint32_t value = cpu_.r[rs];
        if (imm5 == 0u) {
            const bool sign = (value & 0x80000000u) != 0u;
            const uint32_t result = sign ? 0xFFFFFFFFu : 0u;
            cpu_.r[rd] = result;
            SetNZCFlags(result, sign);
        } else {
            const bool carry = ((value >> (imm5 - 1u)) & 1u) != 0u;
            const uint32_t result = static_cast<uint32_t>(static_cast<int32_t>(value) >> imm5);
            cpu_.r[rd] = result;
            SetNZCFlags(result, carry);
        }
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AddReg: {
        const uint32_t lhs = cpu_.r[(instruction >> 3u) & 0x7u];
        const uint32_t rhs = cpu_.r[(instruction >> 6u) & 0x7u];
        const uint32_t result = lhs + rhs;
        cpu_.r[instruction & 0x7u] = result;
        SetNZCVFlags(result, result < lhs, (((lhs ^ result) & (rhs ^ result)) & 0x80000000u) != 0u);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::SubReg: {
        const uint32_t lhs = cpu_.r[(instruction >> 3u) & 0x7u];
        const uint32_t rhs = cpu_.r[(instruction >> 6u) & 0x7u];
        const uint32_t result = lhs - rhs;
        cpu_.r[instruction & 0x7u] = result;
        SetNZCVFlags(result, lhs >= rhs, (((lhs ^ rhs) & (lhs ^ result)) & 0x80000000u) != 0u);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AddImm3: {
        const uint32_t lhs = cpu_.r[(instruction >> 3u) & 0x7u];
        const uint32_t rhs = (instruction >> 6u) & 0x7u;
        const uint32_t result = lhs + rhs;
        cpu_.r[instruction & 0x7u] = result;
        SetNZCVFlags(result, result < lhs, (((lhs ^ result) & (rhs ^ result)) & 0x80000000u) != 0u);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::SubImm3: {
        const uint32_t lhs = cpu_.r[(instruction >> 3u) & 0x7u];
        const uint32_t rhs = (instruction >> 6u) & 0x7u;
        const uint32_t result = lhs - rhs;
        cpu_.r[instruction & 0x7u] = result;
        SetNZCVFlags(result, lhs >= rhs, (((lhs ^ rhs) & (lhs ^ result)) & 0x80000000u) != 0u);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::MovImm8: {
        const uint32_t imm8 = instruction & 0xFFu;
        cpu_.r[(instruction >> 8u) & 0x7u] = imm8;
        SetNZFlags(imm8);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::CmpImm8: {
        const uint32_t lhs = cpu_.r[(instruction >> 8u) & 0x7u];
        const uint32_t rhs = instruction & 0xFFu;
        const uint32_t result = lhs - rhs;
        SetNZCVFlags(result, lhs >= rhs, (((lhs ^ rhs) & (lhs ^ result)) & 0x80000000u) != 0u);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AddImm8: {
        const uint32_t rd = (instruction >> 8u) & 0x7u;
        const uint32_t lhs = cpu_.r[rd];
        const uint32_t rhs = instruction & 0xFFu;
        const uint32_t result = lhs + rhs;
        cpu_.r[rd] = result;
        SetNZCVFlags(result, result < lhs, (((lhs ^ result) & (rhs ^ result)) & 0x80000000u) != 0u);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::SubImm8: {
        const uint32_t rd = (instruction >> 8u) & 0x7u;
        const uint32_t lhs = cpu_.r[rd];
        const uint32_t rhs = instruction & 0xFFu;
        const uint32_t result = lhs - rhs;
        cpu_.r[rd] = result;
        SetNZCVFlags(result, lhs >= rhs, (((lhs ^ rhs) & (lhs ^ result)) & 0x80000000u) != 0u);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AluAnd: {
        const uint32_t rd = instruction & 0x7u;
        const uint32_t result = cpu_.r[rd] & cpu_.r[(instruction >> 3u) & 0x7u];
        cpu_.r[rd] = result;
        SetNZFlags(result);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AluEor: {
        const uint32_t rd = instruction & 0x7u;
        const uint32_t result = cpu_.r[rd] ^ cpu_.r[(instruction >> 3u) & 0x7u];
        cpu_.r[rd] = result;
        SetNZFlags(result);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AluLsl: {
        bus_.AddInternal(1u);
        const uint32_t rd = instruction & 0x7u;
        const uint32_t lhs = cpu_.r[rd];
        const uint32_t amount = cpu_.r[(instruction >> 3u) & 0x7u] & 0xFFu;
        if (amount == 0u) {
            SetNZFlags(lhs);
        } else if (amount < 32u) {
            const bool carry = ((lhs >> (32u - amount)) & 1u) != 0u;
            const uint32_t result = lhs << amount;
            cpu_.r[rd] = result;
            SetNZCFlags(result, carry);
        } else {
            const bool carry = amount == 32u && (lhs & 1u) != 0u;
            cpu_.r[rd] = 0u;
            SetNZCFlags(0u, carry);
        }
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AluLsr: {
        bus_.AddInternal(1u);
        const uint32_t rd = instruction & 0x7u;
        const uint32_t lhs = cpu_.r[rd];
        const uint32_t amount = cpu_.r[(instruction >> 3u) & 0x7u] & 0xFFu;
        if (amount == 0u) {
            SetNZFlags(lhs);
        } else if (amount < 32u) {
            const bool carry = ((lhs >> (amount - 1u)) & 1u) != 0u;
            const uint32_t result = lhs >> amount;
            cpu_.r[rd] = result;
            SetNZCFlags(result, carry);
        } else {
            const bool carry = amount == 32u && (lhs >> 31u) != 0u;
            cpu_.r[rd] = 0u;
            SetNZCFlags(0u, carry);
        }
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AluAsr: {
        bus_.AddInternal(1u);
        const uint32_t rd = instruction & 0x7u;
        const uint32_t lhs = cpu_.r[rd];
        const uint32_t amount = cpu_.r[(instruction >> 3u) & 0x7u] & 0xFFu;
        if (amount == 0u) {
            SetNZFlags(lhs);
        } else if (amount < 32u) {
            const bool carry = ((lhs >> (amount - 1u)) & 1u) != 0u;
            const uint32_t result = static_cast<uint32_t>(static_cast<int32_t>(lhs) >> amount);
            cpu_.r[rd] = result;
            SetNZCFlags(result, carry);
        } else {
            const bool sign = (lhs & 0x80000000u) != 0u;
            const uint32_t result = sign ? 0xFFFFFFFFu : 0u;
            cpu_.r[rd] = result;
            SetNZCFlags(result, sign);
        }
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AluAdc: {
        const uint32_t rd = instruction & 0x7u;
        const AddResult add = AddWithCarry(cpu_.r[rd], cpu_.r[(instruction >> 3u) & 0x7u], (cpu_.cpsr & (1u << 29)) != 0u);
        cpu_.r[rd] = add.value;
        SetNZCVFlags(add.value, add.carry, add.overflow);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AluSbc: {
        const uint32_t rd = instruction & 0x7u;
        const AddResult add = AddWithCarry(cpu_.r[rd], ~cpu_.r[(instruction >> 3u) & 0x7u], (cpu_.cpsr & (1u << 29)) != 0u);
        cpu_.r[rd] = add.value;
        SetNZCVFlags(add.value, add.carry, add.overflow);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AluRor: {
        bus_.AddInternal(1u);
        const uint32_t rd = instruction & 0x7u;
        const uint32_t lhs = cpu_.r[rd];
        const uint32_t amount = cpu_.r[(instruction >> 3u) & 0x7u] & 0xFFu;
        if (amount == 0u) {
            SetNZFlags(lhs);
        } else {
            const uint32_t masked = amount & 31u;
            const uint32_t result = masked == 0u ? lhs : Ror(lhs, masked);
            cpu_.r[rd] = result;
            SetNZCFlags(result, (result >> 31u) != 0u);
        }
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AluTst:
        SetNZFlags(cpu_.r[instruction & 0x7u] & cpu_.r[(instruction >> 3u) & 0x7u]);
        cpu_.r[15] = next_pc;
        return true;
    case ThumbOp::AluNeg: {
        const uint32_t rhs = cpu_.r[(instruction >> 3u) & 0x7u];
        const uint32_t result = 0u - rhs;
        cpu_.r[instruction & 0x7u] = result;
        SetNZCVFlags(result, rhs == 0u, ((rhs & result) & 0x80000000u) != 0u);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AluCmp: {
        const uint32_t lhs = cpu_.r[instruction & 0x7u];
        const uint32_t rhs = cpu_.r[(instruction >> 3u) & 0x7u];
        const uint32_t result = lhs - rhs;
        SetNZCVFlags(result, lhs >= rhs, (((lhs ^ rhs) & (lhs ^ result)) & 0x80000000u) != 0u);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AluCmn: {
        const uint32_t lhs = cpu_.r[instruction & 0x7u];
        const uint32_t rhs = cpu_.r[(instruction >> 3u) & 0x7u];
        const uint32_t result = lhs + rhs;
        SetNZCVFlags(result, result < lhs, (((lhs ^ result) & (rhs ^ result)) & 0x80000000u) != 0u);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AluOrr: {
        const uint32_t rd = instruction & 0x7u;
        const uint32_t result = cpu_.r[rd] | cpu_.r[(instruction >> 3u) & 0x7u];
        cpu_.r[rd] = result;
        SetNZFlags(result);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AluMul: {
        const uint32_t rd = instruction & 0x7u;
        const uint32_t lhs = cpu_.r[rd];
        const uint32_t rhs = cpu_.r[(instruction >> 3u) & 0x7u];
        bus_.AddInternal(MultiplyCycles(lhs));
        const uint32_t result = lhs * rhs;
        cpu_.r[rd] = result;
        SetNZFlags(result);
        if (!v5_) {
            SetCFlag(MultiplyCarry(rhs, lhs, 0u, true, false));
        }
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AluBic: {
        const uint32_t rd = instruction & 0x7u;
        const uint32_t result = cpu_.r[rd] & ~cpu_.r[(instruction >> 3u) & 0x7u];
        cpu_.r[rd] = result;
        SetNZFlags(result);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AluMvn: {
        const uint32_t result = ~cpu_.r[(instruction >> 3u) & 0x7u];
        cpu_.r[instruction & 0x7u] = result;
        SetNZFlags(result);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::HiAdd: {
        const uint32_t rd = ((instruction >> 4u) & 0x8u) | (instruction & 0x7u);
        const uint32_t rs = (instruction >> 3u) & 0xFu;
        const uint32_t value = ReadThumbRegister(rd, fetch_pc) + ReadThumbRegister(rs, fetch_pc);
        if (rd != 15u) {
            cpu_.r[rd] = value;
            cpu_.r[15] = next_pc;
        } else {
            JumpTo(value & ~1u);
            RecordPcFlowEvent("THUMB.ADD.PC", pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
        }
        return true;
    }
    case ThumbOp::HiCmp: {
        const uint32_t rd = ((instruction >> 4u) & 0x8u) | (instruction & 0x7u);
        const uint32_t rs = (instruction >> 3u) & 0xFu;
        const uint32_t lhs = ReadThumbRegister(rd, fetch_pc);
        const uint32_t rhs = ReadThumbRegister(rs, fetch_pc);
        const uint32_t result = lhs - rhs;
        SetNZCVFlags(result, lhs >= rhs, (((lhs ^ rhs) & (lhs ^ result)) & 0x80000000u) != 0u);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::HiMov: {
        const uint32_t rd = ((instruction >> 4u) & 0x8u) | (instruction & 0x7u);
        const uint32_t rs = (instruction >> 3u) & 0xFu;
        const uint32_t rhs = ReadThumbRegister(rs, fetch_pc);
        if (rd != 15u) {
            cpu_.r[rd] = rhs;
            cpu_.r[15] = next_pc;
        } else {
            JumpTo(rhs & ~1u);
            RecordPcFlowEvent("THUMB.MOV.PC", pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
        }
        return true;
    }
    case ThumbOp::HiBx: {
        const uint32_t rs = (instruction >> 3u) & 0xFu;
        const uint32_t rhs = ReadThumbRegister(rs, fetch_pc);
        if (v5_ && (instruction & 0x0080u) != 0u) {
            cpu_.r[14] = next_pc | 1u; // rhs was read first, so BLX LR works.
        }
        const bool next_thumb = (rhs & 1u) != 0u;
        SetThumbState(next_thumb);
        JumpTo(next_thumb ? (rhs & ~1u) : (rhs & ~3u));
        RecordPcFlowEvent("THUMB.BX", pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
        return true;
    }
    case ThumbOp::LdrPc: {
        const uint32_t address = (fetch_pc & ~3u) + ((instruction & 0xFFu) << 2u);
        cpu_.r[(instruction >> 8u) & 0x7u] = bus_.Read32(address);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::StrReg: {
        const uint32_t address = cpu_.r[(instruction >> 3u) & 0x7u] + cpu_.r[(instruction >> 6u) & 0x7u];
        const uint32_t value = cpu_.r[instruction & 0x7u];
        if ((address & 3u) == 0u) {
            bus_.Write32(address, value);
        } else {
            bus_.Write32Unaligned(address, value);
        }
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::StrhReg: {
        const uint32_t address = cpu_.r[(instruction >> 3u) & 0x7u] + cpu_.r[(instruction >> 6u) & 0x7u];
        const uint16_t value = static_cast<uint16_t>(cpu_.r[instruction & 0x7u]);
        if ((address & 1u) == 0u) {
            bus_.Write16(address, value);
        } else {
            bus_.Write16Unaligned(address, value);
        }
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::StrbReg: {
        const uint32_t address = cpu_.r[(instruction >> 3u) & 0x7u] + cpu_.r[(instruction >> 6u) & 0x7u];
        bus_.Write8(address, static_cast<uint8_t>(cpu_.r[instruction & 0x7u]));
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::LdsbReg: {
        const uint32_t address = cpu_.r[(instruction >> 3u) & 0x7u] + cpu_.r[(instruction >> 6u) & 0x7u];
        cpu_.r[instruction & 0x7u] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(bus_.Read8(address))));
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::LdrReg: {
        const uint32_t address = cpu_.r[(instruction >> 3u) & 0x7u] + cpu_.r[(instruction >> 6u) & 0x7u];
        cpu_.r[instruction & 0x7u] = (address & 3u) == 0u
            ? bus_.Read32(address)
            : Ror(bus_.Read32Unaligned(address), (address & 3u) * 8u);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::LdrhReg: {
        const uint32_t address = cpu_.r[(instruction >> 3u) & 0x7u] + cpu_.r[(instruction >> 6u) & 0x7u];
        uint32_t value = (address & 1u) == 0u ? bus_.Read16(address) : bus_.Read16Unaligned(address);
        if (!v5_ && (address & 1u) != 0u) {
            value = Ror(value, 8u);
        }
        cpu_.r[instruction & 0x7u] = value;
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::LdrbReg: {
        const uint32_t address = cpu_.r[(instruction >> 3u) & 0x7u] + cpu_.r[(instruction >> 6u) & 0x7u];
        cpu_.r[instruction & 0x7u] = bus_.Read8(address);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::LdshReg: {
        const uint32_t address = cpu_.r[(instruction >> 3u) & 0x7u] + cpu_.r[(instruction >> 6u) & 0x7u];
        const uint16_t raw = (address & 1u) == 0u ? bus_.Read16(address) : bus_.Read16Unaligned(address);
        const int32_t value = (!v5_ && (address & 1u) != 0u)
            ? static_cast<int32_t>(static_cast<int8_t>(raw >> 8u))
            : static_cast<int32_t>(static_cast<int16_t>(raw));
        cpu_.r[instruction & 0x7u] = static_cast<uint32_t>(value);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::StrImm: {
        const uint32_t address = cpu_.r[(instruction >> 3u) & 0x7u] + (((instruction >> 6u) & 0x1Fu) << 2u);
        const uint32_t value = cpu_.r[instruction & 0x7u];
        if ((address & 3u) == 0u) {
            bus_.Write32(address, value);
        } else {
            bus_.Write32Unaligned(address, value);
        }
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::LdrImm: {
        const uint32_t address = cpu_.r[(instruction >> 3u) & 0x7u] + (((instruction >> 6u) & 0x1Fu) << 2u);
        cpu_.r[instruction & 0x7u] = (address & 3u) == 0u
            ? bus_.Read32(address)
            : Ror(bus_.Read32Unaligned(address), (address & 3u) * 8u);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::StrbImm: {
        const uint32_t address = cpu_.r[(instruction >> 3u) & 0x7u] + ((instruction >> 6u) & 0x1Fu);
        bus_.Write8(address, static_cast<uint8_t>(cpu_.r[instruction & 0x7u]));
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::LdrbImm: {
        const uint32_t address = cpu_.r[(instruction >> 3u) & 0x7u] + ((instruction >> 6u) & 0x1Fu);
        cpu_.r[instruction & 0x7u] = bus_.Read8(address);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::StrhImm: {
        const uint32_t address = cpu_.r[(instruction >> 3u) & 0x7u] + (((instruction >> 6u) & 0x1Fu) << 1u);
        const uint16_t value = static_cast<uint16_t>(cpu_.r[instruction & 0x7u]);
        if ((address & 1u) == 0u) {
            bus_.Write16(address, value);
        } else {
            bus_.Write16Unaligned(address, value);
        }
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::LdrhImm: {
        const uint32_t address = cpu_.r[(instruction >> 3u) & 0x7u] + (((instruction >> 6u) & 0x1Fu) << 1u);
        uint32_t value = (address & 1u) == 0u ? bus_.Read16(address) : bus_.Read16Unaligned(address);
        if (!v5_ && (address & 1u) != 0u) {
            value = Ror(value, 8u);
        }
        cpu_.r[instruction & 0x7u] = value;
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::StrSp: {
        const uint32_t address = cpu_.r[13] + ((instruction & 0xFFu) << 2u);
        const uint32_t value = cpu_.r[(instruction >> 8u) & 0x7u];
        if ((address & 3u) == 0u) {
            bus_.Write32(address, value);
        } else {
            bus_.Write32Unaligned(address, value);
        }
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::LdrSp: {
        const uint32_t address = cpu_.r[13] + ((instruction & 0xFFu) << 2u);
        cpu_.r[(instruction >> 8u) & 0x7u] = (address & 3u) == 0u
            ? bus_.Read32(address)
            : Ror(bus_.Read32Unaligned(address), (address & 3u) * 8u);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::AddPc:
        cpu_.r[(instruction >> 8u) & 0x7u] = (fetch_pc & ~3u) + ((instruction & 0xFFu) << 2u);
        cpu_.r[15] = next_pc;
        return true;
    case ThumbOp::AddSp:
        cpu_.r[(instruction >> 8u) & 0x7u] = cpu_.r[13] + ((instruction & 0xFFu) << 2u);
        cpu_.r[15] = next_pc;
        return true;
    case ThumbOp::AdjustSp: {
        const uint32_t offset = (instruction & 0x7Fu) << 2u;
        cpu_.r[13] = (instruction & (1u << 7)) != 0u ? (cpu_.r[13] - offset) : (cpu_.r[13] + offset);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::Push: {
        uint32_t reg_list = instruction & 0xFFu;
        if ((instruction & (1u << 8)) != 0u) {
            reg_list |= (1u << 14);
        }
        if (reg_list == 0u) {
            cpu_.r[13] -= 0x40u;
            if (!v5_) {
                bus_.Write32(cpu_.r[13] & ~3u, fetch_pc + 2u);
            }
            cpu_.r[15] = next_pc;
            return true;
        }
        const uint32_t count = PopCount16(reg_list);
        const uint32_t new_sp = cpu_.r[13] - (count * 4u);
        const uint32_t aligned_start = new_sp & ~3u;
        const uint32_t page_offset = aligned_start & FastMemory::kPageMask;
        if (bus_.HasAccessTable() && (page_offset + count * 4u <= FastMemory::kPageSize)) {
            if (uint8_t* page = bus_.FastWritePage(aligned_start)) {
                bus_.ChargeBlockWrite(aligned_start, count);
                uint8_t* ptr = page + page_offset;
                uint32_t mask = reg_list;
                while (mask != 0u) {
                    const uint32_t reg = Ctz32(mask);
                    mask &= mask - 1u;
                    std::memcpy(ptr, &cpu_.r[reg], 4u);
                    ptr += 4u;
                }
                cpu_.r[13] = new_sp;
                cpu_.r[15] = next_pc;
                return true;
            }
        }
        uint32_t address = aligned_start;
        uint32_t mask = reg_list;
        while (mask != 0u) {
            const uint32_t reg = Ctz32(mask);
            mask &= mask - 1u;
            bus_.Write32(address, cpu_.r[reg]);
            address += 4u;
        }
        cpu_.r[13] = new_sp;
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::Pop: {
        uint32_t reg_list = instruction & 0xFFu;
        const bool load_pc = (instruction & (1u << 8)) != 0u;
        if (load_pc) {
            reg_list |= (1u << 15);
        }
        if (reg_list == 0u) {
            const uint32_t address = cpu_.r[13];
            cpu_.r[13] += 0x40u;
            if (!v5_) {
                LoadPcInterworking(bus_.Read32(address & ~3u));
            } else {
                cpu_.r[15] = next_pc;
            }
            return true;
        }
        const uint32_t count = PopCount16(reg_list);
        const uint32_t aligned_start = cpu_.r[13] & ~3u;
        const uint32_t page_offset = aligned_start & FastMemory::kPageMask;
        uint32_t pc_value = 0u;
        bool fast_done = false;
        if (bus_.HasAccessTable() && (page_offset + count * 4u <= FastMemory::kPageSize)) {
            if (const uint8_t* page = bus_.FastReadPage(aligned_start)) {
                bus_.ChargeBlockRead(aligned_start, count);
                const uint8_t* ptr = page + page_offset;
                uint32_t mask = reg_list & 0xFFu;
                while (mask != 0u) {
                    const uint32_t reg = Ctz32(mask);
                    mask &= mask - 1u;
                    std::memcpy(&cpu_.r[reg], ptr, 4u);
                    ptr += 4u;
                }
                if (load_pc) {
                    std::memcpy(&pc_value, ptr, 4u);
                }
                fast_done = true;
            }
        }
        if (!fast_done) {
            uint32_t address = aligned_start;
            uint32_t mask = reg_list & 0xFFu;
            while (mask != 0u) {
                const uint32_t reg = Ctz32(mask);
                mask &= mask - 1u;
                cpu_.r[reg] = bus_.Read32(address);
                address += 4u;
            }
            if (load_pc) {
                pc_value = bus_.Read32(address);
            }
        }
        cpu_.r[13] += count * 4u;
        if (load_pc) {
            const uint32_t old_pc = cpu_.r[15];
            LoadPcInterworking(pc_value);
            RecordPcFlowEvent("THUMB.POP.PC", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
        } else {
            cpu_.r[15] = next_pc;
        }
        return true;
    }
    case ThumbOp::Stmia: {
        const uint32_t rn = (instruction >> 8u) & 0x7u;
        const uint32_t reg_list = instruction & 0xFFu;
        if (reg_list == 0u) {
            const uint32_t address = cpu_.r[rn];
            cpu_.r[rn] += 0x40u;
            if (!v5_) {
                bus_.Write32(address & ~3u, fetch_pc + 2u);
            }
            cpu_.r[15] = next_pc;
            return true;
        }
        const uint32_t count = PopCount16(reg_list);
        const uint32_t aligned_start = cpu_.r[rn] & ~3u;
        const uint32_t updated_base = cpu_.r[rn] + count * 4u;
        const uint32_t page_offset = aligned_start & FastMemory::kPageMask;
        const bool v4_base_quirk = !v5_ && ((reg_list & (1u << rn)) != 0u) && ((reg_list & ((1u << rn) - 1u)) != 0u);
        if (!v4_base_quirk && bus_.HasAccessTable() && (page_offset + count * 4u <= FastMemory::kPageSize)) {
            if (uint8_t* page = bus_.FastWritePage(aligned_start)) {
                bus_.ChargeBlockWrite(aligned_start, count);
                uint8_t* ptr = page + page_offset;
                uint32_t mask = reg_list;
                while (mask != 0u) {
                    const uint32_t reg = Ctz32(mask);
                    mask &= mask - 1u;
                    std::memcpy(ptr, &cpu_.r[reg], 4u);
                    ptr += 4u;
                }
                cpu_.r[rn] = updated_base;
                cpu_.r[15] = next_pc;
                return true;
            }
        }
        uint32_t address = cpu_.r[rn]; // its low bits reach a GBA cartridge's 8-bit save memory
        uint32_t mask = reg_list;
        while (mask != 0u) {
            const uint32_t reg = Ctz32(mask);
            mask &= mask - 1u;
            const bool new_base = !v5_ && reg == rn && (reg_list & ((1u << rn) - 1u)) != 0u;
            bus_.Write32Unaligned(address, new_base ? updated_base : cpu_.r[reg]);
            address += 4u;
        }
        cpu_.r[rn] = updated_base;
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::Ldmia: {
        const uint32_t rn = (instruction >> 8u) & 0x7u;
        const uint32_t reg_list = instruction & 0xFFu;
        if (reg_list == 0u) {
            const uint32_t address = cpu_.r[rn];
            cpu_.r[rn] += 0x40u;
            if (!v5_) {
                LoadPcInterworking(bus_.Read32(address & ~3u));
                return true;
            }
            cpu_.r[15] = next_pc;
            return true;
        }
        const uint32_t count = PopCount16(reg_list);
        const uint32_t aligned_start = cpu_.r[rn] & ~3u;
        const uint32_t page_offset = aligned_start & FastMemory::kPageMask;
        bool fast_done = false;
        if (bus_.HasAccessTable() && (page_offset + count * 4u <= FastMemory::kPageSize)) {
            if (const uint8_t* page = bus_.FastReadPage(aligned_start)) {
                bus_.ChargeBlockRead(aligned_start, count);
                const uint8_t* ptr = page + page_offset;
                uint32_t mask = reg_list;
                while (mask != 0u) {
                    const uint32_t reg = Ctz32(mask);
                    mask &= mask - 1u;
                    std::memcpy(&cpu_.r[reg], ptr, 4u);
                    ptr += 4u;
                }
                fast_done = true;
            }
        }
        if (!fast_done) {
            uint32_t address = cpu_.r[rn];
            uint32_t mask = reg_list;
            while (mask != 0u) {
                const uint32_t reg = Ctz32(mask);
                mask &= mask - 1u;
                cpu_.r[reg] = bus_.Read32Unaligned(address);
                address += 4u;
            }
        }
        if ((reg_list & (1u << rn)) == 0u) {
            cpu_.r[rn] += count * 4u; // A loaded base register wins over writeback.
        }
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::BranchCond: {
        const uint32_t cond = (instruction >> 8u) & 0xFu;
        if (ConditionPassedCond(cond)) {
            const int32_t offset = static_cast<int32_t>(static_cast<int8_t>(instruction & 0xFFu)) << 1;
            JumpTo(fetch_pc + static_cast<uint32_t>(offset));
            RecordPcFlowEvent("THUMB.B.cond", pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
        } else {
            cpu_.r[15] = next_pc;
        }
        return true;
    }
    case ThumbOp::Swi: {
        const uint8_t imm8 = static_cast<uint8_t>(instruction & 0xFFu);
        if (ExecuteSoftwareInterrupt(imm8, next_pc, true)) {
            return true;
        }
        return HandleUnsupportedArm(UnsupportedArmClass::SoftwareInterrupt, next_pc);
    }
    case ThumbOp::Branch: {
        const int32_t offset = SignExtend(instruction & 0x07FFu, 11u) << 1u;
        JumpTo(fetch_pc + static_cast<uint32_t>(offset));
        RecordPcFlowEvent("THUMB.B", pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
        return true;
    }
    case ThumbOp::BlxSuffix:
        if (v5_) {
            const uint32_t target = (cpu_.r[14] + ((instruction & 0x07FFu) << 1u)) & ~3u;
            cpu_.r[14] = next_pc | 1u;
            const uint32_t old_pc = cpu_.r[15];
            SetThumbState(false);
            cpu_.r[15] = target;
            RecordPcFlowEvent("THUMB.BLX", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
            return true;
        }
        return HandleUnsupportedArm(UnsupportedArmClass::Thumb, next_pc);
    case ThumbOp::BlPrefix: {
        const int32_t upper = SignExtend(instruction & 0x07FFu, 11u) << 12u;
        cpu_.r[14] = fetch_pc + static_cast<uint32_t>(upper);
        cpu_.r[15] = next_pc;
        return true;
    }
    case ThumbOp::BlSuffix: {
        const uint32_t lower = (instruction & 0x07FFu) << 1u;
        const uint32_t target = cpu_.r[14] + lower;
        cpu_.r[14] = next_pc | 1u;
        const uint32_t old_pc = cpu_.r[15];
        JumpTo(target & ~1u);
        RecordPcFlowEvent("THUMB.BL", old_pc, cpu_.r[15], instruction, cpu_.cpsr, cpu_.r[14], cpu_.r[13], trace_frame_);
        return true;
    }
    case ThumbOp::Unsupported:
    default:
        return HandleUnsupportedArm(UnsupportedArmClass::Thumb, next_pc);
    }
}

} // namespace emugbds::arm
