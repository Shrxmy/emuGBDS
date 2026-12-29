// The BIOS's sound driver (SWI 1Ah-1Eh, 28h, 29h) for a console without a BIOS file: it mixes up to 12 sampled voices into
// two buffers that sound DMA plays. GBATEK "BIOS Sound Functions" has the calls and the part of the work area that games
// use. What it calls "user access prohibited" was measured: a test program called a BIOS file and looked at the memory and
// registers it left behind, in 219 comparisons, and at how long each call took.
// The music player on top of it (SWI 20h-24h, and the functions SWI 2Ah gives away) is not here: nothing says how it works.

#include "emugbds/ingba/Core.h"
#include "emugbds/ingba/MemoryConstants.h"
#include "emugbds/ingba/VideoConstants.h"

#include <algorithm>
#include <array>

namespace emugbds::ingba {
namespace {

constexpr uint32_t kSoundAreaPointer = 0x03007FF0u;
constexpr uint32_t kIdent = 0x68736D53u; // "Smsh"; one more while a call is at work

// The work area.
constexpr uint32_t kFramesLeft = 0x04u; // until sound DMA starts over at the front of the buffers
constexpr uint32_t kReverb = 0x05u;
constexpr uint32_t kVoices = 0x06u;
constexpr uint32_t kMasterVolume = 0x07u;
constexpr uint32_t kRateIndex = 0x08u;
constexpr uint32_t kFramesPerBuffer = 0x0Bu;
constexpr uint32_t kFrameSamples = 0x10u;
constexpr uint32_t kRate = 0x14u;
constexpr uint32_t kInverseRate = 0x18u; // 2^23 / rate
constexpr uint32_t kChannels = 0x50u;
constexpr uint32_t kChannelSize = 0x40u;
constexpr uint32_t kMaxChannels = 12u;
constexpr uint32_t kBuffers = 0x350u; // right, then left
constexpr uint32_t kBufferSize = 0x630u;

// A channel.
constexpr uint32_t kStatus = 0x00u;
constexpr uint32_t kType = 0x01u;
constexpr uint32_t kRightVolume = 0x02u;
constexpr uint32_t kLeftVolume = 0x03u;
constexpr uint32_t kAttack = 0x04u;
constexpr uint32_t kDecay = 0x05u;
constexpr uint32_t kSustain = 0x06u;
constexpr uint32_t kRelease = 0x07u;
constexpr uint32_t kEnvelope = 0x09u;
constexpr uint32_t kEnvelopeRight = 0x0Au;
constexpr uint32_t kEnvelopeLeft = 0x0Bu;
constexpr uint32_t kEchoVolume = 0x0Cu;
constexpr uint32_t kEchoLength = 0x0Du;
constexpr uint32_t kSamplesLeft = 0x18u;
constexpr uint32_t kPhase = 0x1Cu; // in 1/rate of a sample
constexpr uint32_t kFrequency = 0x20u;
constexpr uint32_t kWave = 0x24u;
constexpr uint32_t kPosition = 0x28u;

constexpr uint8_t kPhaseMask = 0x03u; // 3 attack, 2 decay, 1 sustain, 0 release
constexpr uint8_t kEcho = 0x04u;
constexpr uint8_t kLoop = 0x10u;
constexpr uint8_t kStop = 0x40u;
constexpr uint8_t kStart = 0x80u;
constexpr uint8_t kActive = kStart | kStop | kEcho | kPhaseMask;
constexpr uint8_t kFixedRate = 0x08u; // in the type: one sample of the wave for each one played

constexpr uint32_t kWaveHeader = 16u;

// Sound DMA begins at the first line of V-Blank with SoundDriverVSync, so a new rate starts just before it.
constexpr uint32_t kTimerLine = 159u;

constexpr uint32_t kDma1 = 0x040000BCu;
constexpr uint32_t kDma2 = 0x040000C8u;
constexpr uint32_t kTimer0 = 0x04000100u;

} // namespace

// The work area, if there is one and no call is using it.
uint32_t Core::SoundArea() const {
    const uint32_t area = bus_.Read32(kSoundAreaPointer);
    return bus_.Read32(area) == kIdent ? area : 0u;
}


void Core::SoundDriverInit(uint32_t area) {
    swi_cycles_ = 5700u;
    bus_.Write16(kDma1 + 10u, 0u);
    bus_.Write16(kDma2 + 10u, 0u);
    bus_.Write16(kSoundCntXAddress, 0x0080u);
    bus_.Write16(kSoundCntHAddress, 0xA90Eu); // A to the right, B to the left, both on timer 0
    bus_.Write16(kSoundBiasAddress, static_cast<uint16_t>((bus_.Io16(kSoundBiasAddress) & 0x3FFFu) | 0x4000u));
    bus_.Write32(kDma1, area + kBuffers);
    bus_.Write32(kDma1 + 4u, 0x040000A0u);
    bus_.Write32(kDma2, area + kBuffers + kBufferSize);
    bus_.Write32(kDma2 + 4u, 0x040000A4u);
    bus_.Write32(kSoundAreaPointer, area);
    for (uint32_t offset = 0u; offset < kBuffers + 2u * kBufferSize; offset += 4u) {
        bus_.Write32(area + offset, 0u);
    }
    bus_.Write8(area + kVoices, 8u);
    bus_.Write8(area + kMasterVolume, 15u);
    SetSoundRate(area, 4u);
    bus_.Write32(area, kIdent);
}


// The rates come from how many samples the driver makes for each frame.
void Core::SetSoundRate(uint32_t area, uint32_t index) {
    static constexpr std::array<uint16_t, 12u> kSamples = {96u, 132u, 176u, 224u, 264u, 304u, 352u, 448u, 528u, 608u, 672u, 704u};
    if (index < 1u || index > kSamples.size()) {
        return;
    }
    const uint32_t samples = kSamples[index - 1u];
    const uint32_t rate = (597275u * samples + 5000u) / 10000u; // 59.7275 frames in a second
    bus_.Write8(area + kRateIndex, static_cast<uint8_t>(index));
    bus_.Write8(area + kFramesPerBuffer, static_cast<uint8_t>(kBufferSize / samples));
    bus_.Write32(area + kFrameSamples, samples);
    bus_.Write32(area + kRate, rate);
    bus_.Write32(area + kInverseRate, (0x01000000u / rate + 1u) / 2u);
    bus_.Write16(kTimer0 + 2u, 0u);
    bus_.Write16(kTimer0, static_cast<uint16_t>(0x10000u - kCyclesPerFrame / samples));
    SoundDriverVSyncOn();
    // shortcut: the timer starts now and the call returns on that line. A console starts it there; it matters to the cycle only.
    bus_.Write16(kTimer0 + 2u, 0x0080u);
    const uint32_t frame_cycle = line_ * kCyclesPerScanline + static_cast<uint32_t>(bus_.now() - line_start_);
    swi_cycles_ = std::max((kTimerLine * kCyclesPerScanline + kCyclesPerFrame - frame_cycle) % kCyclesPerFrame, swi_cycles_);
}


void Core::SoundDriverMode(uint32_t mode) {
    const uint32_t area = SoundArea();
    if (area == 0u) {
        return;
    }
    swi_cycles_ = ((mode & 0xF00u) != 0u ? 199u : 114u) - kCallCycles;
    if ((mode & 0x80u) != 0u) {
        bus_.Write8(area + kReverb, static_cast<uint8_t>(mode & 0x7Fu));
    }
    if (const uint32_t voices = (mode >> 8u) & 15u; voices != 0u) {
        bus_.Write8(area + kVoices, static_cast<uint8_t>(voices));
        for (uint32_t i = 0u; i < kMaxChannels; ++i) {
            bus_.Write8(area + kChannels + i * kChannelSize, 0u);
        }
    }
    if (const uint32_t volume = (mode >> 12u) & 15u; volume != 0u) {
        bus_.Write8(area + kMasterVolume, static_cast<uint8_t>(volume));
    }
    if (const uint32_t bits = (mode >> 20u) & 0xBu; bits != 0u) { // 4 changes nothing
        bus_.Write16(kSoundBiasAddress, static_cast<uint16_t>((bus_.Io16(kSoundBiasAddress) & 0x3FFFu) | (bits & 3u) << 14u));
    }
    if (const uint32_t rate = (mode >> 16u) & 15u; rate != 0u) {
        SoundDriverVSyncOff();
        SetSoundRate(area, rate);
    }
}


void Core::SoundDriverVSync() {
    const uint32_t area = SoundArea();
    if (area == 0u) {
        return;
    }
    swi_cycles_ = 74u - kCallCycles;
    const uint8_t left = static_cast<uint8_t>(bus_.Read8(area + kFramesLeft) - 1u);
    bus_.Write8(area + kFramesLeft, left);
    if (static_cast<int8_t>(left) > 0) {
        return;
    }
    bus_.Write8(area + kFramesLeft, bus_.Read8(area + kFramesPerBuffer));
    for (const uint32_t dma : {kDma1, kDma2}) { // off and on again: it goes back to where the buffer begins
        bus_.Write16(dma + 10u, 0u);
        bus_.Write16(dma + 10u, 0xB600u);
    }
}


void Core::SoundDriverVSyncOff() {
    const uint32_t area = SoundArea();
    if (area == 0u) {
        return;
    }
    swi_cycles_ = 5703u - kCallCycles;
    bus_.Write16(kDma1 + 10u, 0u);
    bus_.Write16(kDma2 + 10u, 0u);
    bus_.Write8(area + kFramesLeft, 0u);
    for (uint32_t offset = 0u; offset < 2u * kBufferSize; offset += 4u) {
        bus_.Write32(area + kBuffers + offset, 0u);
    }
}


void Core::SoundDriverVSyncOn() {
    bus_.Write16(kDma1 + 10u, 0xB600u);
    bus_.Write16(kDma2 + 10u, 0xB600u);
}


void Core::SoundChannelClear() {
    const uint32_t area = SoundArea();
    if (area == 0u) {
        return;
    }
    swi_cycles_ = 219u - kCallCycles;
    for (uint32_t i = 0u; i < kMaxChannels; ++i) {
        bus_.Write8(area + kChannels + i * kChannelSize, 0u);
    }
}


void Core::SoundDriverMain() {
    const uint32_t area = SoundArea();
    const uint32_t samples = area != 0u ? bus_.Read32(area + kFrameSamples) : 0u;
    if (samples == 0u || samples > kMaxFrameSamples) {
        return;
    }
    // This frame's piece of the buffers is the one DMA has just left behind.
    const uint32_t frames = bus_.Read8(area + kFramesPerBuffer);
    const uint32_t left = bus_.Read8(area + kFramesLeft);
    const uint32_t piece = left > 1u && left <= frames ? frames - (left - 1u) : 0u;
    const uint32_t right_buffer = area + kBuffers + piece * samples;
    const uint32_t left_buffer = right_buffer + kBufferSize;
    std::array<int32_t, kMaxFrameSamples> mixed_right{};
    std::array<int32_t, kMaxFrameSamples> mixed_left{};
    const int32_t reverb = bus_.Read8(area + kReverb);
    swi_cycles_ = 375u - kCallCycles + (reverb != 0 ? samples * 28u : samples * 5u / 4u);
    if (reverb != 0) { // what is still there from the last time round, and the piece after it
        const uint32_t next = area + kBuffers + (left == 2u ? 0u : piece + 1u) * samples;
        for (uint32_t i = 0u; i < samples; ++i) {
            int32_t sum = 0;
            for (const uint32_t address : {right_buffer + i, left_buffer + i, next + i, next + kBufferSize + i}) {
                sum += static_cast<int8_t>(bus_.Read8(address));
            }
            sum = (sum * reverb) >> 9;
            mixed_right[i] = mixed_left[i] = sum < 0 ? sum + 1 : sum;
        }
    }
    const uint32_t voices = std::min<uint32_t>(bus_.Read8(area + kVoices), kMaxChannels);
    for (uint32_t i = 0u; i < voices; ++i) {
        MixSoundChannel(area, area + kChannels + i * kChannelSize, samples, mixed_right.data(), mixed_left.data());
    }
    for (uint32_t i = 0u; i < samples; ++i) {
        bus_.Write8(right_buffer + i, static_cast<uint8_t>(mixed_right[i]));
        bus_.Write8(left_buffer + i, static_cast<uint8_t>(mixed_left[i]));
    }
}


// One frame further in a channel's envelope; false once it is silent.
bool Core::StepSoundEnvelope(uint32_t channel) {
    uint8_t status = bus_.Read8(channel + kStatus);
    if ((status & kActive) == 0u) {
        return false;
    }
    uint32_t envelope = bus_.Read8(channel + kEnvelope);
    const uint32_t echo = bus_.Read8(channel + kEchoVolume);
    const auto end = [&] {
        bus_.Write8(channel + kStatus, 0u);
        return false;
    };
    // At the level where the sound would end, an echo may hold it for a while.
    const auto begin_echo = [&] {
        if (echo == 0u) {
            return false;
        }
        status |= kEcho;
        envelope = echo;
        return true;
    };
    if ((status & kStart) != 0u) {
        if ((status & kStop) != 0u) {
            return end();
        }
        const uint32_t wave = bus_.Read32(channel + kWave);
        status = kPhaseMask;
        if ((bus_.Read8(wave + 3u) & 0xC0u) != 0u) {
            status |= kLoop;
        }
        bus_.Write32(channel + kPosition, wave + kWaveHeader);
        bus_.Write32(channel + kSamplesLeft, bus_.Read32(wave + 12u));
        bus_.Write32(channel + kPhase, 0u);
        envelope = 0u;
    }
    if ((status & kEcho) != 0u) {
        const uint8_t length = static_cast<uint8_t>(bus_.Read8(channel + kEchoLength) - 1u);
        bus_.Write8(channel + kEchoLength, length);
        if (static_cast<int8_t>(length) <= 0) {
            return end();
        }
    } else if ((status & kStop) != 0u) {
        envelope = (envelope * bus_.Read8(channel + kRelease)) >> 8u;
        if (envelope <= echo && !begin_echo()) {
            return end();
        }
    } else if ((status & kPhaseMask) == 3u) {
        envelope += bus_.Read8(channel + kAttack);
        if (envelope >= 0xFFu) {
            envelope = 0xFFu;
            --status;
        }
    } else if ((status & kPhaseMask) == 2u) {
        const uint32_t sustain = bus_.Read8(channel + kSustain);
        envelope = (envelope * bus_.Read8(channel + kDecay)) >> 8u;
        if (envelope <= sustain) {
            envelope = sustain;
            if (sustain == 0u) {
                if (!begin_echo()) {
                    return end();
                }
            } else {
                --status;
            }
        }
    }
    bus_.Write8(channel + kStatus, status);
    bus_.Write8(channel + kEnvelope, static_cast<uint8_t>(envelope));
    return true;
}


void Core::MixSoundChannel(uint32_t area, uint32_t channel, uint32_t samples, int32_t* right, int32_t* left) {
    if (!StepSoundEnvelope(channel)) {
        return;
    }
    const uint32_t volume = (bus_.Read8(channel + kEnvelope) * (bus_.Read8(area + kMasterVolume) + 1u)) >> 4u;
    const int32_t right_volume = static_cast<int32_t>((bus_.Read8(channel + kRightVolume) * volume) >> 8u);
    const int32_t left_volume = static_cast<int32_t>((bus_.Read8(channel + kLeftVolume) * volume) >> 8u);
    bus_.Write8(channel + kEnvelopeRight, static_cast<uint8_t>(right_volume));
    bus_.Write8(channel + kEnvelopeLeft, static_cast<uint8_t>(left_volume));

    const uint32_t wave = bus_.Read32(channel + kWave);
    const uint32_t size = bus_.Read32(wave + 12u);
    const uint32_t loop_start = bus_.Read32(wave + 8u);
    const uint32_t loop_length = (bus_.Read8(channel + kStatus) & kLoop) != 0u && loop_start < size ? size - loop_start : 0u;
    const bool fixed = (bus_.Read8(channel + kType) & kFixedRate) != 0u;
    const uint32_t rate = std::max(bus_.Read32(area + kRate), 1u);
    const uint32_t frequency = bus_.Read32(channel + kFrequency);
    const uint32_t inverse_rate = bus_.Read32(area + kInverseRate);
    uint32_t position = bus_.Read32(channel + kPosition);
    uint32_t samples_left = bus_.Read32(channel + kSamplesLeft);
    uint64_t phase = bus_.Read32(channel + kPhase);
    const auto advance = [&](uint32_t steps) { // false at the end of the wave
        if (steps < samples_left || steps == 0u) {
            position += steps;
            samples_left -= steps;
            return true;
        }
        if (loop_length == 0u) {
            bus_.Write8(channel + kStatus, 0u);
            return false;
        }
        const uint32_t into = (steps - samples_left) % loop_length;
        samples_left = loop_length - into;
        position = wave + kWaveHeader + loop_start + into;
        return true;
    };
    // Measured with the wave in EWRAM: within 3 % up to three samples of it for each one played.
    swi_cycles_ += 140u + samples * (fixed ? 29u : 41u);
    for (uint32_t i = 0u; i < samples; ++i) {
        const uint32_t steps = fixed ? 0u : static_cast<uint32_t>(phase / rate);
        swi_cycles_ += steps != 0u ? 18u + std::min(steps, 64u) : 0u;
        if (!advance(steps)) {
            return;
        }
        phase %= rate;
        int32_t sample = static_cast<int8_t>(bus_.Read8(position));
        if (!fixed) {
            const int32_t slope = static_cast<int8_t>(bus_.Read8(position + 1u)) - sample;
            sample += static_cast<int32_t>((static_cast<int64_t>(slope) * static_cast<int64_t>(phase * inverse_rate)) >> 23);
        }
        right[i] += (sample * right_volume) >> 8;
        left[i] += (sample * left_volume) >> 8;
        phase += frequency;
        if (fixed && !advance(1u)) {
            return;
        }
    }
    bus_.Write32(channel + kPosition, position);
    bus_.Write32(channel + kSamplesLeft, samples_left);
    if (!fixed) {
        bus_.Write32(channel + kPhase, static_cast<uint32_t>(phase));
    }
}

} // namespace emugbds::ingba
