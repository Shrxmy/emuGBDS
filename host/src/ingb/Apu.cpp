#include "emugbds/ingb/Apu.h"
#include "emugbds/core/StateStream.h"
#include <algorithm>

namespace emugbds::ingb {
namespace {
constexpr unsigned kControl[] = {4, 9, 14, 19};
constexpr unsigned kEnvelope[] = {2, 7, 0, 17};
constexpr uint8_t kMasks[] = {0x80, 0x3F, 0, 0xFF, 0xBF, 0xFF, 0x3F, 0, 0xFF, 0xBF,
    0x7F, 0xFF, 0x9F, 0xFF, 0xBF, 0xFF, 0xFF, 0, 0, 0xBF, 0, 0, 0x70};
constexpr uint8_t kDuty[] = {0x01, 0x81, 0x87, 0x7E};
}

void Apu::Reset() {
    registers_.fill(0); wave_.fill(0); channels_ = {};
    sum_ = {}; dc_input_ = {}; dc_output_ = {}; samples_.clear();
    sequencer_clock_ = 0; sequencer_step_ = 0; sample_clock_ = 0;
    lfsr_ = 0x7FFF; sweep_frequency_ = 0; sweep_clock_ = 0;
    powered_ = false; sweep_enabled_ = false; sweep_negated_ = false;
}

uint8_t Apu::Read8(uint16_t address) const noexcept {
    if (address >= 0xFF30) { return wave_[address & 15]; }
    if (address > 0xFF26) { return 0xFF; }
    if (address == 0xFF26) {
        uint8_t flags = powered_ ? 0x80 : 0;
        for (unsigned i = 0; i < 4; ++i) { if (channels_[i].on) { flags |= 1 << i; } }
        return 0x70 | flags;
    }
    const unsigned index = address - 0xFF10;
    return registers_[index] | kMasks[index];
}

bool Apu::Dac(unsigned ch) const noexcept {
    return ch == 2 ? (registers_[10] & 0x80) != 0 : (registers_[kEnvelope[ch]] & 0xF8) != 0;
}
unsigned Apu::Frequency(unsigned ch) const noexcept {
    const auto control = kControl[ch];
    return registers_[control - 1] | ((registers_[control] & 7) << 8);
}
unsigned Apu::Period(unsigned ch) const noexcept {
    if (ch != 3) { return (2048 - Frequency(ch)) * (ch == 2 ? 2 : 4); }
    const auto nr43 = registers_[18];
    return ((nr43 & 7) == 0 ? 8 : (nr43 & 7) * 16) << (nr43 >> 4);
}

unsigned Apu::Sweep() noexcept {
    const unsigned delta = sweep_frequency_ >> (registers_[0] & 7);
    if ((registers_[0] & 8) != 0) { sweep_negated_ = true; return sweep_frequency_ - delta; }
    const unsigned result = sweep_frequency_ + delta;
    if (result > 2047) { channels_[0].on = false; }
    return result;
}

void Apu::Trigger(unsigned ch) noexcept {
    auto& c = channels_[ch];
    c.on = Dac(ch); c.timer = Period(ch); c.position = 0;
    if (c.length == 0) {
        c.length = ch == 2 ? 256 : 64;
        if ((registers_[kControl[ch]] & 0x40) != 0 && (sequencer_step_ & 1) != 0) { --c.length; }
    }
    if (ch != 2) {
        c.volume = registers_[kEnvelope[ch]] >> 4;
        c.envelope = registers_[kEnvelope[ch]] & 7;
        if (c.envelope == 0) { c.envelope = 8; }
    }
    if (ch == 3) { lfsr_ = 0x7FFF; }
    if (ch == 0) {
        sweep_frequency_ = static_cast<uint16_t>(Frequency(0)); sweep_negated_ = false;
        sweep_clock_ = (registers_[0] >> 4) & 7;
        if (sweep_clock_ == 0) { sweep_clock_ = 8; }
        sweep_enabled_ = (registers_[0] & 0x77) != 0;
        if ((registers_[0] & 7) != 0) { Sweep(); }
    }
}

void Apu::Write8(uint16_t address, uint8_t value) noexcept {
    if (address >= 0xFF30) { wave_[address & 15] = value; return; }
    if (address == 0xFF26) {
        if ((value & 0x80) == 0) {
            registers_.fill(0); channels_ = {}; powered_ = false;
            sequencer_clock_ = 0; sequencer_step_ = 0; sweep_enabled_ = false;
        } else { powered_ = true; }
        return;
    }
    if (!powered_ || address > 0xFF25) { return; }
    const unsigned index = address - 0xFF10;
    const uint8_t old = registers_[index]; registers_[index] = value;
    if (index == 0 && sweep_negated_ && (old & 8) != 0 && (value & 8) == 0) { channels_[0].on = false; }
    for (unsigned ch = 0; ch < 4; ++ch) {
        const unsigned length_reg = ch == 2 ? 11 : ch == 3 ? 16 : ch * 5 + 1;
        if (index == length_reg) { channels_[ch].length = ch == 2 ? 256 - value : 64 - (value & 63); }
        if (!Dac(ch)) { channels_[ch].on = false; }
        if (index == kControl[ch]) {
            // Enabling length between its clocks consumes the otherwise missed clock.
            if ((old & 0x40) == 0 && (value & 0x40) != 0 && (sequencer_step_ & 1) != 0 && channels_[ch].length != 0) {
                if (--channels_[ch].length == 0) { channels_[ch].on = false; }
            }
            if ((value & 0x80) != 0) { Trigger(ch); }
        }
    }
}

void Apu::Sequence() noexcept {
    if ((sequencer_step_ & 1) == 0) {
        for (unsigned ch = 0; ch < 4; ++ch) {
            auto& c = channels_[ch];
            if ((registers_[kControl[ch]] & 0x40) != 0 && c.length != 0 && --c.length == 0) { c.on = false; }
        }
    }
    if (sequencer_step_ == 2 || sequencer_step_ == 6) {
        if (sweep_clock_ != 0 && --sweep_clock_ == 0) {
            sweep_clock_ = (registers_[0] >> 4) & 7;
            if (sweep_clock_ == 0) { sweep_clock_ = 8; }
            if (sweep_enabled_ && (registers_[0] & 0x70) != 0) {
                const auto frequency = Sweep();
                if (frequency <= 2047 && (registers_[0] & 7) != 0) {
                    sweep_frequency_ = static_cast<uint16_t>(frequency);
                    registers_[3] = static_cast<uint8_t>(frequency);
                    registers_[4] = (registers_[4] & 0xF8) | (frequency >> 8);
                    Sweep();
                }
            }
        }
    }
    if (sequencer_step_ == 7) {
        for (unsigned ch : {0u, 1u, 3u}) {
            auto& c = channels_[ch]; const auto env = registers_[kEnvelope[ch]];
            if (c.envelope != 0 && --c.envelope == 0) {
                c.envelope = (env & 7) != 0 ? env & 7 : 8;
                if ((env & 7) != 0) {
                    if ((env & 8) != 0 && c.volume < 15) { ++c.volume; }
                    else if ((env & 8) == 0 && c.volume > 0) { --c.volume; }
                }
            }
        }
    }
    sequencer_step_ = (sequencer_step_ + 1) & 7;
}

int Apu::Output(unsigned ch) const noexcept {
    const auto& c = channels_[ch];
    if (!c.on || !Dac(ch)) { return 0; }
    unsigned level = 0;
    if (ch < 2) { level = ((kDuty[registers_[ch * 5 + 1] >> 6] >> c.position) & 1) != 0 ? c.volume : 0; }
    else if (ch == 2) {
        const unsigned shift = (registers_[12] >> 5) & 3;
        const auto byte = wave_[c.position / 2];
        level = shift == 0 ? 0 : ((c.position & 1) == 0 ? byte >> 4 : byte & 15) >> (shift - 1);
    } else { level = (lfsr_ & 1) == 0 ? c.volume : 0; }
    return static_cast<int>(level) * 2 - 15;
}

void Apu::TickDot() {
    if (powered_) {
        if (++sequencer_clock_ == 8192) { sequencer_clock_ = 0; Sequence(); }
        for (unsigned ch = 0; ch < 4; ++ch) {
            auto& c = channels_[ch];
            if (c.timer > 0) { --c.timer; }
            if (c.timer == 0) {
                c.timer = Period(ch);
                c.position = (c.position + 1) & (ch == 2 ? 31 : 7);
                if (ch == 3) {
                    const unsigned bit = (lfsr_ ^ (lfsr_ >> 1)) & 1;
                    lfsr_ = static_cast<uint16_t>((lfsr_ >> 1) | (bit << 14));
                    if ((registers_[18] & 8) != 0) { lfsr_ = (lfsr_ & ~0x40) | (bit << 6); }
                }
            }
        }
    }
    for (unsigned side = 0; side < 2; ++side) {
        int mixed = 0;
        for (unsigned ch = 0; ch < 4; ++ch) {
            if ((registers_[21] & (1 << (ch + (side == 0 ? 4 : 0)))) != 0) { mixed += Output(ch); }
        }
        sum_[side] += mixed * (((registers_[20] >> (side == 0 ? 4 : 0)) & 7) + 1) * 64;
    }
    // Exactly 128 hardware dots form one stereo sample at 32768 Hz.
    if (++sample_clock_ == 128) {
        sample_clock_ = 0;
        for (unsigned side = 0; side < 2; ++side) {
            const int32_t input = sum_[side] / 128; sum_[side] = 0;
            const int32_t output = input - dc_input_[side] + static_cast<int32_t>((static_cast<int64_t>(dc_output_[side]) * 65500) / 65536);
            dc_input_[side] = input; dc_output_[side] = output;
            samples_.push_back(static_cast<int16_t>(std::clamp(output, -32768, 32767)));
        }
    }
}

void Apu::SyncState(core::StateStream& s) {
    s.Tag("GBAP"); s.Value(registers_); s.Value(wave_);
    for (auto& c : channels_) {
        s.Value(c.timer); s.Value(c.length); s.Value(c.position); s.Value(c.volume); s.Value(c.envelope); s.Value(c.on);
        s.Require(c.timer <= (112u << 15) && c.length <= 256 && c.position < 32 && c.volume < 16 && c.envelope <= 8);
    }
    s.Value(sum_); s.Value(dc_input_); s.Value(dc_output_);
    s.Value(sequencer_clock_); s.Value(sequencer_step_); s.Value(sample_clock_);
    s.Value(lfsr_); s.Value(sweep_frequency_); s.Value(sweep_clock_);
    s.Value(powered_); s.Value(sweep_enabled_); s.Value(sweep_negated_); s.Vector(samples_);
    s.Require(sequencer_clock_ < 8192 && sequencer_step_ < 8 && sample_clock_ < 128 && sweep_frequency_ < 2048 && sweep_clock_ <= 8);
}

} // namespace emugbds::ingb
