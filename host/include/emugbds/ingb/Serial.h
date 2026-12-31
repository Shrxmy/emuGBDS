#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace emugbds::ingb {

struct SerialPacket {
    bool reply = false;   // false: the sender's clock moved a byte; true: what the other side had in SB
    uint8_t sequence = 0; // a reply repeats the number of the byte it answers
    uint8_t value = 0xFF;
};

// The Game Link Cable. As with the DS's WifiLink, both consoles run in short quanta and swap what happened at the end of
// each one, so neither gets more than a quantum ahead of the other.
class SerialLink {
public:
    virtual ~SerialLink() = default;
    // Returns whether a console is on the other end.
    virtual bool Exchange(const std::vector<SerialPacket>& sent, std::vector<SerialPacket>& received) = 0;
    // The game stopped using the port: the other console no longer waits for this one.
    virtual void Leave() {}
};

// What goes on in the cable. SB, SC and the bit clock stay in MemoryBus; none of this is in save states, so a state
// loaded in the middle of a byte finishes it as if the cable had been pulled.
class SerialPort {
public:
    static constexpr unsigned kQuantumDots = 1024; // a quarter of a byte at the normal 8192 Hz clock
    void set_link(SerialLink* link);
    bool linked() const noexcept { return link_ != nullptr; }
    void Reset();
    void Start(uint8_t value);
    void Cancel() noexcept { waiting_ = false; answer_.reset(); }
    // The byte went out and its answer is still on the way.
    bool waiting() const noexcept { return waiting_; }
    // What came back; empty when nobody answered, which reads as the open line's 1 bits.
    std::optional<uint8_t> TakeAnswer() noexcept { auto answer = answer_; answer_.reset(); return answer; }
    // Returns the byte the other console clocked in while this one was armed for an external clock.
    std::optional<uint8_t> Tick(unsigned dots, uint8_t sc, uint8_t sb);

private:
    void Unplug();
    SerialLink* link_ = nullptr;
    std::vector<SerialPacket> sent_, received_;
    std::optional<uint8_t> answer_;
    std::optional<SerialPacket> held_; // clocked by the other console before this one was armed
    unsigned dots_ = 0, waited_ = 0, held_for_ = 0, idle_ = 0;
    uint8_t sequence_ = 0;
    bool waiting_ = false, engaged_ = false, connected_ = false;
};

} // namespace emugbds::ingb
