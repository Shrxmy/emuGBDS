#include "emugbds/inds/WfcAccessPoint.h"
#include "emugbds/inds/WfcHostSocket.h"
#include "emugbds/inds/Wifi.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace emugbds::inds {
namespace {
using Bytes = std::vector<uint8_t>;
using Clock = std::chrono::steady_clock;
constexpr MacAddress kBroadcast = {255, 255, 255, 255, 255, 255};
constexpr uint8_t kSnap[] = {0xAA, 0xAA, 3, 0, 0, 0};
constexpr size_t kMaxFlows = 64, kBuffer = 32768, kMss = 1200;
uint16_t Be16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8u) | p[1]); }
uint32_t Be32(const uint8_t* p) { return (static_cast<uint32_t>(Be16(p)) << 16u) | Be16(p + 2); }
uint16_t Le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8u)); }
void Set16(Bytes& b, size_t at, uint32_t n) { b[at] = static_cast<uint8_t>(n >> 8u); b[at + 1] = static_cast<uint8_t>(n); }
void Set32(Bytes& b, size_t at, uint32_t n) { Set16(b, at, n >> 16u); Set16(b, at + 2, n); }
void Little(Bytes& b, uint16_t n) { b.push_back(static_cast<uint8_t>(n)); b.push_back(static_cast<uint8_t>(n >> 8u)); }
uint32_t Sum(const uint8_t* p, size_t size, uint32_t sum = 0) {
    while (size >= 2) { sum += Be16(p); p += 2; size -= 2; }
    if (size) sum += static_cast<uint32_t>(*p) << 8u;
    return sum;
}
uint16_t Finish(uint32_t sum) {
    while (sum >> 16u) sum = (sum & 65535u) + (sum >> 16u);
    return static_cast<uint16_t>(~sum);
}
uint16_t Check(const uint8_t* p, size_t size) { return Finish(Sum(p, size)); }
uint16_t TransportCheck(uint32_t src, uint32_t dst, uint8_t proto, const uint8_t* p, size_t size) {
    return Finish(Sum(p, size, (src >> 16u) + (src & 65535u) + (dst >> 16u) + (dst & 65535u)
        + proto + static_cast<uint32_t>(size)));
}
bool MacAt(const Bytes& b, size_t at, const MacAddress& mac) {
    return b.size() >= at + 6 && std::equal(mac.begin(), mac.end(), b.begin() + at);
}
bool Unicast(uint32_t ip) { return (ip >> 24u) != 0 && (ip >> 24u) < 224 && (ip & 255u) != 255u; }
// Validate every information element, including elements after SSID.
bool Ssid(const Bytes& b, size_t at, bool wildcard) {
    bool found = false;
    while (at < b.size()) {
        if (b.size() - at < 2 || b[at + 1] > b.size() - at - 2) return false;
        const size_t n = b[at + 1];
        if (b[at] == 0) {
            if (found || !((n == 0 && wildcard) || (n == 7 && std::memcmp(b.data() + at + 2, "emuGBDS", 7) == 0))) return false;
            found = true;
        }
        at += n + 2;
    }
    return found;
}
} // namespace

struct WfcAccessPoint::Impl {
    struct Flow {
        bool tcp = false, dead = false, established = false, guest_fin = false, shutdown = false, host_fin = false, fin_sent = false;
        uint32_t remote = 0, guest = 0, receive_next = 0, send_next = 0, outstanding_end = 0;
        uint16_t guest_port = 0, remote_port = 0, window = 0, mss = kMss;
        unsigned retries = 0;
        std::unique_ptr<WfcHostSocket> socket;
        Bytes to_host, outstanding;
        Clock::time_point touched = Clock::now(), retry_at{};
    };
    bool enabled = false, authenticated = false, associated = false;
    uint32_t dns = kGateway, initial_sequence = 0x45470000u;
    uint64_t time_us = 0, next_beacon = 0;
    uint16_t sequence = 0, ip_id = 0, last_data_sequence = 0;
    bool have_data_sequence = false;
    size_t opened = 0;
    MacAddress client{};
    std::vector<Flow> flows;
    std::vector<WifiPacket>* output = nullptr;

    Bytes Header(uint16_t fc, const MacAddress& to) {
        Bytes b;
        Little(b, fc); Little(b, 0);
        b.insert(b.end(), to.begin(), to.end());
        b.insert(b.end(), kBssid.begin(), kBssid.end());
        b.insert(b.end(), kBssid.begin(), kBssid.end());
        Little(b, static_cast<uint16_t>((sequence++ & 4095u) << 4u));
        return b;
    }
    void Emit(Bytes b) {
        if (output->size() < 64) output->push_back({10, 0, 1, std::move(b)});
    }
    void Advertisement(uint16_t fc, const MacAddress& to) {
        Bytes b = Header(fc, to);
        for (unsigned i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>(time_us >> (i * 8u)));
        Little(b, 100); Little(b, 0x0021); // 100 TU, ESS + short preamble, no privacy
        const uint8_t ies[] = {0, 7, 'e', 'm', 'u', 'G', 'B', 'D', 'S', 1, 2, 0x82, 0x84, 3, 1, 1, 5, 4, 0, 1, 0, 0};
        b.insert(b.end(), std::begin(ies), std::end(ies));
        Emit(std::move(b));
    }
    void Llc(uint16_t type, const Bytes& payload, bool broadcast = false) {
        Bytes b = Header(0x0208, broadcast ? kBroadcast : client); // FromDS
        b.insert(b.end(), std::begin(kSnap), std::end(kSnap));
        b.push_back(static_cast<uint8_t>(type >> 8u)); b.push_back(static_cast<uint8_t>(type));
        b.insert(b.end(), payload.begin(), payload.end()); Emit(std::move(b));
    }
    void Ip(uint32_t src, uint32_t dst, uint8_t protocol, const Bytes& payload, bool broadcast = false) {
        Bytes b(20, 0);
        b[0] = 0x45; Set16(b, 2, static_cast<uint32_t>(20 + payload.size())); Set16(b, 4, ip_id++);
        Set16(b, 6, 0x4000); b[8] = 64; b[9] = protocol; Set32(b, 12, src); Set32(b, 16, dst);
        Set16(b, 10, Check(b.data(), b.size()));
        b.insert(b.end(), payload.begin(), payload.end()); Llc(0x0800, b, broadcast);
    }
    void Udp(uint32_t src, uint32_t dst, uint16_t sport, uint16_t dport, const Bytes& payload, bool broadcast = false) {
        Bytes b(8, 0); Set16(b, 0, sport); Set16(b, 2, dport); Set16(b, 4, static_cast<uint32_t>(8 + payload.size()));
        b.insert(b.end(), payload.begin(), payload.end());
        const auto check = TransportCheck(src, dst, 17, b.data(), b.size()); Set16(b, 6, check ? check : 65535);
        Ip(src, dst, 17, b, broadcast);
    }
    void Tcp(Flow& f, uint8_t flags, const Bytes& payload = {}) {
        const bool syn = (flags & 2) != 0;
        Bytes b(syn ? 24 : 20, 0);
        Set16(b, 0, f.remote_port); Set16(b, 2, f.guest_port); Set32(b, 4, f.send_next); Set32(b, 8, f.receive_next);
        b[12] = syn ? 0x60 : 0x50; b[13] = flags; Set16(b, 14, static_cast<uint32_t>(kBuffer - f.to_host.size()));
        if (syn) { b[20] = 2; b[21] = 4; Set16(b, 22, kMss); }
        b.insert(b.end(), payload.begin(), payload.end());
        Set16(b, 16, TransportCheck(f.remote, f.guest, 6, b.data(), b.size()));
        if (syn || (flags & 1) || !payload.empty()) {
            f.outstanding = b; f.send_next += static_cast<uint32_t>(payload.size()) + (syn ? 1 : 0) + ((flags & 1) ? 1 : 0);
            f.outstanding_end = f.send_next; f.retry_at = Clock::now() + std::chrono::milliseconds(500); f.retries = 0;
        }
        Ip(f.remote, f.guest, 6, b);
    }
    void Reset(Flow& f) { Tcp(f, 0x14); f.dead = true; }
    void Arp(const uint8_t* p, size_t size) {
        if (size < 28 || Be16(p) != 1 || Be16(p + 2) != 0x0800 || p[4] != 6 || p[5] != 4 || Be16(p + 6) != 1
            || Be32(p + 24) != kGateway || !std::equal(client.begin(), client.end(), p + 8)) return;
        Bytes b(p, p + 28); Set16(b, 6, 2);
        std::copy_n(p + 8, 10, b.begin() + 18);
        std::copy(kBssid.begin(), kBssid.end(), b.begin() + 8); Set32(b, 14, kGateway); Llc(0x0806, b);
    }
    void Dhcp(const uint8_t* p, size_t size) {
        if (size < 240 || p[0] != 1 || p[1] != 1 || p[2] != 6 || p[3] != 0 || Be32(p + 24) != 0
            || Be32(p + 236) != 0x63825363 || !std::equal(client.begin(), client.end(), p + 28)) return;
        uint8_t type = 0;
        uint32_t requested = 0, server = 0;
        for (size_t at = 240; at < size;) {
            const uint8_t option = p[at++];
            if (option == 255) break;
            if (option == 0) continue;
            if (at >= size) return;
            const size_t n = p[at++];
            if (n > size - at) return;
            if (option == 53) { if (n != 1) return; type = p[at]; }
            if (option == 50) { if (n != 4) return; requested = Be32(p + at); }
            if (option == 54) { if (n != 4) return; server = Be32(p + at); }
            at += n;
        }
        if ((type != 1 && type != 3) || (server && server != kGateway)) return;
        if (type == 3 && ((requested && requested != kClient) || (!requested && Be32(p + 12) != kClient))) return;
        Bytes b(240, 0); b[0] = 2; b[1] = 1; b[2] = 6;
        std::copy_n(p + 4, 4, b.begin() + 4); std::copy_n(p + 10, 2, b.begin() + 10);
        Set32(b, 16, kClient); Set32(b, 20, kGateway); std::copy(client.begin(), client.end(), b.begin() + 28);
        Set32(b, 236, 0x63825363);
        b.insert(b.end(), {53, 1, static_cast<uint8_t>(type == 1 ? 2 : 5)});
        const auto option = [&](uint8_t code, uint32_t value) {
            b.push_back(code); b.push_back(4); const size_t at = b.size(); b.resize(at + 4); Set32(b, at, value);
        };
        // Advertise the gateway as DNS so even a local 127.0.0.1 DNS override works; Open() forwards gateway:53 to `dns`.
        option(54, kGateway); option(51, 86400); option(1, 0xFFFFFF00u); option(3, kGateway); option(6, kGateway); b.push_back(255);
        b.resize(std::max<size_t>(300, b.size()), 0);
        // Broadcasting also works before the DS installs its lease and ARP entry.
        Udp(kGateway, 0xFFFFFFFFu, 67, 68, b, true);
    }
    Flow* Find(bool tcp, uint32_t guest, uint16_t sport, uint32_t remote, uint16_t dport) {
        for (auto& f : flows) if (f.tcp == tcp && f.guest == guest && f.guest_port == sport && f.remote == remote && f.remote_port == dport) return &f;
        return nullptr;
    }
    Flow* Open(bool tcp, uint32_t guest, uint16_t sport, uint32_t remote, uint16_t dport) {
        if (flows.size() >= kMaxFlows) return nullptr;
        const uint32_t destination = remote == kGateway && dport == 53 ? dns : remote;
        if (destination == kGateway || !Unicast(destination) || destination == kClient || dport == 0 || sport == 0) return nullptr;
        auto socket = WfcHostSocket::Connect(tcp, destination, dport);
        if (!socket) return nullptr;
        ++opened;
        flows.emplace_back(); auto& f = flows.back(); f.tcp = tcp; f.guest = guest; f.remote = remote;
        f.guest_port = sport; f.remote_port = dport; f.socket = std::move(socket); return &f;
    }
    void TcpInput(uint32_t src, uint32_t dst, const uint8_t* p, size_t size) {
        if (size < 20 || TransportCheck(src, dst, 6, p, size) != 0) return;
        const size_t header = (p[12] >> 4u) * 4u;
        if (header < 20 || header > size) return;
        const uint8_t flags = p[13]; const uint32_t seq = Be32(p + 4), ack = Be32(p + 8);
        Flow* f = Find(true, src, Be16(p), dst, Be16(p + 2));
        if (!f) {
            if ((flags & 0x17) != 2 || size != header) return;
            uint16_t mss = kMss;
            for (size_t at = 20; at < header;) {
                const uint8_t kind = p[at++];
                if (kind == 0) break;
                if (kind == 1) continue;
                if (at >= header) return;
                const size_t length = p[at++];
                if (length < 2 || length - 2 > header - at) return;
                if (kind == 2) { if (length != 4 || Be16(p + at) == 0) return; mss = std::min<uint16_t>(mss, Be16(p + at)); }
                at += length - 2;
            }
            f = Open(true, src, Be16(p), dst, Be16(p + 2));
            if (!f) {
                Flow refused; refused.remote = dst; refused.guest = src; refused.remote_port = Be16(p + 2); refused.guest_port = Be16(p);
                refused.receive_next = seq + 1; Tcp(refused, 0x14); return;
            }
            f->receive_next = seq + 1; f->send_next = initial_sequence; initial_sequence += 0x10001u;
            f->window = Be16(p + 14); f->mss = mss; return;
        }
        if (f->dead) return;
        if (flags & 4) { if (seq == f->receive_next) f->dead = true; return; }
        if (flags & 2) { // A repeated SYN must never open a second host connection.
            if (seq + 1 == f->receive_next && !f->established && !f->outstanding.empty()) Ip(f->remote, f->guest, 6, f->outstanding);
            return;
        }
        if (!(flags & 16)) return;
        const size_t bytes = size - header;
        size_t skipped = 0;
        if (seq != f->receive_next) {
            if (static_cast<int32_t>(seq - f->receive_next) > 0) { Tcp(*f, 0x10); return; }
            skipped = f->receive_next - seq;
            // A retransmission can overlap bytes already accepted. Keep only its new tail.
            if (skipped > bytes || (skipped == bytes && !(flags & 1))) { Tcp(*f, 0x10); return; }
        }
        if (f->guest_fin && (bytes || (flags & 1))) { Tcp(*f, 0x10); return; }
        if (static_cast<int32_t>(ack - f->send_next) > 0) { Tcp(*f, 0x10); return; }
        if (!f->outstanding.empty() && ack == f->outstanding_end) {
            f->outstanding.clear(); f->established = true;
        }
        if (!f->established) return;
        f->window = Be16(p + 14); f->touched = Clock::now();
        if (bytes - skipped > kBuffer - f->to_host.size()) { Tcp(*f, 0x10); return; }
        f->to_host.insert(f->to_host.end(), p + header + skipped, p + size); f->receive_next += static_cast<uint32_t>(bytes - skipped);
        if (flags & 1) { f->guest_fin = true; ++f->receive_next; }
        if (bytes || (flags & 1)) Tcp(*f, 0x10);
        if (f->guest_fin && f->fin_sent && f->outstanding.empty()) f->dead = true;
    }
    void Ipv4(const uint8_t* p, size_t size) {
        if (size < 20 || (p[0] >> 4u) != 4) return;
        const size_t header = (p[0] & 15u) * 4u, total = Be16(p + 2);
        if (header < 20 || header > size || total < header || total > size || Check(p, header) != 0 || (Be16(p + 6) & 0xBFFFu) != 0 || p[8] == 0) return;
        const uint32_t src = Be32(p + 12), dst = Be32(p + 16);
        const uint8_t protocol = p[9]; p += header; size = total - header;
        if (protocol == 17 && size >= 8) {
            const size_t length = Be16(p + 4);
            if (length < 8 || length > size || (Be16(p + 6) && TransportCheck(src, dst, 17, p, length) != 0)) return;
            const uint16_t sport = Be16(p), dport = Be16(p + 2);
            if (sport == 68 && dport == 67 && (dst == 0xFFFFFFFFu || dst == kGateway) && (src == 0 || src == kClient)) {
                Dhcp(p + 8, length - 8); return;
            }
            if (src != kClient || !Unicast(dst) || length > 1480) return;
            Flow* f = Find(false, src, sport, dst, dport);
            if (!f) f = Open(false, src, sport, dst, dport);
            if (f) { f->touched = Clock::now(); if (f->socket->Send(p + 8, length - 8) == -2) f->dead = true; }
        } else if (src == kClient && protocol == 1 && dst == kGateway && size >= 8 && size <= 1480 && p[0] == 8 && p[1] == 0 && Check(p, size) == 0) {
            Bytes b(p, p + size); b[0] = 0; Set16(b, 2, 0); Set16(b, 2, Check(b.data(), b.size())); Ip(kGateway, src, 1, b);
        } else if (src == kClient && protocol == 6 && Unicast(dst)) TcpInput(src, dst, p, size);
    }
    void Input(const WifiPacket& packet) {
        const Bytes& b = packet.frame;
        if ((packet.channel != 0 && packet.channel != 1) || b.size() < 24 || b.size() > 2400 || !MacAt(b, 10, client)) return;
        const uint16_t fc = Le16(b.data());
        if ((fc & 0xC603u) != 0) return; // version, protection, fragmentation and FromDS unsupported
        if ((fc & 0x000Cu) == 0) {
            if ((fc & 0x0300u) != 0 || (!MacAt(b, 4, kBssid) && !MacAt(b, 4, kBroadcast))) return;
            const uint8_t subtype = b[0] >> 4u;
            if (subtype == 4 && Ssid(b, 24, true)) Advertisement(0x0050, client);
            else if (!MacAt(b, 4, kBssid) || !MacAt(b, 16, kBssid)) return;
            else if (subtype == 11 && b.size() >= 30 && Le16(b.data() + 26) == 1) {
                const bool open = Le16(b.data() + 24) == 0;
                if (open && !authenticated) { authenticated = true; associated = false; }
                Bytes reply = Header(0x00B0, client); Little(reply, Le16(b.data() + 24)); Little(reply, 2); Little(reply, open ? 0 : 13); Emit(std::move(reply));
            } else if ((subtype == 0 || subtype == 2) && b.size() >= (subtype == 0 ? 28u : 34u)
                && Ssid(b, subtype == 0 ? 28 : 34, false)) {
                Bytes reply = Header(subtype == 0 ? 0x0010 : 0x0030, client); Little(reply, 0x0021);
                Little(reply, authenticated ? 0 : 9); Little(reply, authenticated ? 0xC001 : 0);
                reply.insert(reply.end(), {1, 2, 0x82, 0x84}); associated = authenticated; Emit(std::move(reply));
            } else if ((subtype == 10 || subtype == 12) && b.size() >= 26) {
                associated = false; if (subtype == 12) authenticated = false; flows.clear(); have_data_sequence = false;
            }
        } else if ((fc & 0x03FCu) == 0x0108u && associated && MacAt(b, 4, kBssid) && b.size() >= 32
            && std::equal(std::begin(kSnap), std::end(kSnap), b.begin() + 24) && (Le16(b.data() + 22) & 15u) == 0) {
            const uint16_t seq = Le16(b.data() + 22);
            if ((fc & 0x0800u) && have_data_sequence && seq == last_data_sequence) return;
            last_data_sequence = seq; have_data_sequence = true;
            const uint16_t ether = Be16(b.data() + 30);
            if (ether == 0x0806) Arp(b.data() + 32, b.size() - 32);
            if (ether == 0x0800) Ipv4(b.data() + 32, b.size() - 32);
        }
    }
    void Poll() {
        if (flows.empty()) return;
        const auto now = Clock::now();
        std::array<uint8_t, 65536> buffer;
        for (auto& f : flows) {
            if (f.dead) continue;
            if (now - f.touched > std::chrono::seconds(f.tcp ? 120 : 60)) { if (f.tcp) Reset(f); else f.dead = true; continue; }
            const auto status = f.socket->Poll();
            if (status == WfcHostSocket::Status::Failed) { if (f.tcp) Reset(f); else f.dead = true; continue; }
            if (status == WfcHostSocket::Status::Connecting) continue;
            if (!f.tcp) {
                for (unsigned i = 0; i < 4; ++i) {
                    const int n = f.socket->Receive(buffer.data(), buffer.size());
                    if (n == -2) { f.dead = true; break; }
                    if (n < 0) break;
                    if (n <= 1472) Udp(f.remote, f.guest, f.remote_port, f.guest_port, Bytes(buffer.begin(), buffer.begin() + n));
                    f.touched = now;
                }
                continue;
            }
            if (!f.established && f.outstanding.empty()) Tcp(f, 0x12);
            if (!f.outstanding.empty() && now >= f.retry_at) {
                if (++f.retries > 10) { Reset(f); continue; }
                Ip(f.remote, f.guest, 6, f.outstanding); f.retry_at = now + std::chrono::milliseconds(500);
            }
            if (!f.established) continue;
            if (!f.to_host.empty()) {
                const int n = f.socket->Send(f.to_host.data(), f.to_host.size());
                if (n == -2) { Reset(f); continue; }
                if (n > 0) { f.to_host.erase(f.to_host.begin(), f.to_host.begin() + n); Tcp(f, 0x10); }
            }
            if (f.guest_fin && f.to_host.empty() && !f.shutdown) { f.socket->ShutdownSend(); f.shutdown = true; }
            if (!f.outstanding.empty()) continue; // one segment in flight; bounds buffering and respects the guest's window
            if (!f.host_fin && f.window != 0) {
                const int n = f.socket->Receive(buffer.data(), std::min<size_t>(f.mss, f.window));
                if (n == -2) { Reset(f); continue; }
                if (n > 0) { Tcp(f, 0x18, Bytes(buffer.begin(), buffer.begin() + n)); f.touched = now; continue; }
                if (n == 0) f.host_fin = true;
            }
            if (f.host_fin && !f.fin_sent && f.window != 0) { Tcp(f, 0x11); f.fin_sent = true; }
        }
        flows.erase(std::remove_if(flows.begin(), flows.end(), [](const Flow& f) { return f.dead; }), flows.end());
    }
};

std::optional<uint32_t> WfcAccessPoint::ParseDns(const std::string& text) {
    if (text.empty()) return kGateway;
    uint32_t value = 0; size_t at = 0;
    for (int part = 0; part < 4; ++part) {
        if (part && (at == text.size() || text[at++] != '.')) return {};
        const size_t start = at; unsigned octet = 0;
        while (at < text.size() && text[at] >= '0' && text[at] <= '9' && at - start < 3) octet = octet * 10 + static_cast<unsigned>(text[at++] - '0');
        if (at == start || octet > 255 || (at - start > 1 && text[start] == '0')) return {};
        value = (value << 8u) | octet;
    }
    if (at != text.size() || !Unicast(value)) return {};
    return value;
}
WfcAccessPoint::WfcAccessPoint(bool enabled, const std::string& dns) : impl_(std::make_unique<Impl>()) {
    const auto parsed = ParseDns(dns); impl_->enabled = enabled && parsed.has_value(); impl_->dns = parsed.value_or(kGateway);
}
WfcAccessPoint::~WfcAccessPoint() = default;
bool WfcAccessPoint::enabled() const noexcept { return impl_->enabled; }
size_t WfcAccessPoint::active_sockets() const noexcept { return impl_->flows.size(); }
size_t WfcAccessPoint::sockets_opened() const noexcept { return impl_->opened; }
void WfcAccessPoint::Leave() {
    impl_->flows.clear(); impl_->authenticated = impl_->associated = false; impl_->have_data_sequence = false; impl_->next_beacon = 0;
}
void WfcAccessPoint::Exchange(const MacAddress& mac, std::vector<WifiPacket>& sent, std::vector<WifiPacket>& received,
                              std::vector<MacAddress>& peers) {
    received.clear(); peers.clear();
    if (!impl_->enabled) return;
    if (impl_->client != mac) { Leave(); impl_->client = mac; }
    impl_->output = &received; peers.push_back(kBssid);
    impl_->time_us += Wifi::kQuantumUs;
    if (impl_->time_us >= impl_->next_beacon) { impl_->Advertisement(0x0080, kBroadcast); impl_->next_beacon = impl_->time_us + 102400; }
    size_t budget = 64;
    for (const auto& p : sent) { if (budget-- == 0) break; impl_->Input(p); }
    impl_->Poll(); impl_->output = nullptr;
}

} // namespace emugbds::inds
