#include "emugbds/inds/DsiCrypto.h"

#include <algorithm>

// Original implementation from FIPS-197 / FIPS-180-4 and GBATEK's DSi AES
// register and eMMC encryption descriptions. No emulator implementation used.
namespace emugbds::inds::DsiCrypto {
namespace {

uint8_t Multiply(uint8_t a, uint8_t b) noexcept {
    uint8_t result = 0;
    for (int bit = 0; bit < 8; ++bit) {
        if (b & 1u) {
            result ^= a;
        }
        a = static_cast<uint8_t>((a << 1u) ^ ((a & 0x80u) ? 0x1Bu : 0u));
        b >>= 1u;
    }
    return result;
}

struct Substitutions {
    std::array<uint8_t, 256> forward{};
    std::array<uint8_t, 256> inverse{};
    std::array<uint32_t, 256> te0{};
    std::array<uint32_t, 256> te1{};
    std::array<uint32_t, 256> te2{};
    std::array<uint32_t, 256> te3{};
    Substitutions() {
        for (unsigned value = 0; value < 256; ++value) {
            uint8_t power = static_cast<uint8_t>(value);
            uint8_t reciprocal = 1;
            // a^254 is a^-1 in the AES field (and gives zero for a=0).
            for (unsigned exponent = 254; exponent; exponent >>= 1u) {
                if (exponent & 1u) {
                    reciprocal = Multiply(reciprocal, power);
                }
                power = Multiply(power, power);
            }
            uint8_t substituted = reciprocal ^ 0x63u;
            for (unsigned shift = 1; shift <= 4; ++shift) {
                substituted ^= static_cast<uint8_t>((reciprocal << shift) | (reciprocal >> (8u - shift)));
            }
            forward[value] = substituted;
            inverse[substituted] = static_cast<uint8_t>(value);
            // FIPS-197 32-bit T-tables for fast SubBytes + ShiftRows + MixColumns.
            const uint8_t s1 = substituted;
            const uint8_t s2 = Multiply(s1, 2);
            const uint8_t s3 = static_cast<uint8_t>(s2 ^ s1);
            const uint32_t t0 = (uint32_t{s2} << 24u) | (uint32_t{s1} << 16u) | (uint32_t{s1} << 8u) | uint32_t{s3};
            te0[value] = t0;
            te1[value] = (t0 >> 8u) | (t0 << 24u);
            te2[value] = (t0 >> 16u) | (t0 << 16u);
            te3[value] = (t0 >> 24u) | (t0 << 8u);
        }
    }
};

const Substitutions& Tables() {
    static const Substitutions tables;
    return tables;
}

uint32_t GetBe32(const uint8_t* p) noexcept {
    return (uint32_t{p[0]} << 24u) | (uint32_t{p[1]} << 16u) | (uint32_t{p[2]} << 8u) | uint32_t{p[3]};
}

void PutBe32(uint8_t* p, uint32_t w) noexcept {
    p[0] = static_cast<uint8_t>(w >> 24u);
    p[1] = static_cast<uint8_t>(w >> 16u);
    p[2] = static_cast<uint8_t>(w >> 8u);
    p[3] = static_cast<uint8_t>(w);
}

std::array<uint8_t, 176> ExpandBytes(const Block& key) {
    std::array<uint8_t, 176> expanded{};
    std::copy(key.begin(), key.end(), expanded.begin());
    uint8_t rc = 1;
    for (size_t at = 16; at < expanded.size(); at += 4) {
        std::array<uint8_t, 4> word{};
        std::copy_n(expanded.begin() + at - 4, 4, word.begin());
        if ((at & 15u) == 0) {
            std::rotate(word.begin(), word.begin() + 1, word.end());
            for (auto& byte : word) {
                byte = Tables().forward[byte];
            }
            word[0] ^= rc;
            rc = Multiply(rc, 2);
        }
        for (size_t i = 0; i < 4; ++i) {
            expanded[at + i] = expanded[at + i - 16] ^ word[i];
        }
    }
    return expanded;
}

void AddKey(Block& state, const std::array<uint8_t, 176>& keys, int round) {
    for (size_t i = 0; i < state.size(); ++i) {
        state[i] ^= keys[round * 16 + i];
    }
}

void ShiftRows(Block& state, bool inverse) {
    const Block before = state;
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned col = 0; col < 4; ++col) {
            state[col * 4 + row] = before[((col + (inverse ? 4 - row : row)) & 3u) * 4 + row];
        }
    }
}

void MixColumns(Block& state, bool inverse) {
    const Block before = state;
    const std::array<uint8_t, 4> factors = inverse ? std::array<uint8_t, 4>{14, 11, 13, 9} :
        std::array<uint8_t, 4>{2, 3, 1, 1};
    for (unsigned col = 0; col < 4; ++col) {
        for (unsigned row = 0; row < 4; ++row) {
            uint8_t byte = 0;
            for (unsigned i = 0; i < 4; ++i) {
                byte ^= Multiply(before[col * 4 + i], factors[(i + 4 - row) & 3u]);
            }
            state[col * 4 + row] = byte;
        }
    }
}

uint32_t Rol(uint32_t word, unsigned bits) noexcept {
    return (word << bits) | (word >> (32u - bits));
}

void PutLe32(Block& block, size_t at, uint32_t word) {
    for (unsigned i = 0; i < 4; ++i) {
        block[at + i] = static_cast<uint8_t>(word >> (i * 8));
    }
}

uint32_t GetLe32(const uint8_t* bytes) {
    uint32_t word = 0;
    for (unsigned i = 0; i < 4; ++i) {
        word |= uint32_t{bytes[i]} << (i * 8);
    }
    return word;
}

} // namespace

Block Reverse(const Block& block) noexcept {
    Block reversed{};
    std::reverse_copy(block.begin(), block.end(), reversed.begin());
    return reversed;
}

AesKeySchedule ExpandKey(const Block& key) noexcept {
    const auto& sbox = Tables().forward;
    AesKeySchedule out{};
    for (size_t i = 0; i < 4; ++i) {
        out.rk[i] = GetBe32(key.data() + i * 4);
    }
    uint8_t rc = 1;
    for (size_t i = 4; i < 44; ++i) {
        uint32_t temp = out.rk[i - 1];
        if ((i & 3u) == 0) {
            temp = (uint32_t{sbox[(temp >> 16u) & 0xFFu]} << 24u) |
                   (uint32_t{sbox[(temp >> 8u) & 0xFFu]} << 16u) |
                   (uint32_t{sbox[temp & 0xFFu]} << 8u) |
                   uint32_t{sbox[(temp >> 24u) & 0xFFu]};
            temp ^= uint32_t{rc} << 24u;
            rc = Multiply(rc, 2);
        }
        out.rk[i] = out.rk[i - 4] ^ temp;
    }
    return out;
}

Block EncryptBlock(const AesKeySchedule& schedule, const Block& input) noexcept {
    const auto& t = Tables();
    const auto& rk = schedule.rk;
    uint32_t s0 = GetBe32(input.data() + 0) ^ rk[0];
    uint32_t s1 = GetBe32(input.data() + 4) ^ rk[1];
    uint32_t s2 = GetBe32(input.data() + 8) ^ rk[2];
    uint32_t s3 = GetBe32(input.data() + 12) ^ rk[3];

    for (size_t r = 1; r <= 9; ++r) {
        const uint32_t t0 = t.te0[(s0 >> 24u) & 0xFFu] ^ t.te1[(s1 >> 16u) & 0xFFu] ^ t.te2[(s2 >> 8u) & 0xFFu] ^ t.te3[s3 & 0xFFu] ^ rk[r * 4 + 0];
        const uint32_t t1 = t.te0[(s1 >> 24u) & 0xFFu] ^ t.te1[(s2 >> 16u) & 0xFFu] ^ t.te2[(s3 >> 8u) & 0xFFu] ^ t.te3[s0 & 0xFFu] ^ rk[r * 4 + 1];
        const uint32_t t2 = t.te0[(s2 >> 24u) & 0xFFu] ^ t.te1[(s3 >> 16u) & 0xFFu] ^ t.te2[(s0 >> 8u) & 0xFFu] ^ t.te3[s1 & 0xFFu] ^ rk[r * 4 + 2];
        const uint32_t t3 = t.te0[(s3 >> 24u) & 0xFFu] ^ t.te1[(s0 >> 16u) & 0xFFu] ^ t.te2[(s1 >> 8u) & 0xFFu] ^ t.te3[s2 & 0xFFu] ^ rk[r * 4 + 3];
        s0 = t0; s1 = t1; s2 = t2; s3 = t3;
    }

    const auto& sb = t.forward;
    Block out{};
    PutBe32(out.data() + 0, ((uint32_t{sb[(s0 >> 24u) & 0xFFu]} << 24u) | (uint32_t{sb[(s1 >> 16u) & 0xFFu]} << 16u) |
                             (uint32_t{sb[(s2 >> 8u) & 0xFFu]} << 8u) | uint32_t{sb[s3 & 0xFFu]}) ^ rk[40]);
    PutBe32(out.data() + 4, ((uint32_t{sb[(s1 >> 24u) & 0xFFu]} << 24u) | (uint32_t{sb[(s2 >> 16u) & 0xFFu]} << 16u) |
                             (uint32_t{sb[(s3 >> 8u) & 0xFFu]} << 8u) | uint32_t{sb[s0 & 0xFFu]}) ^ rk[41]);
    PutBe32(out.data() + 8, ((uint32_t{sb[(s2 >> 24u) & 0xFFu]} << 24u) | (uint32_t{sb[(s3 >> 16u) & 0xFFu]} << 16u) |
                             (uint32_t{sb[(s0 >> 8u) & 0xFFu]} << 8u) | uint32_t{sb[s1 & 0xFFu]}) ^ rk[42]);
    PutBe32(out.data() + 12, ((uint32_t{sb[(s3 >> 24u) & 0xFFu]} << 24u) | (uint32_t{sb[(s0 >> 16u) & 0xFFu]} << 16u) |
                              (uint32_t{sb[(s1 >> 8u) & 0xFFu]} << 8u) | uint32_t{sb[s2 & 0xFFu]}) ^ rk[43]);
    return out;
}

Block EncryptBlock(const Block& key, const Block& input) {
    return EncryptBlock(ExpandKey(key), input);
}

Block DecryptBlock(const Block& key, const Block& input) {
    const auto keys = ExpandBytes(key);
    Block state = input;
    AddKey(state, keys, 10);
    for (int round = 9; round >= 0; --round) {
        ShiftRows(state, true);
        for (auto& byte : state) {
            byte = Tables().inverse[byte];
        }
        AddKey(state, keys, round);
        if (round > 0) {
            MixColumns(state, true);
        }
    }
    return state;
}

void AddCounter(Block& counter, uint64_t blocks) noexcept {
    for (size_t i = counter.size(); i-- > 0;) {
        const uint64_t sum = counter[i] + (blocks & 0xFFu);
        counter[i] = static_cast<uint8_t>(sum);
        blocks = (blocks >> 8u) + (sum >> 8u);
    }
}

void CryptCtr(const Block& key, Block counter, const uint8_t* input, uint8_t* output, size_t size) {
    const auto schedule = ExpandKey(key);
    for (size_t at = 0; at < size;) {
        const Block stream = EncryptBlock(schedule, counter);
        const size_t count = std::min<size_t>(16, size - at);
        for (size_t i = 0; i < count; ++i) {
            output[at + i] = input[at + i] ^ stream[i];
        }
        at += count;
        AddCounter(counter, 1);
    }
}

void CryptCtrDsi(const Block& key, Block counter, const uint8_t* input, uint8_t* output, size_t size) {
    const auto schedule = ExpandKey(Reverse(key));
    counter = Reverse(counter);
    for (size_t at = 0; at < size;) {
        const Block stream = Reverse(EncryptBlock(schedule, counter));
        const size_t count = std::min<size_t>(16, size - at);
        for (size_t i = 0; i < count; ++i) {
            output[at + i] = input[at + i] ^ stream[i];
        }
        at += count;
        AddCounter(counter, 1);
    }
}

Digest Sha1(const uint8_t* bytes, size_t size) {
    std::array<uint32_t, 5> hash{0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    // Generate padding a block at a time so hashing a NAND-sized input needs no copy.
    const size_t blocks = size / 64 + ((size % 64) < 56 ? 1 : 2);
    for (size_t block = 0; block < blocks; ++block) {
        std::array<uint32_t, 80> words{};
        for (size_t i = 0; i < 64; ++i) {
            const size_t at = block * 64 + i;
            uint8_t byte = at < size ? bytes[at] : at == size ? 0x80u : 0u;
            if (block == blocks - 1 && i >= 56) {
                byte = static_cast<uint8_t>((uint64_t{size} * 8u) >> ((63 - i) * 8));
            }
            words[i / 4] |= uint32_t{byte} << ((3 - i % 4) * 8);
        }
        for (size_t i = 16; i < 80; ++i) {
            words[i] = Rol(words[i - 3] ^ words[i - 8] ^ words[i - 14] ^ words[i - 16], 1);
        }
        auto work = hash;
        for (unsigned i = 0; i < 80; ++i) {
            const uint32_t function = i < 20 ? (work[1] & work[2]) | (~work[1] & work[3]) :
                i < 40 || i >= 60 ? work[1] ^ work[2] ^ work[3] :
                (work[1] & work[2]) | (work[1] & work[3]) | (work[2] & work[3]);
            const uint32_t constant = i < 20 ? 0x5A827999u : i < 40 ? 0x6ED9EBA1u : i < 60 ? 0x8F1BBCDCu : 0xCA62C1D6u;
            const uint32_t next = Rol(work[0], 5) + function + work[4] + constant + words[i];
            work = {next, work[0], Rol(work[1], 30), work[2], work[3]};
        }
        for (size_t i = 0; i < 5; ++i) {
            hash[i] += work[i];
        }
    }
    Digest result{};
    for (size_t i = 0; i < result.size(); ++i) {
        result[i] = static_cast<uint8_t>(hash[i / 4] >> ((3 - i % 4) * 8));
    }
    return result;
}

Block ScrambleKey(const Block& x, const Block& y) noexcept {
    constexpr Block constant{0x79, 0x3E, 0x4F, 0x1A, 0x5F, 0x0F, 0x68, 0x2A, 0x58, 0x02, 0x59, 0x29, 0x4E, 0xFB, 0xFE, 0xFF};
    Block sum{}, result{};
    unsigned carry = 0;
    for (size_t i = 0; i < 16; ++i) {
        carry += (x[i] ^ y[i]) + constant[i];
        sum[i] = static_cast<uint8_t>(carry);
        carry >>= 8u;
    }
    for (unsigned bit = 0; bit < 128; ++bit) {
        const unsigned source = (bit + 128 - 42) % 128;
        result[bit / 8] |= static_cast<uint8_t>(((sum[source / 8] >> (source % 8)) & 1u) << (bit % 8));
    }
    return result;
}

NandKeys DeriveNandKeys(const ConsoleId& console, const Block& cid) {
    Block x{}, y{};
    const uint32_t low = GetLe32(console.data());
    const uint32_t high = GetLe32(console.data() + 4);
    PutLe32(x, 0, low);
    PutLe32(x, 4, low ^ 0x24EE6906u);
    PutLe32(x, 8, high ^ 0xE65B601Du);
    PutLe32(x, 12, high);
    PutLe32(y, 0, 0x0AB9DC76u);
    PutLe32(y, 4, 0xBD4DC4D3u);
    PutLe32(y, 8, 0x202DDD1Du);
    PutLe32(y, 12, 0xE1A00005u);
    NandKeys result;
    result.key_x = x;
    result.key_y = y;
    result.key = ScrambleKey(x, y);
    const Digest digest = Sha1(cid.data(), cid.size());
    // BIOS copies the digest without swapping bytes into its little-endian IV.
    std::copy_n(digest.begin(), 16, result.iv.begin());
    return result;
}

} // namespace emugbds::inds::DsiCrypto
