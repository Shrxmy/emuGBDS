#pragma once

#include "emugbds/inds/DsiCrypto.h"
#include <array>
#include <cstdint>
#include <deque>

namespace emugbds::core { class StateStream; }
namespace emugbds::inds {

class DsiAes {
public:
    void Reset();
    uint32_t ReadWord(uint32_t offset);
    void WriteWord(uint32_t offset, uint32_t value, uint32_t mask);
    bool InputRequest() const noexcept;
    bool OutputRequest() const noexcept;
    bool TakeIrq() noexcept;
    uint64_t operations() const noexcept { return operations_; }
    void SyncState(core::StateStream& s);

private:
    using Block = DsiCrypto::Block;
    void Start();
    void Process();
    void Complete();
    Block Pop();
    void Push(const Block& block);
    void Authenticate(const Block& block);
    Block Tag() const;
    uint32_t control_ = 0, block_count_ = 0;
    std::array<std::array<Block, 3>, 4> keys_{};
    Block key_{}, iv_{}, mac_{}, counter_{}, chain_{};
    DsiCrypto::AesKeySchedule key_schedule_{};
    bool key_schedule_valid_ = false;
    std::deque<uint32_t> input_, output_;
    uint32_t associated_ = 0, payload_ = 0;
    bool final_mac_ = false, irq_ = false;
    uint64_t operations_ = 0;
};

} // namespace emugbds::inds
