#include "emugbds/ingb/Serial.h"

namespace emugbds::ingb {
namespace {
// The one holding a byte gives up well before the one waiting for its answer, so they cannot disagree about whether it arrived.
constexpr unsigned kHoldQuanta = 8, kAnswerQuanta = 16;
constexpr unsigned kIdleQuanta = 40960; // ten seconds without a transfer
}

void SerialPort::set_link(SerialLink* link) {
    Unplug();
    link_ = link;
    Reset();
}

void SerialPort::Unplug() {
    if (engaged_ && link_ != nullptr) { link_->Leave(); }
    engaged_ = false; connected_ = false;
}

void SerialPort::Reset() {
    Unplug();
    sent_.clear(); received_.clear(); held_.reset();
    dots_ = 0; idle_ = 0;
    Cancel();
}

void SerialPort::Start(uint8_t value) {
    Cancel();
    if (!connected_) { return; }
    waiting_ = true; waited_ = 0;
    sent_.push_back({false, ++sequence_, value});
}

std::optional<uint8_t> SerialPort::Tick(unsigned dots, uint8_t sc, uint8_t sb) {
    dots_ += dots;
    if (dots_ < kQuantumDots) { return std::nullopt; }
    dots_ -= kQuantumDots;
    // Most games never touch the port, and those need not keep in step with another window.
    if ((sc & 0x80) != 0) { engaged_ = true; idle_ = 0; }
    else if (engaged_ && ++idle_ > kIdleQuanta) { Reset(); }
    if (!engaged_) { return std::nullopt; }

    connected_ = link_->Exchange(sent_, received_);
    sent_.clear();
    for (const auto& packet : received_) {
        if (packet.reply) {
            if (waiting_ && packet.sequence == sequence_) { answer_ = packet.value; waiting_ = false; }
        } else if (waiting_) {
            sent_.push_back({true, packet.sequence, 0xFF}); // both drive the clock: neither gets anything useful
        } else {
            held_ = packet; held_for_ = 0;
        }
    }
    if (waiting_ && (!connected_ || ++waited_ > kAnswerQuanta)) { waiting_ = false; }
    if (!held_) { return std::nullopt; }
    if ((sc & 0x81) == 0x80) {
        const uint8_t value = held_->value;
        sent_.push_back({true, held_->sequence, sb});
        held_.reset();
        return value;
    }
    if (++held_for_ > kHoldQuanta) { held_.reset(); }
    return std::nullopt;
}

} // namespace emugbds::ingb
