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
        }
    }
};

const Substitutions& Tables() {
    static const Substitutions tables;
    return tables;
}

std::array<uint8_t, 176> Expand(const Block& key) {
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

Block Encrypt(const std::array<uint8_t, 176>& keys, Block state) {
    AddKey(state, keys, 0);
    for (int round = 1; round <= 10; ++round) {
        for (auto& byte : state) {
            byte = Tables().forward[byte];
        }
        ShiftRows(state, false);
        if (round < 10) {
            MixColumns(state, false);
        }
        AddKey(state, keys, round);
    }
    return state;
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

Block EncryptBlock(const Block& key, const Block& input) {
    return Encrypt(Expand(key), input);
}

Block DecryptBlock(const Block& key, const Block& input) {
    const auto keys = Expand(key);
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
    const auto keys = Expand(key);
    for (size_t at = 0; at < size;) {
        const Block stream = Encrypt(keys, counter);
        const size_t count = std::min<size_t>(16, size - at);
        for (size_t i = 0; i < count; ++i) {
            output[at + i] = input[at + i] ^ stream[i];
        }
        at += count;
        AddCounter(counter, 1);
    }
}

void CryptCtrDsi(const Block& key, Block counter, const uint8_t* input, uint8_t* output, size_t size) {
    const auto keys = Expand(Reverse(key));
    counter = Reverse(counter);
    for (size_t at = 0; at < size;) {
        const Block stream = Reverse(Encrypt(keys, counter));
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
