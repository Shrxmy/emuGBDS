#include "emugbds/core/CheatEngine.h"
#include "emugbds/core/SaveFile.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <utility>

namespace emugbds::core {
namespace {

bool ParseHex32(const std::string& s, uint32_t& out) {
    if (s.empty() || s.size() > 8u) return false;
    uint32_t val = 0u;
    for (char c : s) {
        val <<= 4u;
        if (c >= '0' && c <= '9') val |= static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') val |= static_cast<uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') val |= static_cast<uint32_t>(c - 'A' + 10);
        else return false;
    }
    out = val;
    return true;
}

std::string Trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    size_t start = 0u;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    return s.substr(start);
}

struct CodePair {
    uint32_t a = 0u;
    uint32_t b = 0u;
    size_t b_digits = 0u;
    bool valid = true; // false: malformed, but it keeps its place, so a condition before it does not skip the wrong line
    size_t a_digits = 0u;
    std::optional<GbRomPatch> gb_patch;
    bool ar3 = false;
    size_t payload = 0u;
};

std::optional<GbRomPatch> ParseGameGenie(std::string code) {
    if ((code.size() == 7u || code.size() == 11u) && code[3] == '-' &&
        (code.size() == 7u || code[7] == '-')) {
        if (code.size() == 11u) code.erase(7u, 1u);
        code.erase(3u, 1u);
    }
    if (code.size() != 6u && code.size() != 9u) return std::nullopt;
    uint32_t digits = 0u;
    if (!ParseHex32(code.substr(0u, 6u), digits)) return std::nullopt;
    const uint32_t address = ((digits >> 4u) & 0x0FFFu) | (((digits & 0xFu) ^ 0xFu) << 12u);
    if (address >= 0x8000u) return std::nullopt;
    GbRomPatch patch{static_cast<uint16_t>(address), static_cast<uint8_t>(digits >> 16u), 0u, code.size() == 9u};
    if (patch.has_compare) {
        uint32_t tail = 0u;
        if (!ParseHex32(code.substr(6u), tail)) return std::nullopt;
        // Note: Game Genie hardware rejects (G ^ H) in 1..7; commercial codes almost always use 8.
        // Also yes, rotating right by 2 and XORing with 0xBA is genuinely what the real cart did haha.
        const uint32_t check = (tail >> 8u) ^ ((tail >> 4u) & 0xFu);
        if (check > 0u && check < 8u) return std::nullopt;
        const uint32_t encoded = ((tail >> 4u) & 0xF0u) | (tail & 0xFu);
        patch.compare = static_cast<uint8_t>(((encoded >> 2u) | (encoded << 6u)) ^ 0xBAu);
    }
    return patch;
}

enum class GbaFormat { Auto, EncryptedAr3, RawAr3 };

void DecodeAr3(CodePair& pair) {
    // 32-round TEA decrypt for GBA AR v3 (standard initial seeds from GBATEK).
    // TODO: support custom-seed AR v3 master codes if anyone actually runs into one in the wild.
    constexpr uint32_t step = 0x9E3779B9u;
    const auto mix = [](uint32_t word, uint32_t sum, uint32_t left, uint32_t right) {
        return ((word << 4u) + left) ^ (word + sum) ^ ((word >> 5u) + right);
    };
    for (uint32_t sum = 32u * step; sum != 0u; sum -= step) {
        pair.b -= mix(pair.a, sum, 0xC0EFAAD5u, 0x42712C57u);
        pair.a -= mix(pair.b, sum, 0x7AA9648Fu, 0x7FAE6994u);
    }
}

bool IsLegacyGba(const CodePair& pair) {
    switch (pair.a >> 24u) {
    case 0x00: case 0x01: case 0x02: case 0x03: case 0x04:
    case 0x22: case 0x23: case 0x32: case 0x33:
    case 0x42: case 0x43: case 0x72: case 0x73:
    case 0x82: case 0x83: case 0xD0:
        return true;
    default:
        return pair.a == 0xDEADFACEu;
    }
}

uint32_t Ar3Address(uint32_t word) {
    return ((word & 0x00300000u) << 4u) | (word & 0x000FFFFFu);
}

bool IsGbaRam(uint32_t address) {
    return (address >> 24u) == 0x02u || (address >> 24u) == 0x03u;
}

bool IsAr3Slide(const CodePair& pair) {
    const uint32_t type = pair.b >> 24u;
    return pair.a == 0u && (type == 0x80u || type == 0x82u || type == 0x84u);
}

bool IsAr3DevicePatch(const CodePair& pair) {
    // These cartridge-device operations use a second pair even in the absence of the device.
    const uint32_t type = pair.b >> 24u;
    return pair.a == 0u && type >= 0x10u && type <= 0x1Eu && (type & 1u) == 0u;
}

bool IsAr3Control(const CodePair& pair) {
    return pair.a == 0u && (pair.b == 0u || pair.b == 0x40000000u || pair.b == 0x60000000u);
}

bool IsAr3Metadata(const CodePair& pair) {
    if (pair.b == 0x001DC0DEu) {
        bool game_id = true;
        for (unsigned shift = 0u; shift < 32u; shift += 8u) {
            const uint8_t ch = static_cast<uint8_t>(pair.a >> shift);
            game_id &= (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
        }
        if (game_id) return true;
    }
    return ((pair.a >> 24u) == 0xC4u && pair.b <= 0xFFFFu) ||
        (pair.a == 0xDEADFACEu && pair.b <= 0xFFFFu);
}

bool IsAr3RamCode(const CodePair& pair) {
    if (!IsGbaRam(Ar3Address(pair.a)) || (pair.a & 0x01C00000u) != 0u) return false;
    const unsigned type = (pair.a >> 27u) & 7u;
    const unsigned size = (pair.a >> 25u) & 3u;
    const unsigned sub = pair.a >> 30u;
    return type != 0u || (size < 3u && sub < 3u);
}

void PrepareGba(std::vector<CodePair>& pairs, GbaFormat format) {
    for (size_t i = 0u; i < pairs.size(); ++i) {
        CodePair& pair = pairs[i];
        if (!pair.valid) continue;
        const bool wide = pair.a_digits == 8u && pair.b_digits == 8u;
        // An untagged pair matching an existing RAM or CodeBreaker form keeps that meaning.
        // AR3 and AR3RAW select one format for the whole entry, including slide data.
        if (format == GbaFormat::Auto && IsLegacyGba(pair)) {
            if ((pair.a >> 28u) == 4u) {
                if (i + 1u < pairs.size()) pair.payload = 1u;
                if (!pair.payload || !pairs[i + 1u].valid) pair.valid = false;
                i += pair.payload;
            }
            continue;
        }
        pair.valid = wide;
        if (!wide) continue;
        pair.ar3 = true;
        if (format != GbaFormat::RawAr3) DecodeAr3(pair);
        if (format != GbaFormat::RawAr3 && pair.a == 0xDEADFACEu && pair.b <= 0xFFFFu) {
            // Following codes use new seeds. Only the standard initial seeds are supported.
            std::for_each(pairs.begin() + static_cast<std::ptrdiff_t>(i), pairs.end(),
                [](CodePair& line) { line.valid = false; });
            break;
        }
        if (IsAr3DevicePatch(pair)) {
            pair.valid = false;
            if (i + 1u < pairs.size()) {
                pair.payload = 1u;
                pairs[++i].valid = false;
            }
        } else if (IsAr3Slide(pair)) {
            if (i + 1u < pairs.size()) pair.payload = 1u;
            pair.valid = IsGbaRam(Ar3Address(pair.b)) && (pair.b & 0x01C00000u) == 0u;
            if (!pair.payload) {
                pair.valid = false;
                continue;
            }
            CodePair& data = pairs[++i];
            data.valid = data.valid && data.a_digits == 8u && data.b_digits == 8u && pair.valid;
            pair.valid = data.valid;
            if (data.valid && format != GbaFormat::RawAr3) DecodeAr3(data);
        } else {
            pair.valid = IsAr3Control(pair) || IsAr3Metadata(pair) || IsAr3RamCode(pair);
        }
    }
}

// An Action Replay patch block (E) is only usable with all the data lines it announces.
void RejectBrokenPatches(std::vector<CodePair>& pairs) {
    for (size_t i = 0u; i < pairs.size(); ++i) {
        if (!pairs[i].valid || (pairs[i].a >> 28u) != 0xEu) continue;
        const size_t left = pairs.size() - i - 1u;
        const size_t announced = pairs[i].b / 8u + (pairs[i].b % 8u != 0u ? 1u : 0u);
        const auto first = pairs.begin() + static_cast<std::ptrdiff_t>(i);
        const auto last = first + static_cast<std::ptrdiff_t>(1u + std::min(announced, left));
        if (announced > left || !std::all_of(first, last, [](const CodePair& p) { return p.valid; })) {
            std::for_each(first, last, [](CodePair& p) { p.valid = false; });
        }
        i += std::min(announced, left);
    }
}

std::vector<CodePair> ParsePairs(EmuMode mode, const std::string& code) {
    std::vector<CodePair> pairs;
    GbaFormat gba_format = GbaFormat::Auto;
    std::istringstream in(code);
    std::string line;
    while (std::getline(in, line)) {
        // Strip comments starting with # or //
        if (const size_t hash = line.find('#'); hash != std::string::npos) line.resize(hash);
        if (const size_t slash = line.find("//"); slash != std::string::npos) line.resize(slash);
        line = Trim(line);
        if (line.empty()) continue;

        if (mode == EmuMode::GBA && pairs.empty() && (line == "AR3" || line == "AR3RAW")) {
            gba_format = line == "AR3" ? GbaFormat::EncryptedAr3 : GbaFormat::RawAr3;
            continue;
        }
        if (mode == EmuMode::GB) {
            if (auto patch = ParseGameGenie(line)) {
                pairs.emplace_back().gb_patch = patch;
                continue;
            }
        }

        // Support "AAAA:VV" or "AAAAAAAA VVVVVVVV" or single 8-hex "01XXYYYY" (GB GameShark)
        std::replace(line.begin(), line.end(), ':', ' ');
        std::istringstream ls(line);
        std::string tok1, tok2, extra;
        uint32_t a = 0u, b = 0u;
        ls >> tok1 >> tok2 >> extra;
        const bool hex1 = ParseHex32(tok1, a);
        const bool hex2 = ParseHex32(tok2, b);
        if (!hex1 && !(tok1.size() >= 8u && hex2)) continue; // a title or other text, not a code with a typo
        CodePair pair{};
        pair.a = a;
        pair.a_digits = tok1.size();
        if (!tok2.empty()) {
            pair.valid = hex1 && hex2 && extra.empty();
            pair.b = b;
            pair.b_digits = tok2.size();
            if (mode == EmuMode::GB) pair.valid = pair.valid && a <= 0xFFFFu && tok2.size() <= 2u;
        } else {
            // GameShark 01XXYYYY (WRAM/cart RAM) or GBC banked WRAM 90..97XXYYYY. Only the GB has codes of one part.
            const uint8_t type = static_cast<uint8_t>(a >> 24u);
            const uint32_t address = ((a & 0xFFu) << 8u) | ((a >> 8u) & 0xFFu);
            const bool gb_ram = type == 0x01u && address >= 0xA000u && address <= 0xDFFFu;
            const bool gbc_bank = type >= 0x90u && type <= 0x97u && address >= 0xC000u && address <= 0xDFFFu;
            pair.valid = mode == EmuMode::GB && tok1.size() == 8u && (gb_ram || gbc_bank);
        }
        pairs.push_back(pair);
    }
    if (mode == EmuMode::DS) RejectBrokenPatches(pairs);
    if (mode == EmuMode::GBA) PrepareGba(pairs, gba_format);
    return pairs;
}

void ApplyGb(const std::vector<CodePair>& pairs, const CheatMemory& mem) {
    for (const CodePair& p : pairs) {
        if (!p.valid || p.gb_patch) continue;
        if (p.b_digits == 0u) {
            // GameShark GB/GBC: 01XXYYYY or GBC banked WRAM 9xXXYYYY (low 16 bits = little-endian addr)
            const uint8_t type = static_cast<uint8_t>((p.a >> 24u) & 0xFFu);
            const uint8_t value = static_cast<uint8_t>((p.a >> 16u) & 0xFFu);
            const uint16_t lo = static_cast<uint16_t>(p.a & 0xFFu);
            const uint16_t hi = static_cast<uint16_t>((p.a >> 8u) & 0xFFu);
            const uint16_t addr = static_cast<uint16_t>((lo << 8u) | hi);
            if (type >= 0x90u && type <= 0x97u && addr >= 0xD000u && addr <= 0xDFFFu) {
                const uint8_t prev_svbk = mem.read8(0xFF70u);
                mem.write8(0xFF70u, static_cast<uint8_t>(type & 0x07u));
                mem.write8(addr, value);
                mem.write8(0xFF70u, prev_svbk);
            } else {
                mem.write8(addr, value);
            }
        } else if (p.a <= 0xFFFFu && p.b_digits <= 2u) {
            mem.write8(p.a, static_cast<uint8_t>(p.b & 0xFFu));
        }
    }
}

uint32_t ReadGbaRam(const CheatMemory& mem, uint32_t address, unsigned width) {
    if (width == 1u) return mem.read8(address);
    if (width == 2u) return mem.read16(address & ~1u);
    return mem.read32(address & ~3u);
}

void WriteGbaRam(const CheatMemory& mem, uint32_t address, unsigned width, uint32_t value) {
    if (!IsGbaRam(address)) return;
    if (width == 1u) mem.write8(address, static_cast<uint8_t>(value));
    else if (width == 2u) mem.write16(address & ~1u, static_cast<uint16_t>(value));
    else mem.write32(address & ~3u, value);
}

bool TestAr3Condition(const CodePair& pair, const CheatMemory& mem) {
    const unsigned size = (pair.a >> 25u) & 3u;
    if (size == 3u) return false;
    constexpr uint32_t masks[] = {0xFFu, 0xFFFFu, 0xFFFFFFFFu};
    const uint32_t value = ReadGbaRam(mem, Ar3Address(pair.a), 1u << size);
    const uint32_t expected = pair.b & masks[size];
    const uint32_t sign = (masks[size] >> 1u) + 1u;
    switch ((pair.a >> 27u) & 7u) {
    case 1: return value == expected;
    case 2: return value != expected;
    case 3: return (value ^ sign) < (expected ^ sign);
    case 4: return (value ^ sign) > (expected ^ sign);
    case 5: return value < expected;
    case 6: return value > expected;
    case 7: return (value & expected) != 0u;
    default: return false;
    }
}

constexpr uint32_t kMaxCheatBytesPerEntry = 65536u;

void WriteAr3(const CodePair& pair, const CodePair* payload, const CheatMemory& mem, uint32_t& byte_budget) {
    if (byte_budget == 0u) return;
    if (payload) {
        const unsigned width = 1u << ((pair.b >> 25u) & 3u);
        uint32_t address = Ar3Address(pair.b);
        uint32_t value = payload->a;
        const uint32_t stride = (payload->b & 0xFFFFu) * width;
        const uint32_t increment = payload->b >> 24u;
        const unsigned count = (payload->b >> 16u) & 0xFFu;
        for (unsigned n = 0u; n < count && byte_budget >= width; ++n, address += stride, value += increment) {
            WriteGbaRam(mem, address, width, value);
            byte_budget -= width;
        }
        return;
    }

    uint32_t address = Ar3Address(pair.a);
    const unsigned width = 1u << ((pair.a >> 25u) & 3u);
    const uint32_t extra = width < 4u ? pair.b >> (width * 8u) : 0u;
    switch (pair.a >> 30u) {
    case 0: {
        // RAM is mirrored within each region, so a fill can visit at most one physical RAM bank.
        const unsigned bytes = (address >> 24u) == 0x02u ? 0x40000u : 0x8000u;
        const uint32_t count = std::min({extra + 1u, bytes / width, byte_budget / width});
        for (uint32_t n = 0u; n < count; ++n, address += width) {
            WriteGbaRam(mem, address, width, pair.b);
        }
        byte_budget -= count * width;
        break;
    }
    case 1:
        if (byte_budget >= width) {
            WriteGbaRam(mem, mem.read32(address & ~3u) + extra * width, width, pair.b);
            byte_budget -= width;
        }
        break;
    case 2:
        if (byte_budget >= width) {
            WriteGbaRam(mem, address, width, ReadGbaRam(mem, address, width) + pair.b);
            byte_budget -= width;
        }
        break;
    }
}

void ApplyGba(const std::vector<CodePair>& pairs, const CheatMemory& mem) {
    struct ConditionalBlock { bool parent_passed; bool passed; bool in_else; };
    std::vector<ConditionalBlock> blocks;
    size_t skip = 0u;
    uint32_t byte_budget = kMaxCheatBytesPerEntry;
    for (size_t i = 0u; i < pairs.size() && byte_budget > 0u; ++i) {
        const CodePair& p = pairs[i];
        i += p.payload;
        if (skip != 0u) {
            --skip;
            continue;
        }
        if (!p.valid) continue;
        const bool active = blocks.empty() || (blocks.back().parent_passed && blocks.back().passed);
        if (p.ar3) {
            if (IsAr3Control(p)) {
                if (p.b == 0u) break;
                if (blocks.empty()) continue;
                if (p.b == 0x40000000u) blocks.pop_back();
                else if (!blocks.back().in_else) {
                    blocks.back().passed = !blocks.back().passed;
                    blocks.back().in_else = true;
                }
            } else if (IsAr3Metadata(p)) {
                // ID, hook and seed records never write emulated RAM.
                continue;
            } else if (!p.payload && ((p.a >> 27u) & 7u) != 0u) {
                const unsigned action = p.a >> 30u;
                const bool pass = active && TestAr3Condition(p, mem);
                if (action == 2u) blocks.push_back({active, pass, false});
                else if (active && !pass) {
                    if (action == 3u) break;
                    skip = action + 1u;
                }
            } else if (active) {
                WriteAr3(p, p.payload ? &pairs[i] : nullptr, mem, byte_budget);
            }
            continue;
        }
        if (!active) continue;
        if (p.a == 0xDEADFACEu) continue; // CodeBreaker encryption seed (no-op for decrypted codes)
        const uint8_t op = static_cast<uint8_t>(p.a >> 24u);
        const uint32_t addr = 0x02000000u | (p.a & 0x01FFFFFFu);
        if (op == 0x02u || op == 0x03u) {
            // Direct RAM address (02xxxxxx EWRAM or 03xxxxxx IWRAM)
            if (p.b_digits <= 2u) mem.write8(p.a, static_cast<uint8_t>(p.b));
            else if (p.b_digits <= 4u) mem.write16(p.a & ~1u, static_cast<uint16_t>(p.b));
            else mem.write32(p.a & ~3u, p.b);
        } else if (op == 0x00u) {
            // CodeBreaker enable/master code (0000xxxx yyyy) is a ROM hook on real hardware: never write to RAM.
            if ((p.a >> 16u) == 0u) continue;
            mem.write8(addr, static_cast<uint8_t>(p.b));
        } else if (op == 0x01u || op == 0x32u || op == 0x33u || op == 0x82u || op == 0x83u) {
            const uint32_t target = (op == 0x01u) ? addr : ((op & 0x0Fu) << 24u) | (p.a & 0x00FFFFFFu);
            if (op == 0x32u || op == 0x33u) mem.write8(target, static_cast<uint8_t>(p.b));
            else mem.write16(target & ~1u, static_cast<uint16_t>(p.b));
        } else if (op == 0x04u || op == 0x22u || op == 0x23u) {
            const uint32_t target = (op == 0x04u) ? addr : ((op & 0x0Fu) << 24u) | (p.a & 0x00FFFFFFu);
            mem.write32(target & ~3u, p.b);
        } else if (op == 0x42u || op == 0x43u) {
            // CodeBreaker 2-line 16-bit slide code: 4AAAAAAA YYYY / XXXXCCCC IIII
            const CodePair& data = pairs[i];
            uint32_t target = ((op & 0x0Fu) << 24u) | (p.a & 0x00FFFFFFu);
            uint16_t value = static_cast<uint16_t>(p.b);
            const uint16_t inc = static_cast<uint16_t>(data.a >> 16u);
            const uint32_t count = std::min<uint32_t>(data.a & 0xFFFFu, 2048u);
            const uint32_t stride = data.b & 0xFFFFu;
            for (uint32_t k = 0u; k < count; ++k) {
                mem.write16(target & ~1u, value);
                target += stride;
                value = static_cast<uint16_t>(value + inc);
            }
        } else if (op == 0xD0u || op == 0x72u || op == 0x73u) {
            // 16-bit equality conditional: skip next line if [target] != p.b
            const uint32_t target = (op == 0xD0u) ? (0x02000000u | (p.a & 0x01FFFFFFu)) : ((op & 0x0Fu) << 24u) | (p.a & 0x00FFFFFFu);
            if (mem.read16(target & ~1u) != static_cast<uint16_t>(p.b)) {
                skip = 1u;
            }
        }
    }
}

void ApplyDsAr(const std::vector<CodePair>& pairs, const CheatMemory& mem) {
    uint32_t offset = 0u;
    uint32_t data_reg = 0u;
    uint32_t cond_stack = 0u; // bitmask: 1 = false/skipping at depth
    int cond_depth = 0;
    size_t loop_start = 0u;
    uint32_t loop_count = 0u;
    int loop_cond_depth = 0;
    bool in_loop = false;
    uint32_t exec_budget = 4096u; // guard against infinite loops
    uint32_t byte_budget = kMaxCheatBytesPerEntry;

    const auto skipping = [&]() { return cond_stack != 0u; };
    const auto push_cond = [&](bool pass) {
        if (cond_depth < 31) {
            if (!pass) cond_stack |= (1u << cond_depth);
            ++cond_depth;
        }
    };

    for (size_t i = 0u; i < pairs.size() && exec_budget > 0u; ++i, --exec_budget) {
        if (!pairs[i].valid) continue;
        const uint32_t a = pairs[i].a;
        const uint32_t b = pairs[i].b;
        const uint8_t op = static_cast<uint8_t>(a >> 28u);
        const uint32_t addr = a & 0x0FFFFFFFu;

        if (op == 0xDu) {
            const uint8_t sub = static_cast<uint8_t>((a >> 24u) & 0x0Fu);
            if (sub == 0x0u) { // D0: end-if
                if (cond_depth > 0) {
                    --cond_depth;
                    cond_stack &= ~(1u << cond_depth);
                }
                continue;
            }
            if (sub == 0x1u) { // D1: end-loop
                if (in_loop) {
                    if (loop_count > 0u) {
                        --loop_count;
                        i = loop_start;
                        cond_depth = loop_cond_depth;
                        cond_stack &= (cond_depth >= 31 ? 0xFFFFFFFFu : ((1u << cond_depth) - 1u));
                    } else {
                        in_loop = false;
                    }
                }
                continue;
            }
            if (sub == 0x2u) { // D2: end-all / reset registers
                if (in_loop && loop_count > 0u) {
                    --loop_count;
                    i = loop_start;
                    cond_depth = loop_cond_depth;
                    cond_stack &= (cond_depth >= 31 ? 0xFFFFFFFFu : ((1u << cond_depth) - 1u));
                } else {
                    in_loop = false;
                    cond_depth = 0;
                    cond_stack = 0u;
                    offset = 0u;
                    data_reg = 0u;
                }
                continue;
            }
            if (skipping()) continue;
            switch (sub) {
            case 0x3u: offset = b; break;
            case 0x4u: data_reg += b; break;
            case 0x5u: data_reg = b; break;
            case 0x6u: mem.write32((b + offset) & ~3u, data_reg); offset += 4u; break;
            case 0x7u: mem.write16((b + offset) & ~1u, static_cast<uint16_t>(data_reg)); offset += 2u; break;
            case 0x8u: mem.write8(b + offset, static_cast<uint8_t>(data_reg)); offset += 1u; break;
            case 0x9u: data_reg = mem.read32((b + offset) & ~3u); break;
            case 0xAu: data_reg = mem.read16((b + offset) & ~1u); break;
            case 0xBu: data_reg = mem.read8(b + offset); break;
            case 0xCu: offset += b; break;
            default: break;
            }
            continue;
        }

        // Conditionals (3..A) always push onto cond_stack so D0/D2 stays balanced.
        if (op >= 0x3u && op <= 0xAu) {
            if (skipping()) {
                push_cond(false);
                continue;
            }
            const uint32_t target = (addr == 0u ? offset : addr);
            if (op <= 0x6u) {
                const uint32_t cur = mem.read32(target & ~3u);
                const bool pass = (op == 0x3u) ? (b > cur) : (op == 0x4u) ? (b < cur) : (op == 0x5u) ? (b == cur) : (b != cur);
                push_cond(pass);
            } else {
                const uint16_t mask = static_cast<uint16_t>(~(b >> 16u));
                const uint16_t cur = static_cast<uint16_t>(mem.read16(target & ~1u) & mask);
                const uint16_t cmp = static_cast<uint16_t>(b & 0xFFFFu);
                const bool pass = (op == 0x7u) ? (cmp > cur) : (op == 0x8u) ? (cmp < cur) : (op == 0x9u) ? (cmp == cur) : (cmp != cur);
                push_cond(pass);
            }
            continue;
        }

        if (op == 0xEu) {
            // Direct patch block: writes `b` bytes from subsequent code pairs to `addr + offset`.
            const size_t data_lines = (static_cast<size_t>(b) + 7u) / 8u;
            if (!skipping() && byte_budget > 0u) {
                uint32_t dst = addr + offset;
                uint32_t rem = std::min(b, byte_budget);
                byte_budget -= rem;
                for (size_t k = 0u; k < data_lines && i + 1u + k < pairs.size() && rem > 0u; ++k) {
                    const uint32_t words[2] = {pairs[i + 1u + k].a, pairs[i + 1u + k].b};
                    for (int w = 0; w < 2 && rem > 0u; ++w) {
                        for (int byte = 0; byte < 4 && rem > 0u; ++byte, --rem, ++dst) {
                            mem.write8(dst, static_cast<uint8_t>((words[w] >> (byte * 8)) & 0xFFu));
                        }
                    }
                }
            }
            i += data_lines;
            continue;
        }

        if (skipping()) continue;

        switch (op) {
        case 0x0u: mem.write32((addr + offset) & ~3u, b); break;
        case 0x1u: mem.write16((addr + offset) & ~1u, static_cast<uint16_t>(b)); break;
        case 0x2u: mem.write8(addr + offset, static_cast<uint8_t>(b)); break;
        case 0xBu: offset = mem.read32((addr + offset) & ~3u); break;
        case 0xCu:
            in_loop = true;
            loop_start = i;
            loop_count = b;
            loop_cond_depth = cond_depth;
            break;
        default: break;
        }
    }
}

} // namespace

std::vector<GbRomPatch> CheatEngine::GbRomPatches(const std::vector<CheatEntry>& entries) {
    std::vector<GbRomPatch> patches;
    for (const CheatEntry& entry : entries) {
        if (!entry.enabled) continue;
        for (const CodePair& p : ParsePairs(EmuMode::GB, entry.code)) {
            if (p.gb_patch) patches.push_back(*p.gb_patch);
        }
    }
    return patches;
}

std::string CheatEngine::DsiTitleFileName(uint64_t title_id) {
    std::ostringstream name;
    name << "DSi-" << std::uppercase << std::hex << std::setfill('0') << std::setw(16) << title_id << ".cht";
    return name.str();
}

void CheatEngine::Apply(EmuMode mode, const std::vector<CheatEntry>& entries, const CheatMemory& mem) {
    if (!mem.read8 || !mem.read16 || !mem.read32 || !mem.write8 || !mem.write16 || !mem.write32) {
        return;
    }
    for (const CheatEntry& entry : entries) {
        if (!entry.enabled) continue;
        const auto pairs = ParsePairs(mode, entry.code);
        if (pairs.empty()) continue;
        if (mode == EmuMode::GB) ApplyGb(pairs, mem);
        else if (mode == EmuMode::GBA) ApplyGba(pairs, mem);
        else if (mode == EmuMode::DS) ApplyDsAr(pairs, mem);
    }
}

size_t CheatEngine::ParseLineCount(EmuMode mode, const std::string& code) {
    const auto pairs = ParsePairs(mode, code);
    return static_cast<size_t>(std::count_if(pairs.begin(), pairs.end(), [](const CodePair& p) { return p.valid; }));
}

bool CheatEngine::LoadFile(const std::filesystem::path& path, std::vector<CheatEntry>& out, std::string& error) {
    out.clear();
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return true;
    std::ifstream in(path);
    if (!in.is_open()) {
        error = "Could not open cheat file: " + path.u8string();
        return false;
    }
    CheatEntry* cur = nullptr;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string trimmed = Trim(line);
        if (trimmed.empty() || trimmed[0] == ';') continue;
        if (trimmed.size() >= 2u && trimmed.front() == '[' && trimmed.back() == ']') {
            out.push_back(CheatEntry{trimmed.substr(1u, trimmed.size() - 2u), {}, true});
            cur = &out.back();
            continue;
        }
        if (cur == nullptr) continue;
        if (trimmed.rfind("enabled=", 0) == 0) {
            cur->enabled = trimmed.substr(8u) != "0";
        } else {
            if (!cur->code.empty()) cur->code.push_back('\n');
            cur->code += trimmed;
        }
    }
    return true;
}

bool CheatEngine::SaveFile(const std::filesystem::path& path, const std::vector<CheatEntry>& entries, std::string& error) {
    std::ostringstream out;
    out << "; emuGBDS cheats\n";
    for (const CheatEntry& e : entries) {
        out << "\n[" << e.name << "]\n"
            << "enabled=" << (e.enabled ? 1 : 0) << "\n";
        std::istringstream ls(e.code);
        std::string line;
        while (std::getline(ls, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const std::string t = Trim(line);
            if (!t.empty()) out << t << "\n";
        }
    }
    const std::string text = out.str();
    return WriteFileReplacing(path, {text.begin(), text.end()}, error);
}

} // namespace emugbds::core
