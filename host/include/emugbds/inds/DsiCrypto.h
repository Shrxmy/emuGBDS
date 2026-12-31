#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace emugbds::inds::DsiCrypto {

using Block = std::array<uint8_t, 16>;
using Digest = std::array<uint8_t, 20>;
using ConsoleId = std::array<uint8_t, 8>;

struct AesKeySchedule {
    std::array<uint32_t, 44> rk{};
};

// AES blocks use the byte order printed in FIPS-197. DSi registers instead hold
// a little-endian 128-bit integer: reversing all 16 bytes converts between them.
Block Reverse(const Block& block) noexcept;
AesKeySchedule ExpandKey(const Block& key) noexcept;
Block EncryptBlock(const AesKeySchedule& schedule, const Block& input) noexcept;
Block EncryptBlock(const Block& key, const Block& input);
Block DecryptBlock(const Block& key, const Block& input);
Digest Sha1(const uint8_t* bytes, size_t size);

// Counter and key are FIPS byte order; arbitrary lengths and in-place use work.
void AddCounter(Block& counter, uint64_t blocks) noexcept;
void CryptCtr(const Block& key, Block counter, const uint8_t* input, uint8_t* output, size_t size);
// The DSi's key, counter and FIFO bytes are all little-endian 128-bit values.
// Convert each block at the boundary, including partial final FIFO blocks.
void CryptCtrDsi(const Block& key, Block counter, const uint8_t* input, uint8_t* output, size_t size);
// KeyX, KeyY and the result are little-endian 128-bit values as held in hardware.
Block ScrambleKey(const Block& x, const Block& y) noexcept;
struct NandKeys {
    Block key{};
    Block iv{};
    Block key_x{}, key_y{}; // Boot-ROM keyslot state; guests may rewrite KeyY.
};
NandKeys DeriveNandKeys(const ConsoleId& console, const Block& cid);

} // namespace emugbds::inds::DsiCrypto
