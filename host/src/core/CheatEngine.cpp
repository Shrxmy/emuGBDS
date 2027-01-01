#include "emugbds/core/CheatEngine.h"
#include "emugbds/core/SaveFile.h"

#include <algorithm>
#include <cctype>
#include <fstream>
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
};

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
    std::istringstream in(code);
    std::string line;
    while (std::getline(in, line)) {
        // Strip comments starting with # or //
        if (const size_t hash = line.find('#'); hash != std::string::npos) line.resize(hash);
        if (const size_t slash = line.find("//"); slash != std::string::npos) line.resize(slash);
        line = Trim(line);
        if (line.empty()) continue;

        // Support "AAAA:VV" or "AAAAAAAA VVVVVVVV" or single 8-hex "01XXYYYY" (GB GameShark)
        std::replace(line.begin(), line.end(), ':', ' ');
        std::istringstream ls(line);
        std::string tok1, tok2, extra;
        uint32_t a = 0u, b = 0u;
        ls >> tok1 >> tok2 >> extra;
        const bool hex1 = ParseHex32(tok1, a);
        const bool hex2 = ParseHex32(tok2, b);
        if (!hex1 && !(tok1.size() >= 8u && hex2)) continue; // a title or other text, not a code with a typo
        CodePair pair{a, 0u, 0u};
        if (!tok2.empty()) {
            pair.valid = hex1 && hex2 && extra.empty();
            pair.b = b;
            pair.b_digits = tok2.size();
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
    return pairs;
}

void ApplyGb(const std::vector<CodePair>& pairs, const CheatMemory& mem) {
    for (const CodePair& p : pairs) {
        if (!p.valid) continue;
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

void ApplyGba(const std::vector<CodePair>& pairs, const CheatMemory& mem) {
    for (size_t i = 0u; i < pairs.size(); ++i) {
        const CodePair& p = pairs[i];
        if (!p.valid) continue;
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
        } else if ((op >> 4u) == 0x4u) {
            // CodeBreaker 2-line 16-bit slide code: 4AAAAAAA YYYY / XXXXCCCC IIII
            if (i + 1u < pairs.size() && pairs[i + 1u].valid) {
                const CodePair& p2 = pairs[i + 1u];
                if (op == 0x42u || op == 0x43u) {
                    uint32_t target = ((op & 0x0Fu) << 24u) | (p.a & 0x00FFFFFFu);
                    uint16_t value = static_cast<uint16_t>(p.b);
                    const uint16_t inc = static_cast<uint16_t>(p2.a >> 16u);
                    const uint32_t count = std::min<uint32_t>(p2.a & 0xFFFFu, 2048u);
                    const uint32_t stride = p2.b & 0xFFFFu;
                    for (uint32_t k = 0u; k < count; ++k) {
                        mem.write16(target & ~1u, value);
                        target += stride;
                        value = static_cast<uint16_t>(value + inc);
                    }
                }
            }
            if (i + 1u < pairs.size()) ++i; // always consume the second slide line so it is never misread as a write
        } else if (op == 0xD0u || op == 0x72u || op == 0x73u) {
            // 16-bit equality conditional: skip next line if [target] != p.b
            const uint32_t target = (op == 0xD0u) ? (0x02000000u | (p.a & 0x01FFFFFFu)) : ((op & 0x0Fu) << 24u) | (p.a & 0x00FFFFFFu);
            if (mem.read16(target & ~1u) != static_cast<uint16_t>(p.b)) {
                ++i;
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
            if (!skipping()) {
                uint32_t dst = addr + offset;
                uint32_t rem = b;
                for (size_t k = 0u; k < data_lines && i + 1u + k < pairs.size(); ++k) {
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
