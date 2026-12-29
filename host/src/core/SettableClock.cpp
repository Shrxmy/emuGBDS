#include "emugbds/core/SettableClock.h"

#include "emugbds/core/ConsoleClock.h"
#include "emugbds/core/SaveFile.h"
#include "emugbds/core/StateStream.h"

#include <fstream>

namespace emugbds::core {
namespace {

uint8_t Bcd(int value) noexcept {
    return static_cast<uint8_t>(((value / 10) << 4) | (value % 10));
}

int FromBcd(uint32_t value) noexcept {
    return static_cast<int>((value >> 4u) * 10u + (value & 15u));
}

// The chips know the years 2000-2099: no PC is two centuries away from that.
bool Valid(int64_t offset, uint32_t weekday_shift) noexcept {
    constexpr int64_t kLimit = 73050LL * 86400;
    return offset > -kLimit && offset < kLimit && weekday_shift < 7u;
}

} // namespace

uint8_t SettableClock::Load(const std::filesystem::path& path, uint8_t control) {
    *this = SettableClock{};
    path_ = path;
    std::ifstream file(path);
    int64_t offset = 0;
    uint32_t weekday_shift = 0u;
    uint32_t kept = 0u;
    if (file >> offset >> weekday_shift >> kept && Valid(offset, weekday_shift)) {
        offset_ = offset;
        weekday_shift_ = static_cast<uint8_t>(weekday_shift);
        control = static_cast<uint8_t>(kept);
    }
    return control;
}


bool SettableClock::Flush(std::string& error, uint8_t control) {
    if (!changed()) {
        return true;
    }
    const std::string text = std::to_string(offset_) + " " + std::to_string(weekday_shift_) + " " + std::to_string(control) + "\n";
    changed_ = !WriteFileReplacing(path_, {text.begin(), text.end()}, error);
    return !changed_;
}


int64_t SettableClock::Seconds() const noexcept {
    return CivilSeconds(ConsoleLocalTime()) + offset_;
}


std::tm SettableClock::Now() const noexcept {
    return CivilTime(Seconds());
}


SettableClock::Registers SettableClock::ReadAt(int64_t seconds, bool hours24, uint8_t pm) const noexcept {
    const std::tm now = CivilTime(seconds);
    const int hour = hours24 ? now.tm_hour : now.tm_hour % 12; // 12-hour mode: 12 o'clock reads as 00h
    return {Bcd(now.tm_year % 100), Bcd(now.tm_mon + 1), Bcd(now.tm_mday), static_cast<uint8_t>((now.tm_wday + 6 + weekday_shift_) % 7),
        static_cast<uint8_t>(Bcd(hour) | (now.tm_hour >= 12 ? pm : 0u)), Bcd(now.tm_min), Bcd(now.tm_sec)};
}


void SettableClock::Write(const Registers& registers, bool with_date, bool hours24, uint8_t pm) noexcept {
    std::tm time = Now();
    if (with_date) {
        time.tm_year = 100 + FromBcd(registers[0]) % 100;
        time.tm_mon = FromBcd(registers[1] & 0x1Fu) - 1;
        time.tm_mday = FromBcd(registers[2] & 0x3Fu);
    }
    time.tm_hour = FromBcd(registers[4] & 0x3Fu & ~pm) + (!hours24 && (registers[4] & pm) != 0u ? 12 : 0);
    time.tm_min = FromBcd(registers[5] & 0x7Fu);
    time.tm_sec = FromBcd(registers[6] & 0x7Fu);
    Set(time);
    if (with_date) {
        weekday_shift_ = static_cast<uint8_t>(((registers[3] & 7u) + 8u - static_cast<uint32_t>(Now().tm_wday)) % 7u);
    }
}


void SettableClock::Reset() noexcept {
    Write({0u, 1u, 1u, 0u, 0u, 0u, 0u}, true, true, 0u);
}


void SettableClock::Set(const std::tm& time) noexcept {
    offset_ = CivilSeconds(time) - CivilSeconds(ConsoleLocalTime());
    changed_ = true;
}


void SettableClock::SyncState(StateStream& s) {
    s.Value(offset_);
    s.Value(weekday_shift_);
    s.Require(Valid(offset_, weekday_shift_));
    changed_ = changed_ && !s.loading();
}

} // namespace emugbds::core
