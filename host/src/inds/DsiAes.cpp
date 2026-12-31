#include "emugbds/inds/DsiAes.h"
#include "emugbds/core/StateStream.h"
#include <algorithm>

namespace emugbds::inds {
namespace {
using Block = DsiCrypto::Block;
Block Xor(Block a, const Block& b) {
    for (unsigned i = 0; i < 16; ++i) a[i] ^= b[i];
    return a;
}
void WriteBlock(Block& block, unsigned offset, uint32_t value, uint32_t mask) {
    for (unsigned i = 0; i < 4; ++i) {
        const uint8_t lane = static_cast<uint8_t>(mask >> (i * 8));
        block[offset + i] = (block[offset + i] & ~lane) | ((value >> (i * 8)) & lane);
    }
}
}

void DsiAes::Reset() { *this = {}; }

uint32_t DsiAes::ReadWord(uint32_t offset) {
    if (offset == 0) return control_ | static_cast<uint32_t>(input_.size()) |
        (static_cast<uint32_t>(output_.size()) << 5);
    if (offset != 12 || output_.empty()) return 0;
    const uint32_t word = output_.front();
    output_.pop_front();
    Process();
    return word;
}

void DsiAes::WriteWord(uint32_t offset, uint32_t value, uint32_t mask) {
    if (offset == 0) {
        const bool busy = (control_ >> 31) != 0;
        if (value & mask & (1u << 10)) input_.clear();
        if (value & mask & (1u << 11)) output_.clear();
        // While running, only enable can change. The other settings are latched.
        const uint32_t writable = mask & (busy ? 0x80000000u : 0xFC1FF000u);
        control_ = (control_ & ~writable) | (value & writable);
        if (!busy && (value & mask & (1u << 24))) {
            key_ = DsiCrypto::Reverse(keys_[(control_ >> 26) & 3][0]);
            key_schedule_ = DsiCrypto::ExpandKey(key_);
            key_schedule_valid_ = true;
        }
        if (!busy && (control_ >> 31)) Start();
    } else if (offset == 4) {
        block_count_ = (block_count_ & ~mask) | (value & mask);
    } else if (offset == 8) {
        if (input_.size() < 16) input_.push_back(value & mask);
    } else if (offset >= 0x20 && offset < 0x40) {
        WriteBlock(offset < 0x30 ? iv_ : mac_, offset & 15, value, mask);
    } else if (offset >= 0x40 && offset < 0x100) {
        const unsigned slot = (offset - 0x40) / 0x30, part = ((offset - 0x40) % 0x30) / 16;
        WriteBlock(keys_[slot][part], offset & 15, value, mask);
        if (part == 2 && (offset & 15) == 12 && mask)
            keys_[slot][0] = DsiCrypto::ScrambleKey(keys_[slot][1], keys_[slot][2]);
    }
    Process();
}

void DsiAes::Start() {
    ++operations_;
    if (!key_schedule_valid_) {
        key_schedule_ = DsiCrypto::ExpandKey(key_);
        key_schedule_valid_ = true;
    }
    control_ &= ~(1u << 21);
    const unsigned mode = (control_ >> 28) & 3;
    associated_ = mode < 2 ? block_count_ & 0xFFFFu : 0;
    payload_ = block_count_ >> 16;
    final_mac_ = false;
    counter_ = DsiCrypto::Reverse(iv_);
    if (mode < 2) {
        // The DSi fixes CCM's nonce to 12 bytes and length to three bytes.
        counter_ = {};
        counter_[0] = 2;
        for (unsigned i = 0; i < 12; ++i) counter_[i + 1] = iv_[11 - i];
        chain_ = counter_;
        const unsigned mac_size = std::max(4u, (((control_ >> 16) & 7) + 1) * 2);
        chain_[0] |= static_cast<uint8_t>(((mac_size / 2 - 1) << 3) | (associated_ ? 0x40 : 0));
        const uint32_t length = payload_ * 16;
        chain_[13] = static_cast<uint8_t>(length >> 16);
        chain_[14] = static_cast<uint8_t>(length >> 8);
        chain_[15] = static_cast<uint8_t>(length);
        chain_ = DsiCrypto::EncryptBlock(key_schedule_, chain_);
    }
}

DsiAes::Block DsiAes::Pop() {
    Block block{};
    for (unsigned word = 0; word < 4; ++word) {
        const uint32_t value = input_.front();
        input_.pop_front();
        for (unsigned byte = 0; byte < 4; ++byte) block[15 - word * 4 - byte] = static_cast<uint8_t>(value >> (byte * 8));
    }
    return block;
}
void DsiAes::Push(const Block& block) {
    for (unsigned word = 0; word < 4; ++word) {
        uint32_t value = 0;
        for (unsigned byte = 0; byte < 4; ++byte) value |= uint32_t(block[15 - word * 4 - byte]) << (byte * 8);
        output_.push_back(value);
    }
}
void DsiAes::Authenticate(const Block& block) { chain_ = DsiCrypto::EncryptBlock(key_schedule_, Xor(chain_, block)); }
DsiAes::Block DsiAes::Tag() const {
    Block initial = counter_;
    initial[13] = initial[14] = initial[15] = 0;
    Block tag = Xor(chain_, key_schedule_valid_ ? DsiCrypto::EncryptBlock(key_schedule_, initial) : DsiCrypto::EncryptBlock(key_, initial));
    const unsigned size = std::max(4u, (((control_ >> 16) & 7) + 1) * 2);
    std::fill(tag.begin() + size, tag.end(), 0);
    return tag;
}
void DsiAes::Complete() {
    control_ &= ~0x80000000u;
    irq_ |= (control_ & (1u << 30)) != 0;
}
void DsiAes::Process() {
    if (!(control_ >> 31)) return;
    const unsigned mode = (control_ >> 28) & 3;
    while (input_.size() >= 4 && (associated_ || payload_)) {
        const bool emit = !associated_ || (control_ & (1u << 19));
        if (emit && output_.size() > 12) return;
        Block block = Pop();
        if (associated_) {
            Authenticate(block);
            --associated_;
            if (emit) Push(block);
        } else {
            if (mode < 2) DsiCrypto::AddCounter(counter_, 1);
            if (!key_schedule_valid_) {
                key_schedule_ = DsiCrypto::ExpandKey(key_);
                key_schedule_valid_ = true;
            }
            const Block result = Xor(block, DsiCrypto::EncryptBlock(key_schedule_, counter_));
            if (mode < 2) Authenticate(mode == 1 ? block : result);
            else DsiCrypto::AddCounter(counter_, 1);
            Push(result);
            --payload_;
        }
    }
    if (associated_ || payload_) return;
    if (mode >= 2) { Complete(); return; }
    if (mode == 1) {
        if (output_.size() > 12) return;
        Push(Tag());
    } else {
        if (!(control_ & (1u << 20)) && input_.size() < 4) { final_mac_ = true; return; }
        const Block expected = (control_ & (1u << 20)) ? DsiCrypto::Reverse(mac_) : Pop();
        if (expected == Tag()) control_ |= 1u << 21;
    }
    final_mac_ = false;
    Complete();
}

bool DsiAes::InputRequest() const noexcept {
    return (control_ >> 31) && (associated_ || payload_ || final_mac_) &&
        input_.size() <= ((control_ >> 12) & 3) * 4;
}
bool DsiAes::OutputRequest() const noexcept {
    return output_.size() >= ((((control_ >> 14) & 3) + 1) * 4);
}
bool DsiAes::TakeIrq() noexcept { const bool irq = irq_; irq_ = false; return irq; }
void DsiAes::SyncState(core::StateStream& s) {
    s.Tag("DAES");
    s.Value(control_); s.Value(block_count_); s.Value(keys_); s.Value(key_);
    s.Value(iv_); s.Value(mac_); s.Value(counter_); s.Value(chain_);
    s.Deque(input_); s.Deque(output_); s.Value(associated_); s.Value(payload_);
    s.Value(final_mac_); s.Value(irq_);
    s.Value(operations_);
    s.Require(input_.size() <= 16 && output_.size() <= 16 && associated_ <= 65535 && payload_ <= 65535);
    if (s.loading()) {
        key_schedule_ = DsiCrypto::ExpandKey(key_);
        key_schedule_valid_ = true;
    }
}
} // namespace emugbds::inds
