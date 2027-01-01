#include "emugbds/inds/UdpWifiLink.h"
#include "emugbds/inds/WfcHostSocket.h"

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#endif

namespace emugbds::inds {
namespace {

// Datagram: "EGWL", version, type, sequence (u32), MAC (6), frame count (u16), then per frame
// rate (u16), AID (u8), channel (u8), length (u16), bytes. All little-endian.
// Note: DS wireless expects lockstep exchanges ~3900 times/sec, so a wired LAN works great
// while jittery Wi-Fi will probably feel sluggish. TODO: add Linux/macOS POSIX socket backend.
constexpr uint8_t kMagic[4] = {'E', 'G', 'W', 'L'};
constexpr uint8_t kVersion = 3u;
constexpr uint8_t kQuantum = 1u;
constexpr uint8_t kLeave = 2u;
constexpr size_t kHeaderBytes = 4u + 1u + 1u + 4u + 6u + 2u;
constexpr size_t kMaxFrameBytes = 2400u;   // larger than any 802.11 frame the DS sends
constexpr size_t kMaxDatagram = 60000u;
constexpr size_t kMaxQueuedQuanta = 64u;
constexpr uint32_t kDiscoveryQuanta = 64u; // the whole port range hears from us this often
constexpr int64_t kSpinUs = 300;           // before sleeping on the socket
constexpr uint32_t kLoopback = 0x7F000001u; // 127.0.0.1

constexpr bool IsLoopback(uint32_t address) { return address >> 24u == 127u; }

void Put16(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value));
    out.push_back(static_cast<uint8_t>(value >> 8u));
}
uint32_t Get16(const uint8_t* p) { return static_cast<uint32_t>(p[0] | (p[1] << 8u)); }

std::vector<uint8_t> Message(uint8_t type, uint32_t sequence, const MacAddress& mac, const std::vector<WifiPacket>& frames) {
    std::vector<uint8_t> out(kMagic, kMagic + 4);
    out.push_back(kVersion);
    out.push_back(type);
    for (uint32_t i = 0u; i < 4u; ++i) {
        out.push_back(static_cast<uint8_t>(sequence >> (i * 8u)));
    }
    out.insert(out.end(), mac.begin(), mac.end());
    const size_t count_at = out.size();
    Put16(out, 0u);
    uint32_t count = 0u;
    for (const WifiPacket& packet : frames) {
        if (packet.frame.size() > kMaxFrameBytes || out.size() + 6u + packet.frame.size() > kMaxDatagram) {
            continue; // nothing the DS sends is this large
        }
        Put16(out, packet.rate);
        out.push_back(packet.aid);
        out.push_back(packet.channel);
        Put16(out, static_cast<uint32_t>(packet.frame.size()));
        out.insert(out.end(), packet.frame.begin(), packet.frame.end());
        ++count;
    }
    out[count_at] = static_cast<uint8_t>(count);
    out[count_at + 1u] = static_cast<uint8_t>(count >> 8u);
    return out;
}

// One address as four decimal numbers. Strict: no leading zeros (some programs read those as octal), no short forms.
std::optional<uint32_t> ParseAddress(const std::string& text) {
    uint32_t address = 0u;
    size_t at = 0u;
    for (int part = 0; part < 4; ++part) {
        if (part != 0 && (at >= text.size() || text[at++] != '.')) {
            return std::nullopt;
        }
        const size_t begin = at;
        uint32_t value = 0u;
        while (at < text.size() && at - begin < 3u && text[at] >= '0' && text[at] <= '9') {
            value = value * 10u + static_cast<uint32_t>(text[at++] - '0');
        }
        if (at == begin || value > 255u || (at - begin > 1u && text[begin] == '0')) {
            return std::nullopt;
        }
        address = (address << 8u) | value;
    }
    const uint32_t first = address >> 24u;
    if (at != text.size() || first == 0u || first >= 224u) {
        return std::nullopt;
    }
    return address;
}

} // namespace

std::optional<std::vector<uint32_t>> UdpWifiLink::ParsePeerAddresses(const std::string& text) {
    constexpr const char* kSeparators = ", \t";
    std::vector<uint32_t> addresses;
    size_t end = 0u;
    for (size_t at = text.find_first_not_of(kSeparators); at != std::string::npos; at = text.find_first_not_of(kSeparators, end)) {
        end = std::min(text.find_first_of(kSeparators, at), text.size());
        const auto address = ParseAddress(text.substr(at, end - at));
        if (!address) {
            return std::nullopt;
        }
        if (std::find(addresses.begin(), addresses.end(), *address) == addresses.end()) {
            addresses.push_back(*address);
        }
    }
    if (addresses.size() > kMaxPeerAddresses) {
        return std::nullopt;
    }
    return addresses;
}

#ifdef _WIN32

namespace {

sockaddr_in SocketAddress(uint32_t address, uint16_t port) {
    sockaddr_in out{};
    out.sin_family = AF_INET;
    out.sin_addr.s_addr = htonl(address);
    out.sin_port = htons(port);
    return out;
}

// Only an address of this PC can be bound to. Asking this way sends nothing.
bool IsThisPc(uint32_t address) {
    if (IsLoopback(address)) {
        return true;
    }
    const SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        return false;
    }
    const sockaddr_in any_port = SocketAddress(address, 0u);
    const bool bound = ::bind(s, reinterpret_cast<const sockaddr*>(&any_port), sizeof(any_port)) == 0;
    ::closesocket(s);
    return bound;
}

} // namespace

UdpWifiLink::UdpWifiLink(uint16_t first_port, uint32_t ports, int wait_ms, const std::string& peer_ips, int player)
    : first_port_(first_port), ports_(ports), wait_ms_(wait_ms) {
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        error_ = "Winsock is not available";
        return;
    }
    const SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        error_ = "No UDP socket";
        WSACleanup();
        return;
    }
    BOOL exclusive = TRUE;
    ::setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
    BOOL report_unreachable = FALSE; // sending to a port nobody has open must not fail later reads
    DWORD returned = 0;
    ::WSAIoctl(s, SIO_UDP_CONNRESET, &report_unreachable, sizeof(report_unreachable), nullptr, 0, &returned, nullptr, nullptr);
    u_long nonblocking = 1;
    ::ioctlsocket(s, FIONBIO, &nonblocking);
    // This PC's own address would only bring back what 127.0.0.1 already carries.
    lan_addresses_ = ParsePeerAddresses(peer_ips).value_or(std::vector<uint32_t>{});
    lan_addresses_.erase(std::remove_if(lan_addresses_.begin(), lan_addresses_.end(), IsThisPc), lan_addresses_.end());
    const bool chosen = player > 0 && static_cast<uint32_t>(player) <= ports_;
    const uint32_t first = chosen ? static_cast<uint32_t>(player) - 1u : 0u;
    for (uint32_t i = first; i < (chosen ? first + 1u : ports_); ++i) {
        const sockaddr_in address = SocketAddress(lan_addresses_.empty() ? kLoopback : INADDR_ANY, static_cast<uint16_t>(first_port_ + i));
        if (::bind(s, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0) {
            socket_ = static_cast<uintptr_t>(s);
            port_ = static_cast<uint16_t>(first_port_ + i);
            return;
        }
    }
    error_ = chosen ? "Port " + std::to_string(first_port_ + first) + " of player " + std::to_string(player) + " is in use (another window with the same number?)"
        : "All local wireless ports are in use (more than " + std::to_string(ports_) + " windows?)";
    ::closesocket(s);
    WSACleanup();
}


UdpWifiLink::~UdpWifiLink() {
    if (!open()) {
        return;
    }
    Leave();
    ::closesocket(static_cast<SOCKET>(socket_));
    WSACleanup();
}


void UdpWifiLink::SendTo(uint32_t address, uint16_t port, const std::vector<uint8_t>& message) const {
    const sockaddr_in to = SocketAddress(address, port);
    ::sendto(static_cast<SOCKET>(socket_), reinterpret_cast<const char*>(message.data()), static_cast<int>(message.size()), 0,
        reinterpret_cast<const sockaddr*>(&to), sizeof(to));
}


void UdpWifiLink::ReadPending(int wait_ms) {
    const SOCKET s = static_cast<SOCKET>(socket_);
    if (wait_ms > 0) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(s, &readable);
        timeval timeout{wait_ms / 1000, (wait_ms % 1000) * 1000};
        ::select(0, &readable, nullptr, nullptr, &timeout);
    }
    for (uint32_t budget = 256u; budget != 0u; --budget) { // bounded, so a flood cannot stall the console
        sockaddr_in from{};
        int from_size = sizeof(from);
        const int size = ::recvfrom(s, reinterpret_cast<char*>(buffer_.data()), static_cast<int>(buffer_.size()), 0,
            reinterpret_cast<sockaddr*>(&from), &from_size);
        if (size < 0) { // an empty datagram (0) is no reason to stop; Handle drops it
            return; // nothing more (or an error): try again next time
        }
        const uint16_t port = ntohs(from.sin_port);
        const uint32_t address = ntohl(from.sin_addr.s_addr);
        const bool known = address == kLoopback ? port != port_
            : std::find(lan_addresses_.begin(), lan_addresses_.end(), address) != lan_addresses_.end();
        if (!known || port < first_port_ || port >= first_port_ + ports_) {
            continue; // not one of ours
        }
        Handle(buffer_.data(), static_cast<size_t>(size), address, port);
    }
}

#else

UdpWifiLink::UdpWifiLink(uint16_t first_port, uint32_t ports, int wait_ms, const std::string&, int)
    : first_port_(first_port), ports_(ports), wait_ms_(wait_ms) { error_ = "Local wireless is only available on Windows"; }
UdpWifiLink::~UdpWifiLink() = default;
void UdpWifiLink::SendTo(uint32_t, uint16_t, const std::vector<uint8_t>&) const {}
void UdpWifiLink::ReadPending(int) {}

#endif


void UdpWifiLink::Handle(const uint8_t* data, size_t size, uint32_t address, uint16_t port) {
    // Datagrams come from other processes and PCs: every length is checked before it is used.
    if (size < kHeaderBytes || std::memcmp(data, kMagic, 4u) != 0 || data[4] != kVersion) {
        return;
    }
    if (data[5] == kLeave) {
        peers_.erase(std::remove_if(peers_.begin(), peers_.end(),
            [address, port](const Peer& peer) { return peer.address == address && peer.port == port; }), peers_.end());
        return;
    }
    if (data[5] != kQuantum) {
        return;
    }
    std::vector<WifiPacket> frames;
    const uint32_t count = Get16(data + 16u);
    size_t at = kHeaderBytes;
    for (uint32_t i = 0u; i < count; ++i) {
        if (size - at < 6u) {
            return; // truncated: drop the whole quantum
        }
        const uint32_t rate = Get16(data + at);
        const uint8_t aid = data[at + 2u];
        const uint8_t channel = data[at + 3u];
        const size_t length = Get16(data + at + 4u);
        at += 6u;
        if (length > kMaxFrameBytes || size - at < length) {
            return;
        }
        frames.push_back({static_cast<uint16_t>(rate), aid, channel, std::vector<uint8_t>(data + at, data + at + length)});
        at += length;
    }
    Peer& peer = PeerAt(address, port);
    std::copy(data + 10u, data + 16u, peer.mac.begin());
    peer.waited_for = true;
    peer.quanta.push_back(std::move(frames));
    while (peer.quanta.size() > kMaxQueuedQuanta) {
        peer.quanta.pop_front(); // it ran far ahead of us: drop the oldest
    }
}


UdpWifiLink::Peer& UdpWifiLink::PeerAt(uint32_t address, uint16_t port) {
    for (Peer& peer : peers_) {
        if (peer.address == address && peer.port == port) {
            return peer;
        }
    }
    peers_.push_back(Peer{});
    peers_.back().address = address;
    peers_.back().port = port;
    return peers_.back();
}


void UdpWifiLink::Exchange(const MacAddress& mac, std::vector<WifiPacket>& sent, std::vector<WifiPacket>& received,
                           std::vector<MacAddress>& peers) {
    received.clear();
    peers.clear();
    if (!open()) {
        return; // empty air
    }
    const bool in_step = wait_ms_ != 0;
    if (in_step || !sent.empty()) {
        ++sequence_;
        const std::vector<uint8_t> message = Message(kQuantum, sequence_, mac, sent);
        if (!in_step || sequence_ % kDiscoveryQuanta == 1u) {
            for (uint32_t i = 0u; i < ports_; ++i) {
                const auto port = static_cast<uint16_t>(first_port_ + i);
                if (port != port_) {
                    SendTo(kLoopback, port, message);
                }
                for (const uint32_t address : lan_addresses_) {
                    SendTo(address, port, message);
                }
            }
        } else {
            for (const Peer& peer : peers_) {
                SendTo(peer.address, peer.port, message);
            }
        }
    }
    ReadPending(0);
    // Wait (bounded) for one quantum from each console we are keeping in step with.
    const Clock::time_point start = Clock::now();
    const Clock::time_point deadline = start + std::chrono::milliseconds(wait_ms_);
    const Clock::time_point spin_until = start + std::chrono::microseconds(kSpinUs);
    while (in_step) {
        bool waiting = false;
        for (const Peer& peer : peers_) {
            waiting = waiting || (peer.waited_for && peer.quanta.empty());
        }
        if (!waiting) {
            break;
        }
        // The other window usually answers within microseconds; sleeping 3900 times per emulated
        // second would cost far more than the CPU a short spin uses.
        if (Clock::now() < spin_until) {
            ReadPending(0);
            continue;
        }
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) {
            for (Peer& peer : peers_) {
                if (peer.quanta.empty()) {
                    peer.waited_for = false; // paused or gone: not waited for until it sends again
                }
            }
            break;
        }
        ReadPending(static_cast<int>(std::max<long long>(left, 1)));
    }
    for (Peer& peer : peers_) {
        // All of it: taking one quantum per exchange would keep any backlog forever, and everything
        // from that console would stay late (replies then miss W_CMD_COUNT).
        // shortcut: frames queued during a long pause arrive in one instant, so a session can end in
        // the game's communication error (seen at 2 s, not at 0.3 s); pace them if a game needs more.
        for (std::vector<WifiPacket>& quantum : peer.quanta) {
            for (WifiPacket& packet : quantum) {
                received.push_back(std::move(packet));
            }
        }
        peer.quanta.clear();
        if (peer.waited_for) {
            peers.push_back(peer.mac);
        }
    }
}


void UdpWifiLink::Leave() {
    if (!open()) {
        return;
    }
    const std::vector<uint8_t> message = Message(kLeave, sequence_, MacAddress{}, {});
    for (const Peer& peer : peers_) {
        SendTo(peer.address, peer.port, message);
    }
    peers_.clear();
}

// WFC's only host-network boundary. Every instance is created on demand by an
// explicitly enabled AP, after association and validation of a guest packet.
std::unique_ptr<WfcHostSocket> WfcHostSocket::Connect(bool tcp, uint32_t address, uint16_t port) {
#ifdef _WIN32
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return {};
    const SOCKET s = ::socket(AF_INET, tcp ? SOCK_STREAM : SOCK_DGRAM, tcp ? IPPROTO_TCP : IPPROTO_UDP);
    if (s == INVALID_SOCKET) { WSACleanup(); return {}; }
    u_long nonblocking = 1;
    if (::ioctlsocket(s, FIONBIO, &nonblocking) != 0) {
        ::closesocket(s); WSACleanup(); return {};
    }
    const sockaddr_in destination = SocketAddress(address, port);
    const int result = ::connect(s, reinterpret_cast<const sockaddr*>(&destination), sizeof(destination));
    if (result != 0 && (!tcp || WSAGetLastError() != WSAEWOULDBLOCK)) {
        ::closesocket(s); WSACleanup(); return {};
    }
    auto out = std::unique_ptr<WfcHostSocket>(new WfcHostSocket());
    out->socket_ = static_cast<uintptr_t>(s);
    out->status_ = result == 0 ? Status::Ready : Status::Connecting;
    return out;
#else
    (void)tcp; (void)address; (void)port;
    return {};
#endif
}

WfcHostSocket::~WfcHostSocket() {
#ifdef _WIN32
    if (socket_ != ~uintptr_t{0}) { ::closesocket(static_cast<SOCKET>(socket_)); WSACleanup(); }
#endif
}

WfcHostSocket::Status WfcHostSocket::Poll() {
#ifdef _WIN32
    if (status_ == Status::Connecting) {
        const SOCKET s = static_cast<SOCKET>(socket_);
        fd_set writable, failed;
        FD_ZERO(&writable); FD_ZERO(&failed);
        FD_SET(s, &writable); FD_SET(s, &failed);
        timeval timeout{};
        const int ready = ::select(0, nullptr, &writable, &failed, &timeout);
        if (ready == SOCKET_ERROR) status_ = Status::Failed;
        else if (ready > 0) {
            int error = 0, size = sizeof(error);
            status_ = ::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) == 0
                && error == 0 && !FD_ISSET(s, &failed) ? Status::Ready : Status::Failed;
        }
    }
#endif
    return status_;
}

int WfcHostSocket::Send(const uint8_t* data, size_t size) {
#ifdef _WIN32
    const int result = ::send(static_cast<SOCKET>(socket_), reinterpret_cast<const char*>(data), static_cast<int>(size), 0);
    return result >= 0 ? result : WSAGetLastError() == WSAEWOULDBLOCK ? -1 : -2;
#else
    (void)data; (void)size; return -2;
#endif
}

int WfcHostSocket::Receive(uint8_t* data, size_t size) {
#ifdef _WIN32
    const int result = ::recv(static_cast<SOCKET>(socket_), reinterpret_cast<char*>(data), static_cast<int>(size), 0);
    return result >= 0 ? result : WSAGetLastError() == WSAEWOULDBLOCK ? -1 : -2;
#else
    (void)data; (void)size; return -2;
#endif
}

void WfcHostSocket::ShutdownSend() {
#ifdef _WIN32
    ::shutdown(static_cast<SOCKET>(socket_), SD_SEND);
#endif
}

} // namespace emugbds::inds
