#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace emugbds::inds {

// Numeric-address-only, nonblocking transport. Implementation stays in UdpWifiLink.cpp,
// the single network boundary audited by tools/privacy-check.py. Construction opens nothing.
class WfcHostSocket {
public:
    enum class Status { Connecting, Ready, Failed };
    static std::unique_ptr<WfcHostSocket> Connect(bool tcp, uint32_t address, uint16_t port);
    ~WfcHostSocket();
    WfcHostSocket(const WfcHostSocket&) = delete;
    WfcHostSocket& operator=(const WfcHostSocket&) = delete;
    Status Poll();
    // >=0 bytes; -1 would block; -2 fatal. TCP Receive == 0 means orderly EOF.
    int Send(const uint8_t* data, size_t size);
    int Receive(uint8_t* data, size_t size);
    void ShutdownSend();
private:
    WfcHostSocket() = default;
    uintptr_t socket_ = ~uintptr_t{0};
    Status status_ = Status::Failed;
};

} // namespace emugbds::inds
