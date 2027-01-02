#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#undef small
#endif
#include "TestSupport.h"
#include "emugbds/core/ConsoleClock.h"
#include "emugbds/core/StateStream.h"
#include "emugbds/inds/WfcAccessPoint.h"
#include <thread>

namespace emugbds::tests {
namespace {

// Synthetic 802.11 guest. All network destinations in this test are numeric loopback.
struct WfcGuest {
    using Bytes = std::vector<uint8_t>;
    using Ap = emugbds::inds::WfcAccessPoint;
    using Packet = emugbds::inds::WifiPacket;
    emugbds::inds::MacAddress mac{0x02, 0, 0, 0, 0, 2};
    uint16_t sequence = 0;
    static uint16_t R16(const Bytes& b, size_t at) { return static_cast<uint16_t>((b[at] << 8) | b[at + 1]); }
    static uint32_t R32(const Bytes& b, size_t at) { return (static_cast<uint32_t>(R16(b, at)) << 16) | R16(b, at + 2); }
    static void W16(Bytes& b, size_t at, uint32_t n) { b[at] = static_cast<uint8_t>(n >> 8); b[at + 1] = static_cast<uint8_t>(n); }
    static void W32(Bytes& b, size_t at, uint32_t n) { W16(b, at, n >> 16); W16(b, at + 2, n); }
    static uint16_t Check(const Bytes& b) {
        uint32_t sum = 0;
        for (size_t i = 0; i < b.size(); i += 2) sum += (static_cast<uint32_t>(b[i]) << 8) | (i + 1 < b.size() ? b[i + 1] : 0);
        while (sum > 65535) sum = (sum & 65535) + (sum >> 16);
        return static_cast<uint16_t>(~sum);
    }
    static uint16_t Transport(uint32_t src, uint32_t dst, uint8_t proto, const Bytes& segment) {
        Bytes pseudo(12, 0); W32(pseudo, 0, src); W32(pseudo, 4, dst); pseudo[9] = proto; W16(pseudo, 10, static_cast<uint32_t>(segment.size()));
        pseudo.insert(pseudo.end(), segment.begin(), segment.end()); return Check(pseudo);
    }
    Bytes Frame(uint16_t fc, const Bytes& body = {}) {
        Bytes b(24, 0); b[0] = static_cast<uint8_t>(fc); b[1] = static_cast<uint8_t>(fc >> 8);
        std::copy(Ap::kBssid.begin(), Ap::kBssid.end(), b.begin() + 4);
        std::copy(mac.begin(), mac.end(), b.begin() + 10);
        std::copy(Ap::kBssid.begin(), Ap::kBssid.end(), b.begin() + 16);
        const uint16_t seq = static_cast<uint16_t>(sequence++ << 4);
        b[22] = static_cast<uint8_t>(seq); b[23] = static_cast<uint8_t>(seq >> 8);
        b.insert(b.end(), body.begin(), body.end()); return b;
    }
    std::vector<Packet> Exchange(Ap& ap, Bytes frame = {}) {
        std::vector<Packet> sent, received;
        std::vector<emugbds::inds::MacAddress> peers;
        if (!frame.empty()) sent.push_back({10, 0, 1, std::move(frame)});
        ap.Exchange(mac, sent, received, peers); return received;
    }
    bool Associate(Ap& ap) {
        Exchange(ap);
        auto auth = Exchange(ap, Frame(0xB0, {0, 0, 1, 0, 0, 0}));
        auto assoc = Exchange(ap, Frame(0x00, {0x21, 0, 1, 0, 0, 7, 'e', 'm', 'u', 'G', 'B', 'D', 'S', 1, 2, 0x82, 0x84}));
        return auth.size() == 1 && auth[0].frame.size() == 30 && auth[0].frame[26] == 2 && auth[0].frame[28] == 0
            && assoc.size() == 1 && assoc[0].frame.size() >= 30 && assoc[0].frame[26] == 0 && assoc[0].frame[28] == 1 && assoc[0].frame[29] == 0xC0;
    }
    Bytes Llc(uint16_t ether, const Bytes& payload) {
        Bytes b{0xAA, 0xAA, 3, 0, 0, 0, static_cast<uint8_t>(ether >> 8), static_cast<uint8_t>(ether)};
        b.insert(b.end(), payload.begin(), payload.end()); return Frame(0x0108, b);
    }
    Bytes Ip(uint8_t proto, uint32_t src, uint32_t dst, const Bytes& payload) {
        Bytes b(20, 0); b[0] = 0x45; b[8] = 64; b[9] = proto; W16(b, 2, static_cast<uint32_t>(20 + payload.size()));
        W32(b, 12, src); W32(b, 16, dst); W16(b, 10, Check(b)); b.insert(b.end(), payload.begin(), payload.end()); return Llc(0x0800, b);
    }
    Bytes Udp(uint32_t src, uint32_t dst, uint16_t sport, uint16_t dport, const Bytes& payload) {
        Bytes b(8, 0); W16(b, 0, sport); W16(b, 2, dport); W16(b, 4, static_cast<uint32_t>(8 + payload.size()));
        b.insert(b.end(), payload.begin(), payload.end()); const uint16_t c = Transport(src, dst, 17, b); W16(b, 6, c ? c : 65535);
        return Ip(17, src, dst, b);
    }
    Bytes Tcp(uint16_t port, uint32_t seq, uint32_t ack, uint8_t flags, const Bytes& payload = {}, uint16_t window = 4096) {
        Bytes b(20, 0); W16(b, 0, 49152); W16(b, 2, port); W32(b, 4, seq); W32(b, 8, ack); b[12] = 0x50; b[13] = flags; W16(b, 14, window);
        b.insert(b.end(), payload.begin(), payload.end()); W16(b, 16, Transport(Ap::kClient, 0x7F000001, 6, b));
        return Ip(6, Ap::kClient, 0x7F000001, b);
    }
    static bool ValidIp(const Bytes& frame, uint8_t proto) {
        if (frame.size() < 52 || frame[0] != 8 || frame[1] != 2 || frame[30] != 8 || frame[31] != 0 || frame[41] != proto) return false;
        const Bytes ip(frame.begin() + 32, frame.end());
        if (R16(ip, 2) != ip.size() || Check(Bytes(ip.begin(), ip.begin() + 20)) != 0) return false;
        const Bytes segment(ip.begin() + 20, ip.end());
        return proto == 1 ? Check(segment) == 0 : Transport(R32(ip, 12), R32(ip, 16), proto, segment) == 0;
    }
};

void TestIndsWfcProtocols(TestContext& t) {
    using G = WfcGuest; using Ap = G::Ap; using Bytes = G::Bytes;
    G guest; Ap off;
    for (unsigned i = 0; i < 500; ++i) t.Expect(guest.Exchange(off, guest.Frame(0x40, {0, 0})).empty(), "disabled WFC emits no frames");
    t.Expect(!off.enabled() && off.active_sockets() == 0 && off.sockets_opened() == 0, "disabled WFC opens zero sockets");
    t.Expect(guest.Exchange(off, guest.Udp(Ap::kClient, 0x7F000001, 40000, 5000, {1})).empty()
        && guest.Exchange(off, guest.Tcp(5000, 1000, 0, 2)).empty() && off.sockets_opened() == 0,
        "disabled WFC cannot forward UDP or initiate TCP");
    t.Expect(Ap::ParseDns("") == Ap::kGateway && Ap::ParseDns("127.0.0.1") == 0x7F000001u, "DNS accepts empty or numeric IPv4");
    for (const char* bad : {"localhost", "1.2.3", "1.2.3.256", "01.2.3.4", "127.0.0.1,127.0.0.2", "0.0.0.0", "224.0.0.1", "255.255.255.255"})
        t.Expect(!Ap::ParseDns(bad), "DNS refuses names, malformed and non-unicast addresses");
    Ap invalid(true, "localhost"); t.Expect(!invalid.enabled() && guest.Exchange(invalid).empty(), "invalid DNS fails closed without socket activity");
    Ap ap(true, "127.0.0.1");
    auto frames = guest.Exchange(ap);
    t.Expect(frames.size() == 1 && frames[0].channel == 1 && frames[0].frame[0] == 0x80 && frames[0].frame[36] == 0
        && frames[0].frame[37] == 7 && std::memcmp(frames[0].frame.data() + 38, "emuGBDS", 7) == 0
        && (frames[0].frame[34] & 0x11) == 1, "beacon advertises open emuGBDS on channel 1");
    bool periodic = false;
    for (unsigned i = 0; i < 400; ++i) if (!guest.Exchange(ap).empty()) periodic = true;
    t.Expect(periodic, "beacons repeat every 100 TU of emulated time");
    frames = guest.Exchange(ap, guest.Frame(0x40, {0, 0}));
    t.Expect(frames.size() == 1 && frames[0].frame[0] == 0x50, "wildcard probe receives probe response");
    t.Expect(guest.Exchange(ap, guest.Frame(0x40, {0, 3, 'b', 'a', 'd'})).empty(), "another SSID is ignored");
    t.Expect(guest.Exchange(ap, guest.Udp(Ap::kClient, 0x7F000001, 40000, 5000, {1})).empty()
        && ap.sockets_opened() == 0, "unassociated guest data cannot open host sockets");
    frames = guest.Exchange(ap, guest.Frame(0xB0, {1, 0, 1, 0, 0, 0}));
    t.Expect(frames.size() == 1 && frames[0].frame[28] == 13, "shared-key authentication is refused");
    t.Expect(guest.Associate(ap), "open authentication and association return success and AID 1");
    t.Expect(ap.sockets_opened() == 0, "beacons, probes and association open no host sockets");
    Bytes arp(28, 0); G::W16(arp, 0, 1); G::W16(arp, 2, 0x0800); arp[4] = 6; arp[5] = 4; G::W16(arp, 6, 1);
    std::copy(guest.mac.begin(), guest.mac.end(), arp.begin() + 8); G::W32(arp, 14, Ap::kClient); G::W32(arp, 24, Ap::kGateway);
    frames = guest.Exchange(ap, guest.Llc(0x0806, arp));
    t.Expect(frames.size() == 1 && frames[0].frame.size() == 60 && G::R16(frames[0].frame, 38) == 2
        && G::R32(frames[0].frame, 46) == Ap::kGateway && std::equal(Ap::kBssid.begin(), Ap::kBssid.end(), frames[0].frame.begin() + 40), "ARP resolves the gateway to AP MAC");
    Bytes dhcp(240, 0); dhcp[0] = 1; dhcp[1] = 1; dhcp[2] = 6; G::W32(dhcp, 4, 0x12345678);
    std::copy(guest.mac.begin(), guest.mac.end(), dhcp.begin() + 28); G::W32(dhcp, 236, 0x63825363);
    dhcp.insert(dhcp.end(), {53, 1, 1, 255});
    const auto lease = [&](uint8_t type) {
        const auto result = guest.Exchange(ap, guest.Udp(0, 0xFFFFFFFF, 68, 67, dhcp));
        if (result.size() != 1 || !G::ValidIp(result[0].frame, 17) || result[0].frame.size() < 360) return false;
        const auto& b = result[0].frame;
        if (G::R32(b, 64) != 0x12345678 || G::R32(b, 76) != Ap::kClient || b[302] != type) return false;
        bool dns = false, mask = false, gateway = false;
        for (size_t at = 300; at + 1 < b.size() && b[at] != 255; at += 2 + b[at + 1]) {
            if (b[at] == 6) dns = G::R32(b, at + 2) == Ap::kGateway;
            if (b[at] == 1) mask = G::R32(b, at + 2) == 0xFFFFFF00;
            if (b[at] == 3) gateway = G::R32(b, at + 2) == Ap::kGateway;
        }
        return dns && mask && gateway;
    };
    t.Expect(lease(2), "DHCP Discover/Offer gives client, mask, gateway and configured numeric DNS with valid checksums");
    dhcp[242] = 3; dhcp.pop_back(); dhcp.insert(dhcp.end(), {50, 4, 10, 64, 0, 2, 54, 4, 10, 64, 0, 1, 255});
    t.Expect(lease(5), "DHCP Request/ACK preserves transaction and assigns 10.64.0.2");
    Bytes ping{8, 0, 0, 0, 0x12, 0x34, 0, 1, 'p', 'i', 'n', 'g'}; G::W16(ping, 2, G::Check(ping));
    frames = guest.Exchange(ap, guest.Ip(1, Ap::kClient, Ap::kGateway, ping));
    t.Expect(frames.size() == 1 && G::ValidIp(frames[0].frame, 1) && frames[0].frame[52] == 0
        && G::R16(frames[0].frame, 56) == 0x1234, "gateway ping preserves identifier and payload, with valid ICMP and IP checksums");
    auto malformed = guest.Udp(Ap::kClient, 0x7F000001, 5000, 5001, {1, 2, 3}); malformed.back() ^= 1;
    t.Expect(guest.Exchange(ap, malformed).empty() && ap.sockets_opened() == 0, "bad UDP checksum cannot open a socket");
    malformed = guest.Udp(Ap::kClient, 0x7F000001, 5000, 5001, {1, 2, 3}); malformed[42] ^= 1;
    t.Expect(guest.Exchange(ap, malformed).empty() && ap.sockets_opened() == 0, "bad IPv4 checksum cannot open a socket");
    malformed = guest.Udp(Ap::kClient, 0x7F000001, 5000, 5001, {1, 2, 3});
    G::W16(malformed, 38, 0x2000); G::W16(malformed, 42, 0);
    G::W16(malformed, 42, G::Check(Bytes(malformed.begin() + 32, malformed.begin() + 52)));
    t.Expect(guest.Exchange(ap, malformed).empty() && ap.sockets_opened() == 0, "IPv4 fragments with valid header checksum cannot open sockets");
    guest.Exchange(ap, guest.Frame(0xA0, {1, 0}));
    t.Expect(guest.Exchange(ap, guest.Ip(1, Ap::kClient, Ap::kGateway, ping)).empty(), "disassociation stops guest data");
    t.Expect(guest.Associate(ap), "client may associate again"); guest.Exchange(ap, guest.Frame(0xC0, {1, 0}));
    t.Expect(ap.active_sockets() == 0 && guest.Exchange(ap, guest.Ip(1, Ap::kClient, Ap::kGateway, ping)).empty(), "deauthentication stops guest data and closes flows");
}

#ifdef _WIN32
struct WfcLoopbackServer {
    SOCKET socket = INVALID_SOCKET;
    uint16_t port = 0;
    explicit WfcLoopbackServer(bool tcp, bool listen = true) {
        socket = ::socket(AF_INET, tcp ? SOCK_STREAM : SOCK_DGRAM, tcp ? IPPROTO_TCP : IPPROTO_UDP);
        if (socket == INVALID_SOCKET) return;
        sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 || (tcp && listen && ::listen(socket, 1) != 0)) return;
        int size = sizeof(address);
        if (::getsockname(socket, reinterpret_cast<sockaddr*>(&address), &size) != 0) return;
        port = ntohs(address.sin_port); u_long nonblocking = 1; ::ioctlsocket(socket, FIONBIO, &nonblocking);
    }
    ~WfcLoopbackServer() { if (socket != INVALID_SOCKET) ::closesocket(socket); }
};
#endif

void TestIndsWfcLoopback(TestContext& t) {
#ifdef _WIN32
    using G = WfcGuest; using Ap = G::Ap; using Bytes = G::Bytes;
    WSADATA startup{}; const bool started = WSAStartup(MAKEWORD(2, 2), &startup) == 0;
    t.Expect(started, "loopback test network starts"); if (!started) return;
    {
        WfcLoopbackServer udp(false), tcp(true);
        t.Expect(udp.port != 0 && tcp.port != 0, "UDP and TCP test servers bind only ephemeral 127.0.0.1 ports");
        if (!udp.port || !tcp.port) { WSACleanup(); return; }
        G guest; Ap ap(true); t.Expect(guest.Associate(ap), "loopback guest associates independently of local wireless");
        const Bytes message{'l', 'o', 'c', 'a', 'l', '-', 'e', 'c', 'h', 'o'};
        guest.Exchange(ap, guest.Udp(Ap::kClient, 0x7F000001, 40000, udp.port, message));
        bool udp_reply = false;
        for (unsigned i = 0; i < 2000 && !udp_reply; ++i) {
            char b[128]; sockaddr_in from{}; int size = sizeof(from);
            const int n = ::recvfrom(udp.socket, b, sizeof(b), 0, reinterpret_cast<sockaddr*>(&from), &size);
            if (n >= 0) ::sendto(udp.socket, b, n, 0, reinterpret_cast<const sockaddr*>(&from), size);
            for (const auto& p : guest.Exchange(ap)) if (G::ValidIp(p.frame, 17))
                udp_reply = G::R32(p.frame, 44) == 0x7F000001 && G::R16(p.frame, 54) == 40000 && Bytes(p.frame.begin() + 60, p.frame.end()) == message;
            if (!udp_reply) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        t.Expect(udp_reply && ap.active_sockets() == 1, "UDP guest datagram and checksum-valid echo traverse AP and numeric loopback socket");
        guest.Exchange(ap, guest.Udp(Ap::kClient, 0x7F000001, 40000, udp.port, message));
        t.Expect(ap.sockets_opened() == 1, "same UDP tuple reuses its socket");

        uint32_t guest_seq = 1001, server_seq = 0;
        auto replies = guest.Exchange(ap, guest.Tcp(tcp.port, 1000, 0, 2));
        SOCKET accepted = INVALID_SOCKET;
        bool synack = false;
        for (unsigned i = 0; i < 2000 && (!synack || accepted == INVALID_SOCKET); ++i) {
            if (accepted == INVALID_SOCKET) accepted = ::accept(tcp.socket, nullptr, nullptr);
            for (const auto& p : replies) if (G::ValidIp(p.frame, 6) && p.frame[65] == 0x12 && G::R32(p.frame, 60) == guest_seq) { server_seq = G::R32(p.frame, 56) + 1; synack = true; }
            replies = guest.Exchange(ap);
            if (!synack || accepted == INVALID_SOCKET) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        t.Expect(synack && accepted != INVALID_SOCKET, "TCP nonblocking connect to loopback completes before SYN-ACK, with valid checksums");
        if (accepted != INVALID_SOCKET && synack) {
            u_long nonblocking = 1; ::ioctlsocket(accepted, FIONBIO, &nonblocking);
            guest.Exchange(ap, guest.Tcp(tcp.port, guest_seq, server_seq, 0x10));
            const auto data = guest.Tcp(tcp.port, guest_seq, server_seq, 0x18, message);
            replies = guest.Exchange(ap, data);
            auto duplicate = data; duplicate[1] |= 8; guest.Exchange(ap, duplicate);
            guest_seq += static_cast<uint32_t>(message.size());
            Bytes from_guest; bool echo = false;
            for (unsigned i = 0; i < 2000 && !echo; ++i) {
                char b[128]; const int n = ::recv(accepted, b, sizeof(b), 0);
                if (n > 0) { from_guest.insert(from_guest.end(), b, b + n); ::send(accepted, b, n, 0); }
                for (const auto& p : replies) if (G::ValidIp(p.frame, 6) && (p.frame[65] & 8)) {
                    echo = G::R32(p.frame, 56) == server_seq && G::R32(p.frame, 60) == guest_seq
                        && Bytes(p.frame.begin() + 72, p.frame.end()) == message;
                }
                replies = guest.Exchange(ap);
                if (!echo) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            t.Expect(echo && from_guest == message, "TCP PSH/ACK forwards and echoes exact bytes; Wi-Fi retries do not duplicate host writes");
            bool retransmitted = false;
            const auto retry_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (std::chrono::steady_clock::now() < retry_deadline && !retransmitted) {
                for (const auto& p : guest.Exchange(ap)) if (G::ValidIp(p.frame, 6) && (p.frame[65] & 8))
                    retransmitted = G::R32(p.frame, 56) == server_seq && Bytes(p.frame.begin() + 72, p.frame.end()) == message;
                if (!retransmitted) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            t.Expect(retransmitted, "unacknowledged TCP host data is retransmitted with the same sequence and checksum");
            server_seq += static_cast<uint32_t>(message.size());
            guest.Exchange(ap, guest.Tcp(tcp.port, guest_seq, server_seq, 0x10, {}, 0));
            const char marker = '!'; ::send(accepted, &marker, 1, 0);
            bool zero_window_data = false;
            for (unsigned i = 0; i < 10; ++i) {
                for (const auto& p : guest.Exchange(ap)) if (G::ValidIp(p.frame, 6) && p.frame.size() > 72) zero_window_data = true;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            t.Expect(!zero_window_data, "zero guest receive window prevents host payload delivery");
            replies = guest.Exchange(ap, guest.Tcp(tcp.port, guest_seq, server_seq, 0x10));
            bool resumed = false;
            for (unsigned i = 0; i < 2000 && !resumed; ++i) {
                for (const auto& p : replies) if (G::ValidIp(p.frame, 6) && p.frame.size() == 73 && p.frame[72] == '!')
                    resumed = G::R32(p.frame, 56) == server_seq;
                replies = guest.Exchange(ap);
                if (!resumed) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            t.Expect(resumed, "TCP resumes when guest advertises an open receive window");
            ++server_seq; guest.Exchange(ap, guest.Tcp(tcp.port, guest_seq, server_seq, 0x10));
            replies = guest.Exchange(ap, guest.Tcp(tcp.port, guest_seq, server_seq, 0x11)); ++guest_seq;
            bool eof = false, fin = false;
            for (unsigned i = 0; i < 2000 && !fin; ++i) {
                char b[128]; const int n = ::recv(accepted, b, sizeof(b), 0);
                if (n == 0 && !eof) { eof = true; ::shutdown(accepted, SD_SEND); }
                for (const auto& p : replies) if (G::ValidIp(p.frame, 6) && (p.frame[65] & 1)) {
                    fin = G::R32(p.frame, 56) == server_seq && G::R32(p.frame, 60) == guest_seq;
                }
                replies = guest.Exchange(ap);
                if (!fin) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            t.Expect(eof && fin, "TCP guest FIN reaches host EOF and host FIN returns to guest");
            guest.Exchange(ap, guest.Tcp(tcp.port, guest_seq, server_seq + 1, 0x10));
            t.Expect(ap.active_sockets() == 1, "final TCP ACK cleans the flow while keeping UDP alive");
            ::closesocket(accepted);
        } else if (accepted != INVALID_SOCKET) ::closesocket(accepted);
        WfcLoopbackServer refused(true, false); // bound but deliberately never listening: deterministic local connect failure
        t.Expect(refused.port != 0, "connection-refusal test reserves a loopback TCP port without listening");
        if (refused.port) {
            replies = guest.Exchange(ap, guest.Tcp(refused.port, 2000, 0, 2));
            bool reset = false;
            for (unsigned i = 0; i < 2500 && !reset; ++i) {
                for (const auto& p : replies) if (G::ValidIp(p.frame, 6) && (p.frame[65] & 4)) reset = G::R32(p.frame, 60) == 2001;
                replies = guest.Exchange(ap);
                if (!reset) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            t.Expect(reset && ap.active_sockets() == 1, "failed nonblocking TCP connect returns RST-ACK and closes the flow");
        }
        ap.Leave(); t.Expect(ap.active_sockets() == 0, "leaving the AP closes every host socket");
    }
    WSACleanup();
#else
    (void)t; // The existing host transport is Windows-only; protocol tests run everywhere.
#endif
}

void TestIndsEmptyCardSlot(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm7 = bus.arm7();
    auto& arm9 = bus.arm9();
    arm9.Write16(0x04000204u, 0x0800u);          // EXMEMCNT: NDS slot to the ARM7
    arm7.Write16(0x040001A0u, 0xC000u);          // AUXSPICNT: slot enable, transfer IRQ
    arm7.Write32(0x04000210u, 1u << 19);         // IE: card transfer complete
    arm7.Write32(0x040001A8u, 0x00000090u);      // Command 90h: chip ID
    arm7.Write32(0x040001A4u, 0xA7000000u);      // Start, release reset, 4-byte block
    t.Expect((arm7.Read32(0x040001A4u) & 0x80800000u) == 0x80000000u, "a card transfer is busy, its first word on the way");
    bus.io().AdvanceTimers(0u);
    bus.io().AdvanceTimers((8u + 4u) * 5u - 1u);
    t.Expect((arm7.Read32(0x040001A4u) & 0x00800000u) == 0u, "which comes after the 8 command bytes and its own 4, 5 cycles each");
    bus.io().AdvanceTimers(1u);
    t.Expect((arm7.Read32(0x040001A4u) & 0x80800000u) == 0x80800000u, "card transfer is busy with data ready");
    t.Expect(arm7.Read32(0x04100010u) == 0xFFFFFFFFu, "an empty NDS slot reads all ones");
    t.Expect((arm7.Read32(0x040001A4u) & 0x80800000u) == 0u, "the transfer ends after its last word");
    t.Expect((arm7.Read32(0x04000214u) & (1u << 19)) != 0u, "transfer completion raises the card IRQ on the slot owner");
    t.Expect((arm9.Read32(0x04000214u) & (1u << 19)) == 0u, "the other CPU gets no card IRQ");
    t.Expect(arm9.Read32(0x040001A4u) == 0u, "the CPU without slot rights reads card registers as zero");
    arm9.Write32(0x040001A4u, 0x87000000u);
    t.Expect((arm7.Read32(0x040001A4u) & 0x80000000u) == 0u, "the CPU without slot rights cannot start a transfer");
    arm7.Write32(0x040001A4u, 0x80000000u);      // Reset bit 29 cannot be cleared; zero-length block
    bus.io().AdvanceTimers(8u * 5u);
    t.Expect((arm7.Read32(0x040001A4u) & 0xA0800000u) == 0x20000000u, "a zero-length transfer ends with its command; RESB sticks");

    // Two blocks of 200h bytes at the slow clock, 10h bytes of gap before the first and 3 before the second.
    arm7.Write32(0x040001A4u, 0xAA030010u);
    const auto wait = [&] {
        uint32_t cycles = 0u;
        for (; cycles < 1000u && (arm7.Read32(0x040001A4u) & 0x00800000u) == 0u; ++cycles) {
            bus.io().AdvanceTimers(1u);
        }
        return cycles;
    };
    t.Expect(wait() == (8u + 0x10u + 4u) * 8u, "the leading gap and the slow clock count");
    bool steady = true;
    for (uint32_t word = 1u; word < 0x80u; ++word) {
        arm7.Read32(0x04100010u);
        steady = steady && wait() == 32u;
    }
    t.Expect(steady, "a word every 4 bytes");
    arm7.Read32(0x04100010u);
    t.Expect(wait() == (4u + 3u) * 8u, "a gap before the next 200h bytes");
    bus.io().AdvanceTimers(1000u);
    arm7.Read32(0x04100010u);
    t.Expect((arm7.Read32(0x040001A4u) & 0x00800000u) != 0u, "one word waits in the console while the program does something else");
    arm7.Read32(0x04100010u);
    t.Expect((arm7.Read32(0x040001A4u) & 0x00800000u) == 0u && wait() == 32u, "but not two");
    while ((arm7.Read32(0x040001A4u) & 0x80000000u) != 0u) {
        arm7.Read32(0x04100010u);
    }

    // The same with a DMA per word: only the end of the block is news for the CPUs, and it comes on its exact cycle however
    // the time is cut into slices.
    constexpr uint32_t kLength = (8u + 0x10u + 0x400u + 3u) * 8u;
    for (const uint32_t slice : {0u, 32u}) {
        arm7.Write32(0x04000214u, 1u << 19);
        arm7.Write32(0x040000D4u, 0x04100010u);
        arm7.Write32(0x040000D8u, 0x02000000u);
        arm7.Write32(0x040000DCu, 0xAF000001u); // DMA3: 32 bits, cartridge, repeat, fixed source
        arm7.Write32(0x02000000u + 0x3FCu, 0u);
        arm7.Write32(0x040001A4u, 0xAA030010u);
        t.Expect(bus.io().CyclesUntilEvent() == kLength, "a DMA takes the whole block without a word being an event");
        uint32_t done = 0u;
        while ((arm7.Read32(0x04000214u) & (1u << 19)) == 0u && done < 2u * kLength) {
            const uint32_t cycles = slice == 0u ? bus.io().CyclesUntilEvent() : std::min(slice, bus.io().CyclesUntilEvent());
            bus.io().AdvanceTimers(cycles, slice == 0u);
            done += cycles;
        }
        t.Expect(done == kLength && arm7.Read32(0x02000000u + 0x3FCu) == 0xFFFFFFFFu, "it ends with the last word");
        const uint32_t stalled = bus.io().TakeDmaCycles(1);
        t.Expect(slice == 0u ? stalled > 0u && stalled < 32u : stalled >= 0x100u, "halted CPUs feel only the last word's DMA");
        arm7.Write32(0x040000DCu, 0u);
    }
    arm7.Write32(0x040000DCu, 0xEF000001u); // with an interrupt for every word
    arm7.Write32(0x040001A4u, 0xAA030010u);
    t.Expect(bus.io().CyclesUntilEvent() == (8u + 0x10u + 4u) * 8u, "a word with an interrupt of its own is an event");
}

void TestIndsSpiDevices(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-spi";
    std::filesystem::create_directories(dir);
    const auto firmware = dir / "firmware.bin";
    std::vector<uint8_t> image(0x40000u, 0u);
    image[0x20u] = 0xA1u;
    image[0x21u] = 0xB2u;
    WriteFile(firmware, image);

    emugbds::inds::MemoryBus bus;
    std::string error;
    t.Expect(bus.LoadFirmware(firmware, error), "SPI firmware image loads");
    auto& arm7 = bus.arm7();
    auto exchange = [&](uint16_t spicnt, uint8_t out) {
        arm7.Write16(0x040001C0u, spicnt);
        arm7.Write16(0x040001C2u, out);
        return static_cast<uint8_t>(arm7.Read16(0x040001C2u));
    };
    constexpr uint16_t kFlashHold = 0x8000u | 0x0100u | 0x0800u; // enable, firmware, hold
    constexpr uint16_t kFlashLast = 0x8000u | 0x0100u;
    exchange(kFlashHold, 0x03u); // READ
    exchange(kFlashHold, 0x00u);
    exchange(kFlashHold, 0x00u);
    exchange(kFlashHold, 0x20u);
    t.Expect(exchange(kFlashHold, 0u) == 0xA1u && exchange(kFlashLast, 0u) == 0xB2u, "SPI flash READ streams the firmware image");
    exchange(kFlashHold, 0x9Fu); // RDID
    t.Expect(exchange(kFlashHold, 0u) == 0x20u && exchange(kFlashHold, 0u) == 0x40u && exchange(kFlashLast, 0u) == 0x12u,
        "SPI flash reports a 256 KiB ST M45PE20-style ID");
    exchange(kFlashLast, 0x06u); // WREN
    exchange(kFlashHold, 0x05u); // RDSR
    t.Expect(exchange(kFlashLast, 0u) == 0x02u, "SPI flash status shows write enable");
    exchange(kFlashHold, 0x0Au); // PW at 000100h
    exchange(kFlashHold, 0x00u);
    exchange(kFlashHold, 0x01u);
    exchange(kFlashHold, 0x00u);
    exchange(kFlashLast, 0x5Au);
    t.Expect(bus.firmware_image()[0x100u] == 0x5Au, "SPI flash page write updates the in-memory image");
    t.Expect(bus.io().firmware_revision() == 1u && bus.firmware_save_path() == dir / "firmware.sav",
        "a firmware write is counted for saving to <firmware>.sav");
    // A saved image (settings changed in the firmware menu) is preferred over the dump.
    std::vector<uint8_t> saved = image;
    saved[0x100u] = 0x77u;
    WriteFile(dir / "firmware.sav", saved);
    emugbds::inds::MemoryBus reloaded;
    t.Expect(reloaded.LoadFirmware(firmware, error) && reloaded.firmware_image()[0x100u] == 0x77u,
        "the firmware settings save loads instead of the dump");
    WriteFile(dir / "firmware.sav", std::vector<uint8_t>(0x100u, 0u));
    emugbds::inds::MemoryBus mismatch;
    error.clear();
    t.Expect(!mismatch.LoadFirmware(firmware, error) && !error.empty(), "a firmware save of the wrong size is refused");
    std::filesystem::remove(dir / "firmware.sav");
    exchange(kFlashHold, 0x05u);
    t.Expect(exchange(kFlashLast, 0u) == 0x01u, "the flash is busy writing");
    exchange(kFlashLast, 0x06u); // WREN, which it ignores now
    bus.io().AdvanceTimers(11u * 33514u);
    exchange(kFlashHold, 0x05u);
    t.Expect(exchange(kFlashLast, 0u) == 0x00u, "a completed page write clears write enable");
    exchange(kFlashHold, 0x03u); // READ left held, then the device switches
    exchange(0x8000u | 0x0800u, 0x80u); // power management, hold: must start a new command
    t.Expect(exchange(0x8000u, 0u) == 0x0Du, "switching SPI device ends the held flash command");

    constexpr uint16_t kPowerHold = 0x8000u | 0x0800u; // enable, power management, hold
    constexpr uint16_t kPowerLast = 0x8000u;
    exchange(kPowerHold, 0x00u); // write register 0
    exchange(kPowerLast, 0x05u);
    exchange(kPowerHold, 0x80u); // read register 0
    t.Expect(exchange(kPowerLast, 0u) == 0x05u, "SPI power management registers read back");
    const auto power = [&](uint8_t index, uint8_t out) {
        exchange(kPowerHold, index);
        return exchange(kPowerLast, out);
    };
    power(0x04u, 0x02u);
    t.Expect(power(0x84u, 0u) == 0x42u, "the DS Lite backlight register keeps its fixed bits");
    power(0x02u, 0xFFu);
    power(0x03u, 0xFFu);
    t.Expect(power(0x82u, 0u) == 0x01u && power(0x83u, 0u) == 0x03u, "bits the microphone registers do not have read 0");
    t.Expect(power(0x86u, 0u) == 0x42u && power(0x8Bu, 0u) == 0x03u, "power management registers mirror as on a DS Lite");

    arm7.Write32(0x04000210u, 1u << 23);
    exchange(0x8000u | 0x4000u | 0x0200u, 0x90u); // touchscreen, IRQ enabled
    t.Expect((arm7.Read16(0x040001C0u) & 0x80u) != 0u && (arm7.Read32(0x04000214u) & (1u << 23)) == 0u, "an SPI transfer takes a while");
    bus.io().AdvanceTimers(64u);
    t.Expect((arm7.Read16(0x040001C0u) & 0x80u) == 0u, "8 bits at 4 MHz take 64 cycles");
    t.Expect((arm7.Read32(0x04000214u) & (1u << 23)) != 0u, "an SPI transfer with IRQ enabled raises IF bit 23");

    arm7.Write16(0x04000504u, 0x0200u);
    t.Expect(arm7.Read16(0x04000504u) == 0x0200u, "SOUNDBIAS keeps the value the BIOS ramps");
}

// Everything the touchscreen chip measures besides X, Y and the microphone.
void TestIndsTouchPressure(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm7 = bus.arm7();
    const auto convert = [&](uint32_t channel) {
        const auto exchange = [&](uint16_t spicnt, uint8_t out) {
            arm7.Write16(0x040001C0u, spicnt);
            arm7.Write16(0x040001C2u, out);
            return static_cast<uint8_t>(arm7.Read16(0x040001C2u));
        };
        exchange(0x8A00u, static_cast<uint8_t>(0x80u | (channel << 4u)));
        const uint32_t high = exchange(0x8A00u, 0u);
        return static_cast<int>((high << 5u) | (exchange(0x8200u, 0u) >> 3u));
    };
    t.Expect(convert(3u) == 0 && convert(4u) == 0xFFF, "no pressure while nobody touches the screen");
    const auto resistance = [&] { return convert(5u) * (convert(4u) - convert(3u)) / convert(3u); }; // GBATEK "Touchscreen Pressure"
    bus.io().SetTouch(true, 0x800u, 0x800u);
    const int middle = resistance();
    bus.io().SetTouch(true, 0xC00u, 0x300u);
    t.Expect(middle > 4000 && middle < 6000 && std::abs(resistance() - middle) < 200, "the same pressure everywhere on the screen");
    const double kelvin = (convert(7u) - convert(0u)) * 8568.0 / 4096.0; // GBATEK "Temperature Calculation"
    t.Expect(kelvin > 293.0 && kelvin < 303.0, "room temperature");
    t.Expect(convert(2u) == 0, "the battery input is grounded");
}

// Card commands as the CPU issues them: 8 command bytes at 40001A8h, then a 4-byte or 200h block.
void TestIndsCartridgeReads(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-cart";
    std::filesystem::create_directories(dir);
    std::vector<uint8_t> image(0x20000u, 0u);
    for (size_t i = 0u; i < image.size(); ++i) {
        image[i] = static_cast<uint8_t>(i ^ (i >> 8u));
    }
    WriteFile(dir / "cart.nds", image);
    emugbds::inds::MemoryBus bus;
    std::string error;
    t.Expect(bus.LoadNdsRom(dir / "cart.nds", error), "cartridge image loads");
    auto& arm9 = bus.arm9();
    arm9.Write16(0x040001A0u, 0x8000u); // slot enabled, ROM mode
    bus.io().card().EnterMainDataMode(); // as after the BIOS card boot (or direct boot)
    auto command = [&](uint32_t low, uint32_t high, uint32_t block) {
        arm9.Write32(0x040001A8u, low);
        arm9.Write32(0x040001ACu, high);
        arm9.Write32(0x040001A4u, 0xA0000000u | (block << 24u));
    };
    command(0x000000B8u, 0u, 7u); // B8h: chip ID
    t.Expect(arm9.Read32(0x04100010u) == 0x000000C2u, "chip ID: Macronix, 1 MiB for a 128 KiB image");
    command(0x1F0000B7u, 0xF0u, 7u); // B7h 00001FF0h: inside the redirect range
    const uint32_t redirected = arm9.Read32(0x04100010u);
    t.Expect(redirected == (image[0x81F0u] | (image[0x81F1u] << 8u) | (image[0x81F2u] << 16u) | (image[0x81F3u] << 24u)),
        "B7h below 8000h reads 8000h + (addr & 1FFh)");
    command(0x0F0100B7u, 0xFCu, 1u); // B7h 00010FFCh, 200h bytes: wraps inside the 4 KiB block
    const uint32_t first = arm9.Read32(0x04100010u);
    const uint32_t wrapped = arm9.Read32(0x04100010u);
    t.Expect(first == (image[0x10FFCu] | (image[0x10FFDu] << 8u) | (image[0x10FFEu] << 16u) | (image[0x10FFFu] << 24u)) &&
            wrapped == (image[0x10000u] | (image[0x10001u] << 8u) | (image[0x10002u] << 16u) | (image[0x10003u] << 24u)),
        "a B7h stream wraps to the start of its 4 KiB block");
    for (uint32_t i = 2u; i < 0x80u; ++i) {
        arm9.Read32(0x04100010u); // finish the block so the next command can start
    }
    command(0x000002B7u, 0x00u, 7u); // B7h 02000000h: past the image, mirrors to 0 -> 8000h
    t.Expect(arm9.Read32(0x04100010u) == (image[0x8000u] | (image[0x8001u] << 8u) | (image[0x8002u] << 16u) | (image[0x8003u] << 24u)),
        "addresses past the ROM mirror (then redirect)");
}

// The card's KEY1 stage, driven the way the BIOS does it (GBATEK "DS Cartridge Protocol"), with a
// made-up key table in place of the ARM7 BIOS one.
void TestIndsCardKey1Boot(TestContext& t) {
    using emugbds::inds::GameCard;
    using emugbds::inds::Key1;
    std::vector<uint8_t> bios7(0x4000u);
    uint32_t seed = 12345u;
    for (uint8_t& byte : bios7) {
        seed = seed * 1103515245u + 12345u;
        byte = static_cast<uint8_t>(seed >> 16u);
    }
    std::vector<uint8_t> rom(0x10000u);
    for (size_t i = 0u; i < rom.size(); ++i) {
        rom[i] = static_cast<uint8_t>(i * 7u + (i >> 9u));
    }
    std::memcpy(&rom[0x0Cu], "TEST", 4u);
    const uint8_t checked_id[8] = {0xFFu, 0xDEu, 0xFFu, 0xE7u, 0xFFu, 0xDEu, 0xFFu, 0xE7u};
    std::memcpy(&rom[0x4000u], checked_id, 8u); // a decrypted dump, ID already checked
    const uint32_t gamecode = rom[0x0Cu] | (rom[0x0Du] << 8u) | (rom[0x0Eu] << 16u) | (static_cast<uint32_t>(rom[0x0Fu]) << 24u);

    const emugbds::core::RomImage image(rom);
    GameCard card;
    card.AttachRom(&image);
    card.AttachKeyTable(&bios7);
    card.Reset();
    uint64_t now = 0u;
    card.WriteWord(0x00u, 0x8000u, 0xFFFFu, now); // slot enabled, ROM mode
    const auto send = [&](uint64_t command, uint32_t block) {
        uint32_t words[2] = {}; // register byte 0 is the command's most significant byte
        for (uint32_t i = 0u; i < 8u; ++i) {
            words[i / 4u] |= static_cast<uint32_t>((command >> ((7u - i) * 8u)) & 0xFFu) << ((i % 4u) * 8u);
        }
        card.WriteWord(0x08u, words[0], 0xFFFFFFFFu, now);
        card.WriteWord(0x0Cu, words[1], 0xFFFFFFFFu, now);
        card.WriteWord(0x04u, 0xA0000000u | (block << 24u), 0xFFFFFFFFu, now);
        now = card.event_at();
        card.Advance(now);
    };
    Key1 commands{};
    Key1 level3{};
    t.Expect(commands.Init(bios7, gamecode, 2, 8u) && level3.Init(bios7, gamecode, 3, 8u), "KEY1 initialises from the key table");
    const auto encrypted = [&](uint64_t plain) {
        uint32_t lo = static_cast<uint32_t>(plain);
        uint32_t hi = static_cast<uint32_t>(plain >> 32u);
        commands.Encrypt(lo, hi);
        return (static_cast<uint64_t>(hi) << 32u) | lo;
    };

    send(0x9000000000000000ull, 7u);
    const uint32_t chip_id = card.ReadData(now);
    send(0x3C00000000000000ull, 0u); // activate KEY1
    send(encrypted(0x1000012345600001ull), 7u);
    t.Expect(card.ReadData(now) == chip_id, "the KEY1 chip ID command returns the chip ID");

    std::vector<uint8_t> block(0x1000u);
    send(encrypted(0x2000412345600002ull), 4u); // secure area block 4 (4000h), 1000h bytes
    for (uint32_t i = 0u; i < 0x1000u; i += 4u) {
        const uint32_t word = card.ReadData(now);
        std::memcpy(&block[i], &word, 4u);
    }
    // The BIOS's decryption: level 2 on the first 8 bytes, then level 3 over the first 2 KiB.
    for (uint32_t offset = 0u; offset < 0x800u; offset += 8u) {
        uint32_t words[2] = {};
        std::memcpy(words, &block[offset], 8u);
        if (offset == 0u) {
            commands.Decrypt(words[0], words[1]);
        }
        level3.Decrypt(words[0], words[1]);
        std::memcpy(&block[offset], words, 8u);
    }
    t.Expect(std::memcmp(block.data(), "encryObj", 8u) == 0, "the secure area decrypts to the encryObj ID");
    t.Expect(std::equal(block.begin() + 8, block.end(), rom.begin() + 0x4008),
        "the rest of the secure area decrypts to the ROM's bytes");

    send(encrypted(0xA000012345600003ull), 0u); // enter main data mode
    send(0xB700008000000000ull, 7u);          // B7h 00008000h
    t.Expect(card.ReadData(now) == (rom[0x8000u] | (rom[0x8001u] << 8u) | (rom[0x8002u] << 16u) | (static_cast<uint32_t>(rom[0x8003u]) << 24u)),
        "main data mode reads the ROM");
}

void TestIndsBackupMemory(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-backup";
    std::filesystem::create_directories(dir);
    const auto save = dir / "game.sav";
    std::filesystem::remove(save);
    emugbds::inds::Backup backup;
    std::string error;
    t.Expect(backup.Load(save, error), "a missing save starts a blank chip");
    auto session = [&](std::initializer_list<uint8_t> bytes, size_t read_count = 0u) {
        std::vector<uint8_t> in;
        for (uint8_t byte : bytes) {
            backup.Transfer(byte);
        }
        for (size_t i = 0u; i < read_count; ++i) {
            in.push_back(backup.Transfer(0u));
        }
        backup.Deselect();
        return in;
    };
    t.Expect(session({0x05u}, 1u)[0] == 0x00u, "status of a blank chip: ready");
    t.Expect(session({0x03u, 0x12u, 0x34u}, 2u) == std::vector<uint8_t>{0xFFu, 0xFFu}, "a blank chip reads FFh");
    session({0x06u});
    t.Expect((session({0x05u}, 1u)[0] & 0x02u) != 0u, "WREN sets the write-enable latch");
    // 64K EEPROM page write: command, 2 address bytes, 128 data bytes.
    backup.Transfer(0x02u);
    backup.Transfer(0x01u);
    backup.Transfer(0x00u);
    for (uint32_t i = 0u; i < 128u; ++i) {
        backup.Transfer(static_cast<uint8_t>(i));
    }
    backup.Deselect();
    t.Expect(backup.address_bytes() == 2u, "a 2-byte address and a 128-byte page mean a 64K EEPROM");
    t.Expect(session({0x03u, 0x01u, 0x05u}, 2u) == std::vector<uint8_t>{0x05u, 0x06u}, "EEPROM reads back what was written");
    t.Expect((session({0x05u}, 1u)[0] & 0x02u) == 0u, "a finished write clears the write-enable latch");
    session({0x02u, 0x01u, 0x05u, 0xAAu}); // no WREN: ignored
    t.Expect(session({0x03u, 0x01u, 0x05u}, 1u)[0] == 0x05u, "writes without WREN are ignored");
    session({0x06u});
    session({0x02u, 0x01u, 0x7Fu, 0xA1u, 0xA2u}); // crosses the 128-byte page end at 017Fh
    t.Expect(session({0x03u, 0x01u, 0x7Fu}, 1u)[0] == 0xA1u && session({0x03u, 0x01u, 0x00u}, 1u)[0] == 0xA2u,
        "page writes wrap within the page");
    t.Expect(backup.Flush(error) && std::filesystem::file_size(save) == 0x10000u, "the save file is written at 64K");

    emugbds::inds::Backup reloaded;
    t.Expect(reloaded.Load(save, error) && reloaded.address_bytes() == 2u, "the save file size selects the chip type");
    reloaded.Transfer(0x03u);
    reloaded.Transfer(0x01u);
    reloaded.Transfer(0x7Fu);
    t.Expect(reloaded.Transfer(0u) == 0xA1u, "a reloaded save keeps its contents");
    reloaded.Deselect();
    t.Expect(backup.Load(save, error), "reopen the DS game");
    session({0x06u});
    session({0x02u, 0x01u, 0x7Fu, 0x44u});
    t.Expect(backup.Flush(error) && !backup.file().archive_failed(), "DS writes keep the old save");
    t.Expect(backup.Load(dir / "game.sav.vault" / "previous-1.sav", error) &&
        session({0x03u, 0x01u, 0x7Fu}, 1u)[0] == 0xA1u, "the archived DS save can be read back");

    emugbds::inds::Backup flash;
    t.Expect(flash.Load(dir / "flash.sav", error), "blank FLASH chip");
    flash.Transfer(0xDBu); // page erase is FLASH-only
    flash.Transfer(0u);
    flash.Transfer(0u);
    flash.Transfer(0u);
    flash.Deselect();
    t.Expect(flash.address_bytes() == 3u, "FLASH-only commands select 3-byte FLASH");
    flash.Transfer(0x9Fu);
    t.Expect(flash.Transfer(0u) == 0x20u, "FLASH answers a JEDEC ID");
    flash.Deselect();

    // What games send to a chip nobody has written yet, each on a fresh one.
    using Bytes = std::vector<uint8_t>;
    const auto send = [](emugbds::inds::Backup& chip, const Bytes& bytes) {
        Bytes in;
        for (uint8_t byte : bytes) {
            in.push_back(chip.Transfer(byte));
        }
        chip.Deselect();
        return in;
    };
    const auto write = [&](emugbds::inds::Backup& chip, Bytes command, size_t length) {
        for (size_t i = 0u; i < length; ++i) {
            command.push_back(static_cast<uint8_t>(i + 1u));
        }
        send(chip, {0x06u});
        send(chip, command);
    };
    struct Case {
        const char* name;
        Bytes probe; // the one-byte read Nintendo's library starts with; empty: none
        Bytes command;
        size_t length;
        uint32_t address_bytes;
        size_t size;
    };
    const Case cases[] = {
        {"Golden Sun Dark Dawn: 32 bytes with page write", {0x03u, 0u, 0u, 0u, 0u}, {0x0Au, 0u, 0u, 0u}, 32u, 3u, 0x40000u},
        {"Metroid Prime Hunters: 8 bytes with page write", {0x03u, 0u, 0u, 0u, 0u}, {0x0Au, 0u, 1u, 0u}, 8u, 3u, 0x40000u},
        {"page write alone means FLASH", {}, {0x0Au, 0u, 1u, 0u}, 8u, 3u, 0x40000u},
        {"a short page program after a 3-byte read", {0x03u, 0u, 0u, 0u, 0u}, {0x02u, 0u, 1u, 0u}, 8u, 3u, 0x40000u},
        {"a 16-byte write after a 2-byte read", {0x03u, 0u, 0u, 0u}, {0x02u, 0x1Fu, 0xF0u}, 16u, 2u, 0x2000u},
        {"a one-byte write after a 1-byte read", {0x03u, 0u, 0u}, {0x02u, 0x10u}, 1u, 1u, 0x200u},
        {"the upper half of a 0.5K EEPROM", {}, {0x0Au, 0x10u}, 16u, 1u, 0x200u},
        {"a whole EEPROM page after a 2-byte read", {0x03u, 0u, 0u, 0u, 0u}, {0x02u, 0u, 0x40u}, 32u, 2u, 0x2000u},
        {"a write past 32 bytes is a 64K EEPROM's", {0x03u, 0u, 0u, 0u}, {0x02u, 0u, 0x10u}, 100u, 2u, 0x10000u},
    };
    for (const Case& c : cases) {
        const auto path = dir / "fresh.sav";
        std::filesystem::remove(path);
        emugbds::inds::Backup chip;
        t.Expect(chip.Load(path, error), c.name);
        if (!c.probe.empty()) {
            t.Expect(send(chip, c.probe).back() == 0xFFu, c.name);
        }
        write(chip, c.command, c.length);
        t.Expect(chip.address_bytes() == c.address_bytes && chip.data().size() == c.size, c.name);
        t.Expect(chip.Flush(error) && std::filesystem::file_size(path) == c.size, c.name);
        emugbds::inds::Backup again; // the next session
        t.Expect(again.Load(path, error), c.name);
        Bytes read = c.command;
        read[0] = c.command.size() == 2u && c.command[0] == 0x0Au ? 0x0Bu : 0x03u;
        read.resize(read.size() + c.length);
        const Bytes in = send(again, read);
        bool same = true;
        for (size_t i = 0u; i < c.length; ++i) {
            same = same && in[c.command.size() + i] == static_cast<uint8_t>(i + 1u);
        }
        t.Expect(same, c.name);
    }

    // A save file an earlier version left at 8K for a FLASH game: it grows, and the old file is kept.
    const auto left = dir / "left.sav";
    std::filesystem::remove_all(dir / "left.sav.vault");
    Bytes old(0x2000u, 0xFFu);
    old[0x1234u] = 0x77u;
    WriteFile(left, old);
    emugbds::inds::Backup wrong;
    t.Expect(wrong.Load(left, error), "an 8K file of a FLASH game loads");
    send(wrong, {0x0Au, 0x00u, 0x01u, 0x00u, 0x55u}); // no WREN: changes nothing
    t.Expect(wrong.address_bytes() == 2u && !wrong.file().dirty(), "a refused FLASH write leaves an EEPROM save alone");
    write(wrong, {0x0Au, 0x00u, 0x01u, 0x00u}, 8u);
    t.Expect(send(wrong, {0x03u, 0x00u, 0x01u, 0x00u, 0x00u}).back() == 1u && wrong.data()[0x1234u] == 0x77u,
        "a FLASH write turns it into a FLASH with the same bytes");
    t.Expect(wrong.Flush(error) && std::filesystem::file_size(left) == 0x40000u &&
        std::filesystem::file_size(dir / "left.sav.vault" / "previous-1.sav") == 0x2000u, "the 8K file is kept in the vault");
}

void TestIndsCardInfrared(TestContext& t) {
    // Pokemon HG/SS and B/W carts put an infrared chip in front of the save chip (game code
    // "Ixxx"): the first byte of each AUXSPI session is an IR command, and 00h forwards the rest.
    const auto dir = MakeTempRoot() / "inds-infrared";
    std::filesystem::create_directories(dir);
    std::filesystem::remove(dir / "ir.sav");
    std::vector<uint8_t> rom(0x1000u);
    std::memcpy(&rom[0x0Cu], "IRBO", 4u);
    const emugbds::core::RomImage image(rom);
    emugbds::inds::GameCard card;
    card.AttachRom(&image);
    std::string error;
    t.Expect(card.LoadSave(dir / "ir.sav", error), "an IR cart starts without a save file");
    // One chip-select session: hold stays set until the last byte. Each is long after the one before: the chip is ready.
    uint64_t now = 0u;
    const auto session = [&](std::initializer_list<uint8_t> bytes) {
        now += 33513982u;
        std::vector<uint8_t> in;
        size_t left = bytes.size();
        for (uint8_t byte : bytes) {
            const uint32_t control = --left == 0u ? 0xA000u : 0xA040u; // slot enabled, SPI mode, hold
            card.WriteWord(0x00u, control | (static_cast<uint32_t>(byte) << 16u), 0x00FFFFFFu, now);
            in.push_back(static_cast<uint8_t>(card.ReadWord(0x00u, now) >> 16u));
        }
        return in;
    };
    t.Expect(session({0x08u, 0x00u})[1] == 0xAAu, "IR command 08h returns the chip version");
    t.Expect(session({0x01u, 0x00u})[1] == 0x00u, "IR receive reports no packet");
    const std::vector<uint8_t> id = session({0x00u, 0x9Fu, 0x00u, 0x00u, 0x00u});
    t.Expect(id[2] == 0x20u && id[3] == 0x40u && id[4] == 0x13u, "00h forwards to a 512K FLASH chip");
    session({0x00u, 0x06u});
    session({0x00u, 0x02u, 0x07u, 0x00u, 0x10u, 0x5Au});
    t.Expect(session({0x00u, 0x03u, 0x07u, 0x00u, 0x10u, 0x00u})[5] == 0x5Au, "savedata written through the prefix reads back");
    t.Expect(card.backup().Flush(error) && std::filesystem::file_size(dir / "ir.sav") == 0x80000u, "the save file is 512K");

    emugbds::inds::GameCard existing;
    existing.AttachRom(&image);
    std::ofstream(dir / "small.sav", std::ios::binary) << std::string(0x40000u, 'Z');
    t.Expect(existing.LoadSave(dir / "small.sav", error) && existing.backup().data().size() == 0x40000u,
        "an existing IR save keeps its size");

    std::memcpy(&rom[0x0Cu], "TEST", 4u); // an ordinary cart: no prefix
    const emugbds::core::RomImage ordinary(rom);
    card.AttachRom(&ordinary);
    session({0x06u});
    t.Expect((session({0x05u, 0x00u})[1] & 0x02u) != 0u, "ordinary carts talk to the save chip directly");
}

// One chip-select session of AUXSPI bytes: hold stays set until the last one.
std::vector<uint8_t> CardSession(emugbds::inds::GameCard& card, const std::vector<uint8_t>& bytes, uint64_t& now) {
    now += 33513982u;
    std::vector<uint8_t> in;
    for (size_t i = 0u; i < bytes.size(); ++i) {
        const uint32_t control = i + 1u == bytes.size() ? 0xA000u : 0xA040u;
        card.WriteWord(0x00u, control | (static_cast<uint32_t>(bytes[i]) << 16u), 0x00FFFFFFu, now);
        in.push_back(static_cast<uint8_t>(card.ReadWord(0x00u, now) >> 16u));
    }
    return in;
}


void TestIndsInfraredLink(TestContext& t) {
    using Bytes = std::vector<uint8_t>;
    using emugbds::inds::GameCard;
    struct Air final : emugbds::inds::WifiLink {
        std::vector<emugbds::inds::WifiPacket> inbox;
        Air* other = nullptr;
        void Exchange(const emugbds::inds::MacAddress&, std::vector<emugbds::inds::WifiPacket>& sent,
                      std::vector<emugbds::inds::WifiPacket>& received, std::vector<emugbds::inds::MacAddress>&) override {
            other->inbox.insert(other->inbox.end(), sent.begin(), sent.end());
            received = std::move(inbox);
            inbox.clear();
        }
    };
    std::vector<uint8_t> rom(0x1000u);
    std::memcpy(&rom[0x0Cu], "IRBO", 4u);
    const emugbds::core::RomImage image(rom);
    std::array<GameCard, 2> cards;
    std::array<Air, 2> air;
    uint64_t now = 0u;
    const auto session = [&](size_t i, const Bytes& bytes) { return CardSession(cards[i], bytes, now); };
    for (size_t i = 0u; i < 2u; ++i) {
        cards[i].AttachRom(&image);
        air[i].other = &air[1u - i];
    }
    const Bytes idle{0xFFu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
    const Bytes poll{0x01u, 0u, 0u, 0u, 0u, 0u};
    session(0u, {0x02u, 0x11u, 0x22u});
    t.Expect(session(1u, poll) == idle, "without a link nothing arrives");
    cards[0].set_infrared_link(&air[0]);
    cards[1].set_infrared_link(&air[1]);
    t.Expect(session(1u, poll) == idle, "a linked card is idle until a packet comes");

    // The transfer starts when chip select is released, not before.
    for (const uint8_t byte : Bytes{0x02u, 0xA5u, 0x00u}) {
        cards[0].WriteWord(0x00u, 0xA040u | (static_cast<uint32_t>(byte) << 16u), 0x00FFFFFFu, now);
    }
    t.Expect(session(1u, poll) == idle, "an unfinished packet is not sent");
    std::vector<uint8_t> state;
    std::string error;
    const auto sync = [&](emugbds::core::StateStream& s) { cards[0].SyncState(s, now); };
    t.Expect(emugbds::core::StateStream::Save(sync, state), "a state in the middle of a packet");
    cards[0].Reset();
    t.Expect(emugbds::core::StateStream::Load(sync, state, error), "loads: " + error);
    cards[0].WriteWord(0x00u, 0xA000u | (0x5Au << 16u), 0x00FFFFFFu, now);
    t.Expect(session(1u, poll) == Bytes({0xFFu, 3u, 0xA5u, 0x00u, 0x5Au, 0x00u}), "the whole packet arrives with its length, after a reset and a state");
    t.Expect(session(1u, poll) == idle, "and only once");
    t.Expect(session(0u, poll) == idle, "the sender does not hear itself");
    session(1u, {0x02u, 0x77u});
    t.Expect(session(0u, {0x01u, 0u, 0u}) == Bytes({0xFFu, 1u, 0x77u}), "and the other way");

    session(0u, Bytes(1u + 0xC0u, 0x02u));
    t.Expect(session(1u, {0x01u, 0u})[1] == 0xB8u, "a packet ends at the chip's B8h bytes");
    session(0u, {0x02u});
    air[1].inbox.push_back({});
    air[1].inbox.back().frame.assign(0xB9u, 1u);
    t.Expect(session(1u, poll) == idle, "an empty packet is none, and one too long from another process is dropped");
    session(0u, {0x02u, 0x01u});
    t.Expect(session(1u, {0x08u, 0u})[1] == 0xAAu && session(1u, {0x00u, 0x05u, 0u})[1] != 0xAAu &&
        session(1u, {0x01u, 0u, 0u})[2] == 0x01u, "the version and the save chip do not disturb a waiting packet");
}


#ifdef _WIN32
// Two windows' DS cores, joined by the real sockets.
void TestIndsInfraredWindows(TestContext& t) {
    using Bytes = std::vector<uint8_t>;
    const auto dir = MakeTempRoot() / "inds-infrared-windows";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    auto rom = BuildDualCpuNdsRom({0xEAFFFFFEu}, {0xEAFFFFFEu});
    WriteFile(dir / "plain.nds", rom);
    rom[0x0Cu] = 'I';
    std::array<emugbds::cores::InHouseDsCoreAdapter, 2> windows;
    std::array<int, 2> players{}; // Auto
    std::string error;
    uint64_t now = 0u;
    const auto start = [&](size_t i, bool wireless, const char* name) {
        windows[i].Shutdown();
        emugbds::core::BootRequest request;
        request.local_wireless = wireless;
        request.lan_peer_ip = "127.0.0.1";
        request.lan_player_slot = players[i];
        request.save_in_memory = true;
        const bool ok = windows[i].Configure(request, error) && windows[i].LoadPrimaryRom(dir / name, error);
        t.Expect(ok, "a window starts: " + error);
        return ok;
    };
    const auto session = [&](size_t i, const Bytes& bytes) {
        return CardSession(const_cast<emugbds::inds::MemoryBus&>(windows[i].core().memory()).io().card(), bytes, now);
    };
    const auto receive = [&](size_t i) { // loopback is quick, but not instant
        Bytes in;
        for (int tries = 0; tries < 200; ++tries) {
            in = session(i, {0x01u, 0u, 0u, 0u});
            if (in[1] != 0u) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return in;
    };
    const Bytes idle{0xFFu, 0u, 0u, 0u};
    WriteFile(dir / "a.nds", rom);
    WriteFile(dir / "b.nds", rom);
    if (!start(0u, true, "a.nds")) return;
    session(0u, {0x02u, 0x01u, 0x02u});
    t.Expect(session(0u, {0x01u, 0u, 0u, 0u}) == idle, "a window on its own hears nothing");
    if (!start(1u, true, "b.nds")) return;
    const auto begin = std::chrono::steady_clock::now();
    session(0u, {0x02u, 0xC3u, 0x3Cu});
    t.Expect(receive(1u) == Bytes({0xFFu, 2u, 0xC3u, 0x3Cu}), "infrared bytes cross the loopback sockets");
    session(1u, {0x02u, 0x99u});
    t.Expect(receive(0u) == Bytes({0xFFu, 1u, 0x99u, 0u}), "and come back");
    for (int i = 0; i < 100; ++i) {
        session(0u, {0x01u, 0u});
    }
    t.Expect(std::chrono::steady_clock::now() - begin < std::chrono::seconds(2), "no window waits for the other");

    if (!start(1u, false, "b.nds")) return;
    session(0u, {0x02u, 0x55u});
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    t.Expect(session(1u, {0x01u, 0u, 0u, 0u}) == idle, "with local wireless off nothing is received");
    session(1u, {0x02u, 0x55u});
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    t.Expect(session(0u, {0x01u, 0u, 0u, 0u}) == idle, "or sent");

    players = {2, 1};
    if (!start(0u, true, "a.nds") || !start(1u, true, "b.nds")) return;
    session(0u, {0x02u, 0x77u});
    t.Expect(receive(1u) == Bytes({0xFFu, 1u, 0x77u, 0u}), "infrared bytes cross between chosen players");
    players = {};

    // A game without the port leaves both infrared ports to others.
    if (!start(0u, true, "plain.nds") || !start(1u, true, "plain.nds")) return;
    emugbds::inds::UdpWifiLink one(emugbds::inds::UdpWifiLink::kInfraredPort, emugbds::inds::UdpWifiLink::kInfraredPorts, 0);
    emugbds::inds::UdpWifiLink two(emugbds::inds::UdpWifiLink::kInfraredPort, emugbds::inds::UdpWifiLink::kInfraredPorts, 0);
    t.Expect(one.port() == 7084u && two.port() == 7085u, "only cards with the port open one");
    for (auto& window : windows) window.Shutdown();
    std::filesystem::remove_all(dir);
}


void TestUdpLinkPeersAndPlayers(TestContext& t) {
    using emugbds::inds::UdpWifiLink;
    using emugbds::inds::WifiPacket;
    using Addresses = std::vector<uint32_t>;
    const auto parse = [](const char* text) { return UdpWifiLink::ParsePeerAddresses(text); };
    t.Expect(parse("") == Addresses{} && parse(" , ") == Addresses{}, "no address is valid");
    t.Expect(parse("192.168.1.42") == Addresses{0xC0A8012Au}, "one address");
    t.Expect(parse(" 10.0.0.2, 10.0.0.3 127.0.0.1,10.0.0.2,") == Addresses({0x0A000002u, 0x0A000003u, 0x7F000001u}), "several, each once");
    for (const char* bad : {"localhost", "example.com", "192.168.1", "192.168.1.256", "192.168.1.42.5", "192.168.01.2", "192.168.1.", ".1.2.3",
             "1..2.3", "192.168.1.42:7064", "0x7F.0.0.1", "3232235818", "-1.2.3.4", "::1", "0.0.0.0", "224.0.0.1", "255.255.255.255",
             "192.168.1.1234", "10.0.0.2, pc", "1.1.1.1 1.1.1.2 1.1.1.3 1.1.1.4 1.1.1.5 1.1.1.6 1.1.1.7 1.1.1.8"}) {
        t.Expect(!parse(bad), std::string("not valid: ") + bad);
    }
    for (const char* local : {"", "127.0.0.1", "example.com", "192.168.1.42, pc"}) {
        const UdpWifiLink link(UdpWifiLink::kFirstPort, UdpWifiLink::kPorts, UdpWifiLink::kWaitMs, local);
        t.Expect(link.open() && !link.reaches_lan(), std::string("stays on this PC: ") + local);
    }

    // Player 2 first: neither gets its place from the order they start in.
    UdpWifiLink second(UdpWifiLink::kFirstPort, UdpWifiLink::kPorts, UdpWifiLink::kWaitMs, "127.0.0.1", 2);
    UdpWifiLink first(UdpWifiLink::kFirstPort, UdpWifiLink::kPorts, UdpWifiLink::kWaitMs, "127.0.0.1", 1);
    t.Expect(first.open() && second.open() && first.slot() == 0u && second.slot() == 1u, "players get their own ports");
    const UdpWifiLink again(UdpWifiLink::kFirstPort, UdpWifiLink::kPorts, UdpWifiLink::kWaitMs, "", 2);
    t.Expect(!again.open() && again.error().find("player 2") != std::string::npos, "a taken number is an error, not another player");
    std::vector<WifiPacket> sent(1u), received;
    sent[0].frame = {1u, 2u, 3u};
    std::vector<emugbds::inds::MacAddress> peers;
    bool heard = false;
    first.Exchange({1u}, sent, received, peers);
    sent.clear();
    for (int i = 0; i < 200 && !heard; ++i) {
        second.Exchange({2u}, sent, received, peers);
        heard = received.size() == 1u && received[0].frame == std::vector<uint8_t>({1u, 2u, 3u}) && peers.size() == 1u && peers[0][0] == 1u;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    t.Expect(heard, "DS wireless frames reach the other player once");

    const UdpWifiLink third(UdpWifiLink::kInfraredPort, UdpWifiLink::kInfraredPorts, 0, "", 3);
    t.Expect(third.open() && third.slot() == 0u, "infrared has no port for player 3, who takes a free one");
}
#endif


void TestIndsSound(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm7 = bus.arm7();
    auto& sound = bus.io().sound();
    constexpr uint32_t kChannelCnt = 0x04000400u;
    constexpr uint32_t kPcm8 = 0u << 29;
    constexpr uint32_t kPcm16 = 1u << 29;
    constexpr uint32_t kAdpcm = 2u << 29;
    constexpr uint32_t kPsg = 3u << 29;
    constexpr uint32_t kLoop = 1u << 27;
    constexpr uint32_t kOneShot = 2u << 27;
    constexpr uint32_t kStart = 1u << 31;
    constexpr uint32_t kFullVolume = 0x7Fu;
    constexpr uint32_t kPanRight = 0x7Fu << 16;
    constexpr uint32_t kOutputCycles = 1023u; // one 32768 Hz output sample is ~1022.75 ARM7 cycles
    // Left outputs over `count` output samples, with runs of equal values merged.
    const auto run = [&](uint32_t count, bool right = false) {
        sound.ClearSamples();
        sound.Advance(count * kOutputCycles);
        std::vector<int16_t> changes;
        for (size_t i = right ? 1u : 0u; i < sound.samples().size(); i += 2u) {
            if (changes.empty() || changes.back() != sound.samples()[i]) {
                changes.push_back(sound.samples()[i]);
            }
        }
        return changes;
    };
    const auto channel = [&](uint32_t index, uint32_t source, uint16_t timer, uint16_t loop, uint32_t length, uint32_t control) {
        const uint32_t base = kChannelCnt + index * 0x10u;
        arm7.Write32(base + 4u, source);
        arm7.Write32(base + 8u, timer | (static_cast<uint32_t>(loop) << 16u));
        arm7.Write32(base + 0xCu, length);
        arm7.Write32(base, control);
    };
    const auto busy = [&](uint32_t index) { return (arm7.Read32(kChannelCnt + index * 0x10u) & kStart) != 0u; };

    arm7.Write16(0x04000500u, 0x807Fu); // SOUNDCNT: enabled, master volume 127
    arm7.Write16(0x04000504u, 0x200u);  // SOUNDBIAS midpoint
    t.Expect(arm7.Read16(0x04000500u) == 0x807Fu && arm7.Read16(0x04000504u) == 0x200u, "SOUNDCNT and SOUNDBIAS read back");

    // PCM16 0x4000 at full volume, panned left: GBATEK's bit widths give DAC level 0x300, i.e. 0x4000 out.
    for (uint32_t i = 0u; i < 8u; ++i) {
        arm7.Write16(0x02000000u + i * 2u, 0x4000u);
    }
    const uint16_t slow = static_cast<uint16_t>(0x10000u - 2048u); // 4096 ARM7 cycles per channel sample
    channel(0u, 0x02000000u, slow, 0u, 4u, kStart | kOneShot | kPcm16 | kFullVolume);
    t.Expect(arm7.Read32(kChannelCnt + 4u) == 0u, "SOUNDxSAD is write-only");
    t.Expect(busy(0u), "a started channel is busy");
    std::vector<int16_t> left = run(60u);
    t.Expect(left.size() == 3u && left[0] == 0 && left[1] == 0x4000 && left[2] == 0,
        "a one-shot PCM16 sound starts after its delay, plays its samples, then goes silent");
    t.Expect(!busy(0u), "a one-shot sound clears busy at its end");
    channel(0u, 0x02000000u, slow, 0u, 4u, kStart | kOneShot | kPcm16 | kFullVolume | kPanRight);
    t.Expect(run(60u, true) == std::vector<int16_t>({0, 0x4000, 0}) && run(1u) == std::vector<int16_t>({0}),
        "panning fully right moves the sound to the right speaker");

    // PCM8 loop: a byte NN plays as NN00h, and a looping sound stays busy.
    for (uint32_t i = 0u; i < 16u; ++i) {
        arm7.Write8(0x02000100u + i, 0x40u);
    }
    channel(1u, 0x02000100u, slow, 1u, 3u, kStart | kLoop | kPcm8 | kFullVolume);
    left = run(120u);
    t.Expect(left.size() == 2u && left[1] == 0x4000 && busy(1u), "a looping PCM8 sound keeps playing");
    arm7.Write32(kChannelCnt + 0x10u, kLoop | kPcm8 | kFullVolume); // clear start: stop
    t.Expect(!busy(1u) && run(4u) == std::vector<int16_t>({0}), "clearing the start bit stops a channel");

    // IMA-ADPCM: header PCM 4000h at index 88, then nibbles 0 and 8 (step 7FFFh, then 7462h).
    // 4000h + 7FFFh/8 = 4FFFh (DAC 0x200+319), then - 7462h/8 = 4173h (DAC 0x200+261).
    arm7.Write32(0x02000200u, 0x00584000u);
    arm7.Write32(0x02000204u, 0x00000080u);
    for (uint32_t i = 2u; i < 4u; ++i) {
        arm7.Write32(0x02000200u + i * 4u, 0u);
    }
    channel(2u, 0x02000200u, slow, 0u, 4u, kStart | kOneShot | kAdpcm | kFullVolume);
    left = run(80u);
    t.Expect(left.size() >= 3u && left[0] == 0 && left[1] == 319 * 64 && left[2] == 261 * 64,
        "ADPCM decodes with GBATEK's step table and index steps");
    arm7.Write32(kChannelCnt + 0x20u, 0u);

    // PSG 50% duty on channel 8: starts LOW, four LOW then four HIGH steps.
    channel(8u, 0u, slow, 0u, 0u, kStart | kPsg | (3u << 24) | kFullVolume);
    left = run(80u);
    t.Expect(left.size() >= 4u && left[0] == 0 && left[1] == -32768 && left[2] == 32704 && left[3] == -32768,
        "a PSG square wave alternates LOW and HIGH");
    arm7.Write32(kChannelCnt + 0x80u, 0u);
    channel(3u, 0u, slow, 0u, 0u, kStart | kPsg | kFullVolume);
    t.Expect(run(20u) == std::vector<int16_t>({0}), "channels 0-7 have no PSG");
    arm7.Write32(kChannelCnt + 0x30u, 0u);
    channel(14u, 0u, slow, 0u, 0u, kStart | kPsg | kFullVolume);
    left = run(20u);
    t.Expect(left.size() >= 2u && left[1] == -32768, "noise starts from X=7FFFh, whose first output is LOW");
    arm7.Write32(kChannelCnt + 0xE0u, 0u);

    // Capture 0 records the left mixer as PCM16, at channel 1's timer rate.
    channel(0u, 0x02000000u, slow, 1u, 3u, kStart | kLoop | kPcm16 | kFullVolume);
    arm7.Write32(0x04000418u, slow);         // SOUND1TMR doubles as the capture 0 timer
    arm7.Write32(0x04000510u, 0x02001000u);  // SNDCAP0DAD
    arm7.Write32(0x04000514u, 4u);           // SNDCAP0LEN: 4 words
    arm7.Write8(0x04000508u, 0x80u);         // start, left mixer, loop, PCM16
    t.Expect(arm7.Read32(0x04000514u) == 0u && arm7.Read32(0x04000510u) == 0x02001000u,
        "SNDCAPxDAD reads back, SNDCAPxLEN is write-only");
    run(120u);
    bool captured = false;
    for (uint32_t i = 0u; i < 8u; ++i) {
        captured = captured || arm7.Read16(0x02001000u + i * 2u) == 0x4000u;
    }
    t.Expect(captured && (arm7.Read8(0x04000508u) & 0x80u) != 0u, "capture writes the mixer output to memory and keeps looping");
    arm7.Write8(0x04000508u, 0x84u);         // restart as one-shot
    arm7.Write8(0x04000508u, 0x00u);
    arm7.Write8(0x04000508u, 0x84u);
    run(120u);
    t.Expect((arm7.Read8(0x04000508u) & 0x80u) == 0u, "a one-shot capture clears busy when its buffer is full");

    // Capture samples its source when its timer fires, not at the last output sample: a 512-cycle
    // capture of channel 0 (64-cycle period, so its 3-sample start delay ends at cycle 192) records
    // 4000h before the first output mix at cycle ~1023.
    arm7.Write8(0x04000508u, 0x00u);
    arm7.Write32(kChannelCnt, 0u);           // channel 0 silent for the last output mix before the capture
    sound.ClearSamples();
    sound.Advance(0x1000u);                  // line up just after an output sample
    for (uint32_t i = 0u; i < 4u; ++i) {
        arm7.Write32(0x02001000u + i * 4u, 0xFFFFFFFFu);
    }
    channel(0u, 0x02000000u, static_cast<uint16_t>(0x10000u - 32u), 1u, 3u, kStart | kLoop | kPcm16 | kFullVolume);
    arm7.Write32(0x04000418u, 0x10000u - 256u); // capture 0 period: 512 cycles
    arm7.Write8(0x04000508u, 0x82u);         // start, source channel 0, loop, PCM16
    sound.ClearSamples();
    sound.Advance(600u);
    (void)arm7.Read8(0x04000508u);           // a sound register access brings the unit up to date
    t.Expect(sound.samples().size() <= 2u && arm7.Read16(0x02001000u) == 0x4000u,
        "capture records its source at the capture event, before any output mix");
    arm7.Write8(0x04000508u, 0x00u);

    // Channel addition and the two capture bugs (GBATEK "Capture Bugs", "Channel Addition"): constant
    // PCM16 levels on channels 0 and 1, capture 0 reading channel 0.
    const auto levels = [&](uint16_t a, uint16_t b, uint8_t capture_control) {
        arm7.Write8(0x04000508u, 0u);
        arm7.Write32(kChannelCnt, 0u);
        arm7.Write32(kChannelCnt + 0x10u, 0u);
        for (uint32_t i = 0u; i < 8u; ++i) {
            arm7.Write16(0x02000300u + i * 2u, a);
            arm7.Write16(0x02000400u + i * 2u, b);
            arm7.Write16(0x02001000u + i * 2u, 0x5555u);
        }
        const uint16_t quick = static_cast<uint16_t>(0x10000u - 256u);
        channel(1u, 0x02000400u, quick, 1u, 3u, kStart | kLoop | kPcm16 | kFullVolume);
        channel(0u, 0x02000300u, quick, 1u, 3u, kStart | kLoop | kPcm16 | kFullVolume);
        arm7.Write8(0x04000508u, capture_control);
        const std::vector<int16_t> out = run(40u);
        return std::make_pair(out.back(), static_cast<uint16_t>(arm7.Read16(0x02001004u)));
    };
    const auto apart = levels(0x1000u, 0x0800u, 0x82u);
    t.Expect(apart.second == 0x1000u, "without addition, capture reads channel 0 alone");
    const auto added = levels(0x1000u, 0x0800u, 0x83u);
    t.Expect(added.second == 0x1800u && added.first == apart.first && apart.first == 0x1800,
        "with addition, capture reads the sum, which leaves channel 0's pan the same mix");
    t.Expect(levels(0xF000u, 0xF000u, 0x82u).second == 0x8000u, "both channels negative captures -8000h");
    t.Expect(levels(0xF000u, 0x1000u, 0x82u).second == 0xF000u, "one negative channel captures as it is");
    t.Expect(levels(0x7000u, 0x7000u, 0x83u).second == 0xE000u, "an added capture wraps instead of clipping");
    arm7.Write16(0x04000500u, 0x907Fu); // channel 1 not to the mixer
    const auto unmixed = levels(0x1000u, 0x0800u, 0x83u);
    t.Expect(unmixed.first == 0x1000 && unmixed.second == 0x1800u,
        "\"channel 1 not to mixer\" removes it from the speakers' sum but not from the captured one");
    arm7.Write16(0x04000500u, 0x807Fu);
    levels(0x1000u, 0x0800u, 0x83u);
    arm7.Write32(kChannelCnt, 0u);
    t.Expect(run(10u).back() == 0, "an added channel 1 is silent while channel 0 is off");
    arm7.Write8(0x04000508u, 0x00u);
    t.Expect(run(10u).back() == 0x0800, "channel 1 plays by itself again when the capture stops");
    arm7.Write32(kChannelCnt + 0x10u, 0u);

    arm7.Write16(0x04000500u, 0x007Fu); // master enable off
    t.Expect(run(10u) == std::vector<int16_t>({0}), "SOUNDCNT master enable off silences the output");
}

void TestIndsSlot2Cartridge(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-slot2";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    std::memcpy(rom.data() + 0x400u, "SRAM_V113", 9u);
    WriteFile(dir / "slot2.gba", rom);
    std::string error;
    {
        emugbds::inds::MemoryBus bus;
        auto& arm9 = bus.arm9();
        auto& arm7 = bus.arm7();
        t.Expect(arm9.Read8(0x0A000000u) == 0xFFu, "an empty GBA slot's SRAM region reads FFh");
        t.Expect(bus.LoadSlot2Rom(dir / "slot2.gba", error), "a Slot-2 cartridge loads");
        t.Expect(arm9.Read8(0x08000000u) == rom[0] && arm7.Read8(0x08000000u) == 0u,
            "the ARM9 owns the GBA slot by default; the ARM7 reads 00h");
        arm9.Write8(0x0A000010u, 0x42u);
        t.Expect(arm9.Read8(0x0A010010u) == 0x42u && arm9.Read16(0x0A000010u) == 0x4242u,
            "Slot-2 SRAM repeats every 64 KiB and fills both bytes of a halfword read");
        arm9.Write16(0x04000204u, 0x0080u); // EXMEMCNT: the GBA slot goes to the ARM7
        t.Expect(arm7.Read8(0x08000000u) == rom[0] && arm7.Read8(0x0A000010u) == 0x42u && arm9.Read8(0x0A000010u) == 0u,
            "EXMEMCNT bit 7 hands the GBA slot to the ARM7");
        t.Expect(bus.slot2_backup().file().dirty() && bus.slot2_backup().Flush(error) &&
            std::filesystem::file_size(dir / "slot2.sav") == 0x8000u, "the cartridge's SRAM saves to <gba rom>.sav");
    }
    emugbds::inds::MemoryBus bus;
    t.Expect(bus.LoadSlot2Rom(dir / "slot2.gba", error) && bus.arm9().Read8(0x0A000010u) == 0x42u,
        "the GBA save file loads with the Slot-2 cartridge");

    // The GBA Pokemon games' 128K FLASH. Pal Park reads it, wipes the Pokemon that moved and writes it back from the DS.
    std::memcpy(rom.data() + 0x400u, "FLASH1M_V103", 12u);
    WriteFile(dir / "flash.gba", rom);
    const auto command = [](auto& cpu, uint8_t value) {
        cpu.Write8(0x0A005555u, 0xAAu);
        cpu.Write8(0x0A002AAAu, 0x55u);
        cpu.Write8(0x0A005555u, value);
    };
    const auto program = [&](auto& cpu, uint32_t offset, uint8_t value) {
        command(cpu, 0xA0u);
        cpu.Write8(0x0A000000u + offset, value);
    };
    const auto bank = [&](auto& cpu, uint8_t number) {
        command(cpu, 0xB0u);
        cpu.Write8(0x0A000000u, number);
    };
    {
        emugbds::inds::MemoryBus ds;
        auto& arm9 = ds.arm9();
        t.Expect(ds.LoadSlot2Rom(dir / "flash.gba", error), "a cartridge with 128K FLASH loads");
        command(arm9, 0x90u);
        t.Expect(arm9.Read8(0x0A000000u) == 0xC2u && arm9.Read8(0x0A000001u) == 0x09u, "a DS game reads the FLASH chip's ID");
        command(arm9, 0xF0u);
        program(arm9, 0x3010u, 0x12u);
        bank(arm9, 1u);
        program(arm9, 0x3010u, 0x34u);
        program(arm9, 0x4010u, 0x56u);
        command(arm9, 0x80u);
        arm9.Write8(0x0A005555u, 0xAAu);
        arm9.Write8(0x0A002AAAu, 0x55u);
        arm9.Write8(0x0A003000u, 0x30u); // erase the 4 KiB sector at 3000h of this bank
        t.Expect(arm9.Read8(0x0A003010u) == 0xFFu && arm9.Read8(0x0A004010u) == 0x56u, "a DS game erases one FLASH sector");
        program(arm9, 0x3010u, 0x78u);
        command(ds.arm7(), 0xB0u); // the slot is not the ARM7's: nothing reaches the chip
        ds.arm7().Write8(0x0A000000u, 0u);
        t.Expect(arm9.Read8(0x0A003010u) == 0x78u && ds.slot2_backup().Flush(error), "and writes it again");
    }
    emugbds::inds::MemoryBus again;
    t.Expect(again.LoadSlot2Rom(dir / "flash.gba", error) && again.arm9().Read8(0x0A003010u) == 0x12u &&
        std::filesystem::file_size(dir / "flash.sav") == 0x20000u, "both FLASH banks are in <gba rom>.sav");
    bank(again.arm9(), 1u);
    t.Expect(again.arm9().Read8(0x0A003010u) == 0x78u && again.arm9().Read8(0x0A004010u) == 0x56u, "with each bank's own bytes");
}

void TestIndsGeometryAndWifiStubs(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    auto& arm7 = bus.arm7();
    t.Expect((arm9.Read32(0x04000600u) & 0x0E000000u) == 0x06000000u, "GXSTAT: FIFO empty, engine idle");
    arm9.Write32(0x04000600u, 2u << 30); // FIFO IRQ when empty
    t.Expect((arm9.Read32(0x04000214u) & (1u << 21)) != 0u, "the geometry FIFO IRQ follows its (always true) condition");
    arm9.Write32(0x04000214u, 1u << 21);
    t.Expect((arm9.Read32(0x04000214u) & (1u << 21)) != 0u, "acknowledging a level IRQ while its condition holds has no effect");

    t.Expect(arm7.Read16(0x04808000u) == 0x1440u, "W_ID reads the DS wifi chip ID");
    arm7.Write16(0x04808158u, 0x6000u); // BB read register 0
    t.Expect(arm7.Read16(0x0480815Cu) == 0x6Du && arm7.Read16(0x0480815Eu) == 0u, "baseband chip ID, never busy");
    arm7.Write16(0x0480815Au, 0x42u);
    arm7.Write16(0x04808158u, 0x5013u); // BB write register 13h
    arm7.Write16(0x04808158u, 0x6013u);
    t.Expect(arm7.Read16(0x0480815Cu) == 0x42u, "baseband registers read back");
    arm7.Write16(0x04804010u, 0xBEEFu);
    arm7.Write8(0x04804010u, 0x11u);
    t.Expect(arm7.Read16(0x0480C010u) == 0xBEEFu, "wifi RAM mirrors at 480C000h and ignores STRB");
}

void TestIndsMathUnit(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    auto result64 = [&](uint32_t address) {
        return static_cast<uint64_t>(arm9.Read32(address)) | (static_cast<uint64_t>(arm9.Read32(address + 4u)) << 32u);
    };
    arm9.Write16(0x04000280u, 0u); // 32/32
    arm9.Write32(0x04000290u, 7u);
    arm9.Write32(0x04000298u, static_cast<uint32_t>(-2));
    t.Expect(result64(0x040002A0u) == static_cast<uint64_t>(-3) && result64(0x040002A8u) == 1u,
        "32-bit signed divide sign-extends quotient and remainder");
    arm9.Write32(0x04000290u, 5u);
    arm9.Write32(0x04000298u, 0u);
    t.Expect((arm9.Read16(0x04000280u) & 0x4000u) != 0u, "divide by zero sets DIVCNT bit 14");
    t.Expect(result64(0x040002A0u) == 0x00000000FFFFFFFFull && result64(0x040002A8u) == 5u,
        "32-bit divide by zero gives -1 with the upper half inverted and REMAIN=NUMER");
    arm9.Write16(0x04000280u, 2u); // 64/64
    arm9.Write32(0x04000290u, 0u);
    arm9.Write32(0x04000294u, 0x10u); // 10_0000_0000h
    arm9.Write32(0x04000298u, 0x100u);
    arm9.Write32(0x0400029Cu, 0u);
    t.Expect(result64(0x040002A0u) == 0x0000000010000000ull && (arm9.Read16(0x04000280u) & 0x4000u) == 0u,
        "64-bit divide uses both halves and clears the DIV0 flag");
    arm9.Write16(0x040002B0u, 1u); // 64-bit sqrt
    arm9.Write32(0x040002B8u, 0u);
    arm9.Write32(0x040002BCu, 0x100u); // 2^40
    t.Expect(arm9.Read32(0x040002B4u) == (1u << 20), "64-bit square root");
    arm9.Write16(0x040002B0u, 0u); // 32-bit mode ignores the upper word
    arm9.Write32(0x040002B8u, 99u);
    t.Expect(arm9.Read32(0x040002B4u) == 9u, "32-bit square root rounds down and ignores the upper word");
}

void TestIndsRtc(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm7 = bus.arm7();
    constexpr uint16_t kClockSelectOut = 0x0060u; // SCK and CS driven by the CPU
    auto write_lines = [&](uint16_t lines) { arm7.Write16(0x04000138u, lines); };
    auto send_byte = [&](uint8_t byte) {
        for (int bit = 0; bit < 8; ++bit) {
            const uint16_t data = static_cast<uint16_t>((byte >> bit) & 1u);
            write_lines(static_cast<uint16_t>(kClockSelectOut | 0x10u | 0x4u | data));       // SCK low
            write_lines(static_cast<uint16_t>(kClockSelectOut | 0x10u | 0x4u | 0x2u | data)); // SCK high
        }
    };
    auto receive_byte = [&]() {
        uint8_t byte = 0u;
        for (int bit = 0; bit < 8; ++bit) {
            write_lines(kClockSelectOut | 0x4u);
            write_lines(kClockSelectOut | 0x4u | 0x2u);
            byte = static_cast<uint8_t>(byte | ((arm7.Read16(0x04000138u) & 1u) << bit));
        }
        return byte;
    };
    auto begin = [&](uint8_t command) {
        write_lines(kClockSelectOut | 0x10u | 0x2u); // CS low, SCK high
        write_lines(kClockSelectOut | 0x10u | 0x6u); // CS high
        send_byte(command);
    };
    auto end = [&]() { write_lines(kClockSelectOut | 0x10u | 0x2u); };

    begin(0x86u); // read status 1 (LSB-first command)
    t.Expect(receive_byte() == 0x02u, "RTC status 1 reads 24-hour mode with no power-off flag");
    end();
    begin(0x76u); // write free register
    send_byte(0x5Au);
    end();
    begin(0xF6u);
    t.Expect(receive_byte() == 0x5Au, "RTC free register reads back what was written");
    end();
    begin(0x6Fu); // MSB-first form of F6h
    t.Expect(receive_byte() == 0x5Au, "RTC accepts MSB-first commands");
    end();
    begin(0xA6u); // read date and time
    const uint8_t year = receive_byte();
    const uint8_t month = receive_byte();
    const uint8_t day = receive_byte();
    end();
    auto valid_bcd = [](uint8_t value, uint8_t low, uint8_t high) {
        return (value & 0x0Fu) <= 9u && value >= low && value <= high;
    };
    t.Expect(valid_bcd(year, 0x00u, 0x99u) && valid_bcd(month, 0x01u, 0x12u) && valid_bcd(day, 0x01u, 0x31u),
        "RTC date reads as valid BCD");

    // Setting it, the way the console's menu does.
    using Bytes = std::vector<uint8_t>;
    const auto read = [&](uint8_t command, size_t count) {
        Bytes bytes(count);
        begin(command);
        for (uint8_t& byte : bytes) {
            byte = receive_byte();
        }
        end();
        return bytes;
    };
    const auto write = [&](const Bytes& bytes) {
        begin(bytes[0]);
        std::for_each(bytes.begin() + 1, bytes.end(), send_byte);
        end();
    };
    constexpr std::time_t noon = 1767268800; // 2026-01-01 12:00, a Thursday
    emugbds::core::fixed_console_time = noon;
    t.Expect(read(0xA6u, 7u) == Bytes{0x26u, 0x01u, 0x01u, 3u, 0x52u, 0u, 0u}, "the clock follows the PC until it is set");
    write({0x26u, 0x04u, 0x02u, 0x28u, 5u, 0x23u, 0x59u, 0x58u});
    t.Expect(read(0xA6u, 7u) == Bytes{0x04u, 0x02u, 0x28u, 5u, 0x63u, 0x59u, 0x58u}, "it shows what was set");
    emugbds::core::fixed_console_time = noon + 2;
    t.Expect(read(0xA6u, 7u) == Bytes{0x04u, 0x02u, 0x29u, 6u, 0u, 0u, 0u}, "and runs on, over a leap day");
    write({0x06u, 0x00u}); // status 1: 12 hours
    write({0x66u, 0x43u, 0x15u, 0u});
    t.Expect(read(0xE6u, 3u) == Bytes{0x43u, 0x15u, 0u}, "3:15 in the afternoon with 12 hours");
    write({0x06u, 0x02u});
    t.Expect(read(0xE6u, 3u) == Bytes{0x55u, 0x15u, 0u}, "is 15:15 with 24");
    bus.io().Reset();
    t.Expect(read(0xE6u, 3u) == Bytes{0x55u, 0x15u, 0u}, "the battery keeps it over a reset");
    write({0x06u, 0x03u});
    t.Expect(read(0xA6u, 7u) == Bytes{0u, 0x01u, 0x01u, 0u, 0u, 0u, 0u}, "the chip's own reset does not");

    // It is kept beside the firmware, like the console's settings, and a state does not put an older time there.
    const auto dir = MakeTempRoot() / "inds-rtc";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    WriteFile(dir / "firmware.bin", std::vector<uint8_t>(0x20000u, 0xFFu));
    std::string error;
    {
        auto core = std::make_unique<emugbds::inds::Core>();
        t.Expect(core->Configure(std::nullopt, std::nullopt, dir / "firmware.bin", emugbds::core::DsBootMode::Direct, false, error) &&
            core->Initialize(error), "a console with firmware: " + error);
        auto& clock = const_cast<emugbds::inds::MemoryBus&>(core->memory()).io().rtc().clock();
        clock.Write({0x10u, 0x05u, 0x06u, 3u, 0x07u, 0x08u, 0x09u}, true, true, 0x40u);
        t.Expect(core->FlushSave(error) && std::filesystem::exists(dir / "firmware.rtc"), "the clock is written with the saves: " + error);
        clock.Reset();
        core->set_firmware_save_in_memory(true);
        t.Expect(core->FlushSave(error), "a second console shares the firmware and leaves its files alone: " + error);
    }
    emugbds::inds::MemoryBus next;
    t.Expect(next.LoadFirmware(dir / "firmware.bin", error) &&
        next.io().rtc().clock().Read(true, 0x40u) == emugbds::core::SettableClock::Registers{0x10u, 0x05u, 0x06u, 3u, 0x07u, 0x08u, 0x09u},
        "the next session goes on with it: " + error);
    emugbds::core::fixed_console_time = 0;
}


// The clock's interrupts (Seiko's S-35190A data sheet, "Interrupts"): /INT is the SI line of RCNT and raises IF bit 7 when it falls.
void TestIndsRtcInterrupts(TestContext& t) {
    using Bytes = std::vector<uint8_t>;
    constexpr std::time_t noon = 1767268800; // 2026-01-01 12:00, a Thursday
    auto memory = std::make_unique<emugbds::inds::MemoryBus>();
    emugbds::inds::MemoryBus& bus = *memory;
    auto& arm7 = bus.arm7();
    const auto lines = [&](uint32_t value) { arm7.Write16(0x04000138u, static_cast<uint16_t>(value)); };
    const auto transfer = [&](const Bytes& out, size_t reads) { // a command, what it writes, what it reads
        Bytes in(reads);
        lines(0x72u);
        lines(0x76u);
        for (const uint8_t byte : out) {
            for (uint32_t bit = 0u; bit < 8u; ++bit) {
                lines(0x74u | ((byte >> bit) & 1u));
                lines(0x76u | ((byte >> bit) & 1u));
            }
        }
        for (uint8_t& byte : in) {
            for (uint32_t bit = 0u; bit < 8u; ++bit) {
                lines(0x64u);
                lines(0x66u);
                byte = static_cast<uint8_t>(byte | ((arm7.Read16(0x04000138u) & 1u) << bit));
            }
        }
        lines(0x72u);
        return in;
    };
    const auto write = [&](const Bytes& bytes) { transfer(bytes, 0u); };
    const auto status1 = [&]() { return transfer({0x86u}, 1u)[0]; };
    const auto low = [&]() { return (arm7.Read16(0x04000134u) & 4u) == 0u; };
    const auto raised = [&]() { // and acknowledged
        const bool set = (arm7.Read32(0x04000214u) & 0x80u) != 0u;
        arm7.Write32(0x04000214u, 0x80u);
        return set;
    };
    const auto at = [&](int64_t seconds) { // the PC's clock, and 1/128 s for the chip to see it
        emugbds::core::fixed_console_time = noon + seconds;
        bus.io().AdvanceClock(261828u);
    };
    const auto start = [&]() {
        write({0x46u, 0x00u}); // a reset leaves the interrupts on
        status1();
        bus.io().Reset();
        emugbds::core::fixed_console_time = noon;
        arm7.Write16(0x04000134u, 0x8100u); // general-purpose mode, interrupt from SI
        raised();
    };

    start();
    write({0x46u, 0x04u});                 // INT1: alarm
    write({0x16u, 0x00u, 0xD2u, 0x81u}); // any day, 12 PM, minute 1
    at(59);
    t.Expect(!raised() && !low(), "no alarm before its time");
    at(60);
    t.Expect(raised() && low(), "the alarm pulls /INT low and raises the ARM7's interrupt");
    t.Expect(status1() == 0x12u && status1() == 0x02u, "status 1 says which alarm it was, once");
    at(120);
    t.Expect(!raised() && low(), "/INT stays low, so there is no second interrupt");
    write({0x46u, 0x00u});
    t.Expect(!low(), "until the program turns the alarm off");
    at(86400 + 60 - 30);
    write({0x46u, 0x04u});
    at(86400 + 60);
    t.Expect(raised(), "an alarm without a day comes on the next one too");
    write({0x46u, 0x00u});
    write({0x46u, 0x04u});
    at(86400 + 90);
    t.Expect(!raised() && !low(), "turned on within its minute it waits for tomorrow");

    start();
    write({0x46u, 0x40u});                 // INT2: alarm 2
    write({0x56u, 0x84u, 0xD2u, 0x81u}); // the same time on a Friday
    at(60);
    t.Expect(!raised(), "an alarm looks at the day if it is told to");
    at(86400);
    raised();
    at(86400 + 60);
    t.Expect(raised() && low() && status1() == 0x22u, "alarm 2 has its own flag");

    start();
    write({0x46u, 0x04u});
    write({0x16u, 0x00u, 0xD2u, 0x81u});
    arm7.Write16(0x04000134u, 0x8000u);
    at(60);
    t.Expect(!raised() && low(), "without RCNT bit 8 the line falls and nothing is raised");
    start();
    write({0x46u, 0x04u});
    write({0x16u, 0x00u, 0x92u, 0x81u}); // 12, but AM
    at(60);
    t.Expect(!raised(), "the PM flag has to be right, in 24-hour mode too");

    start();
    write({0x46u, 0x02u});
    at(60);
    t.Expect(raised(), "every minute: its first");
    at(120);
    t.Expect(!raised() && low(), "held low after that");
    start();
    write({0x46u, 0x07u});
    at(60);
    const bool first = raised() && low();
    at(60);
    t.Expect(first && !low(), "the other minute mode lets go after a moment");
    at(120);
    t.Expect(raised(), "so the next one comes as well");

    for (const auto& [bits, hertz] : {std::pair<uint8_t, uint32_t>{0x01u, 1u}, {0x02u, 2u}, {0x04u, 4u}, {0x08u, 8u}, {0x10u, 16u}}) {
        start();
        write({0x46u, 0x01u});
        write({0x16u, bits});
        uint32_t count = 0u;
        for (uint32_t tick = 0u; tick < 3u * 128u; ++tick) {
            at(0);
            count += raised() ? 1u : 0u;
        }
        t.Expect(count == 3u * hertz, std::to_string(hertz) + " Hz gave " + std::to_string(count) + " interrupts in 3 seconds");
    }

    // A state in between. The clock is the PC's, so an alarm that was due since then comes right after loading.
    start();
    write({0x46u, 0x04u});
    write({0x16u, 0x00u, 0xD2u, 0x81u});
    at(30);
    auto& rtc = bus.io().rtc();
    const auto sync = [&](emugbds::core::StateStream& s) { rtc.SyncState(s); };
    std::string error;
    std::vector<uint8_t> waiting;
    std::vector<uint8_t> rung;
    t.Expect(emugbds::core::StateStream::Save(sync, waiting), "a state before the alarm");
    at(60);
    raised();
    t.Expect(emugbds::core::StateStream::Save(sync, rung), "and one after it");
    start();
    t.Expect(emugbds::core::StateStream::Load(sync, rung, error) && low() && !raised(), "/INT is low as it was: " + error);
    at(61);
    t.Expect(!raised() && status1() == 0x12u, "and does not fall again");
    start();
    t.Expect(emugbds::core::StateStream::Load(sync, waiting, error) && !low(), "the alarm is set: " + error);
    at(7200);
    t.Expect(raised() && low(), "and was missed while the emulator was closed");

    // The battery keeps the chip going while the console is switched off and on.
    start();
    write({0x46u, 0x44u});
    write({0x16u, 0x00u, 0xD2u, 0x81u}); // 12:01
    write({0x56u, 0x00u, 0xD2u, 0x82u}); // 12:02
    write({0x36u, 0x5Au});
    write({0x76u, 0xA5u});
    lines(0x76u); // switched off in the middle of a command
    bus.io().Reset();
    arm7.Write16(0x04000134u, 0x8100u);
    t.Expect(transfer({0xC6u}, 1u)[0] == 0x44u && transfer({0x96u}, 3u) == Bytes{0x00u, 0xD2u, 0x81u} &&
        transfer({0xD6u}, 3u) == Bytes{0x00u, 0xD2u, 0x82u}, "a console reset keeps the alarms");
    t.Expect(transfer({0xB6u}, 1u)[0] == 0x5Au && transfer({0xF6u}, 1u)[0] == 0xA5u, "and the clock's other settings");
    at(60);
    t.Expect(raised() && low(), "the alarm still comes");
    bus.io().Reset();
    arm7.Write16(0x04000134u, 0x8100u);
    t.Expect(low() && !raised() && status1() == 0x12u, "one that rang before the reset is still there to be read");
    write({0x46u, 0x00u});
    t.Expect(!low(), "and to be turned off");
    emugbds::core::fixed_console_time = 0;
}


// An alarm wakes a console that sleeps with nothing else to wait for.
void TestIndsRtcWakesConsole(TestContext& t) {
    std::vector<uint32_t> arm7 = {
        EncodeLdrLiteralAt(0u, 0x00u, 0x40u), EncodeMovImm(1u, 0x80u), EncodeStrReg(1u, 0u, 0u), // IE = SI
        EncodeLdrLiteralAt(0u, 0x0Cu, 0x44u), EncodeLdrLiteralAt(1u, 0x10u, 0x48u), 0xE1C010B0u, // RCNT = 8100h
        EncodeLdrLiteralAt(0u, 0x18u, 0x4Cu), EncodeMovImm(1u, 0xC0u), 0xE5C01000u,             // HALTCNT: sleep
        EncodeAddImm(5u, 5u, 1u), EncodeBranchRelativeWords(-3)};
    arm7.resize(0x14u, 0u);
    arm7[0x10u] = 0x04000210u;
    arm7[0x11u] = 0x04000134u;
    arm7[0x12u] = 0x8100u;
    arm7[0x13u] = 0x04000301u;
    const auto path = MakeTempRoot() / "inds-alarm" / "alarm.nds";
    WriteFile(path, BuildDualCpuNdsRom({EncodeBranchRelativeWords(-2)}, arm7));
    emugbds::core::fixed_console_time = 1767268800; // 12:00
    emugbds::inds::Core core;
    std::string error;
    if (BootSyntheticDs(t, core, path)) {
        auto& bus = const_cast<emugbds::inds::MemoryBus&>(core.memory()).arm7();
        const auto write = [&](std::initializer_list<uint8_t> bytes) {
            bus.Write16(0x04000138u, 0x72u);
            bus.Write16(0x04000138u, 0x76u);
            for (const uint8_t byte : bytes) {
                for (uint32_t bit = 0u; bit < 8u; ++bit) {
                    bus.Write16(0x04000138u, static_cast<uint16_t>(0x74u | ((byte >> bit) & 1u)));
                    bus.Write16(0x04000138u, static_cast<uint16_t>(0x76u | ((byte >> bit) & 1u)));
                }
            }
            bus.Write16(0x04000138u, 0x72u);
        };
        write({0x46u, 0x04u});
        write({0x16u, 0x00u, 0xD2u, 0x81u}); // 12:01
        t.Expect(core.RunFrame(error) && core.sleeping() && core.RunFrame(error) && core.RunFrame(error) && core.sleeping(), "the console sleeps");
        emugbds::core::fixed_console_time += 60;
        t.Expect(core.RunFrame(error) && !core.sleeping() && core.arm7().r[5] != 0u, "the alarm wakes it");
    }
    emugbds::core::fixed_console_time = 0;
}


// The save chip shows how long it writes in its status register; Nintendo's library waits for that after every page.
void TestIndsSaveChipBusy(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-save-busy";
    std::filesystem::create_directories(dir);
    WriteFile(dir / "card.nds", std::vector<uint8_t>(0x20000u, 0u));
    emugbds::core::RomImage rom;
    std::string error;
    t.Expect(rom.Load(dir / "card.nds", error), "the card: " + error);
    constexpr uint32_t kMs = 33514u;
    uint64_t now = 1000u;
    emugbds::inds::GameCard card;
    const auto insert = [&](size_t size, const std::string& what) {
        WriteFile(dir / "card.sav", std::vector<uint8_t>(size, 0u));
        card = {};
        card.AttachRom(&rom);
        t.Expect(card.LoadSave(dir / "card.sav", error), what + " loads: " + error);
    };
    const auto session = [&](const std::vector<uint8_t>& bytes) {
        for (size_t i = 0u; i < bytes.size(); ++i) {
            const uint32_t hold = i + 1u < bytes.size() ? 0x40u : 0u;
            card.WriteWord(0u, 0xA000u | hold | (static_cast<uint32_t>(bytes[i]) << 16u), 0x00FFFFFFu, now);
            now += 64u;
        }
        return static_cast<uint8_t>(card.ReadWord(0u, now) >> 16u);
    };
    const auto check = [&](size_t size, const std::vector<uint8_t>& command, uint32_t expected, const std::string& what) {
        insert(size, what);
        session(command);
        t.Expect((session({0x05u, 0u}) & 3u) == 0u, what + " without WREN: nothing to wait for");
        session({0x06u});
        session(command);
        const uint64_t start = now;
        t.Expect((session({0x05u, 0u}) & 3u) == (expected != 0u ? 3u : 0u), what + " is busy at once");
        now = start + expected - std::min(expected, 200u);
        t.Expect((session({0x05u, 0u}) & 1u) == (expected != 0u ? 1u : 0u), what + " still is just before the end");
        now = start + expected;
        t.Expect((session({0x05u, 0u}) & 3u) == 0u, what + " is ready then, with the latch off");
    };
    check(0x200u, {0x02u, 0u, 1u}, 5u * kMs, "a 0.5K EEPROM's write");
    check(0x10000u, {0x02u, 0u, 0u, 1u}, 5u * kMs, "a 64K EEPROM's write");
    check(0x10000u, {0x01u, 0u}, 5u * kMs, "a status register's write");
    check(0x8000u, {0x02u, 0u, 0u, 1u}, 0u, "FRAM's write");
    check(0x40000u, {0x02u, 0u, 0u, 0u, 1u}, kMs * 6u / 5u, "a FLASH page program");
    check(0x40000u, {0x0Au, 0u, 0u, 0u, 1u}, 11u * kMs, "a FLASH page write");
    check(0x40000u, {0xDBu, 0u, 0u, 0u}, 10u * kMs, "a FLASH page erase");
    check(0x40000u, {0xD8u, 0u, 0u, 0u}, 1000u * kMs, "a FLASH sector erase");

    // Reading takes no time, and leaves the write enable latch as it was.
    for (const size_t size : {size_t{0x200u}, size_t{0x8000u}, size_t{0x10000u}, size_t{0x40000u}}) {
        const std::string what = "a chip of " + std::to_string(size) + " bytes";
        const std::vector<uint8_t> read = size == 0x200u ? std::vector<uint8_t>{0x03u, 0u, 0u}
            : size == 0x40000u ? std::vector<uint8_t>{0x03u, 0u, 0u, 0u, 0u} : std::vector<uint8_t>{0x03u, 0u, 0u, 0u};
        insert(size, what);
        session(read);
        t.Expect((session({0x05u, 0u}) & 3u) == 0u, what + " is not busy after a read");
        session({0x06u});
        session(read);
        t.Expect((session({0x05u, 0u}) & 3u) == 2u, what + " stays write enabled over a read, and not busy");
    }

    // While it writes, it ignores everything but the status command (data sheets of ST's M95 EEPROM and M45PE FLASH).
    insert(0x10000u, "a 64K EEPROM");
    session({0x06u});
    session({0x02u, 0u, 0u, 0x5Au});
    const uint64_t written = now;
    t.Expect(session({0x03u, 0u, 0u, 0u}) == 0xFFu, "a busy chip does not answer a read");
    session({0x06u});
    session({0x02u, 0u, 1u, 0x77u});
    t.Expect(card.backup().data()[0] == 0x5Au && card.backup().data()[1] == 0u, "nor take another write");
    t.Expect((session({0x05u, 0u}) & 3u) == 3u, "its status is there all the time");
    // A read that begins just before it is ready is ignored to its end.
    now = written + 5u * kMs - 160u;
    t.Expect(session({0x03u, 0u, 0u, 0u}) == 0xFFu && now > written + 5u * kMs, "a command it has missed the start of does not count");
    t.Expect(session({0x03u, 0u, 0u, 0u}) == 0x5Au, "the next one does");
    t.Expect((session({0x05u, 0u}) & 3u) == 0u, "and what it ignored left no write enable latch");
    session({0x02u, 0u, 1u, 0x77u});
    t.Expect(card.backup().data()[1] == 0u, "so a write needs a new one");

    // An 8K chip may be FRAM, which is never busy. A game that does not wait knows that it is.
    insert(0x2000u, "an 8K chip");
    session({0x06u});
    session({0x02u, 0u, 0u, 0x11u});
    session({0x06u});
    session({0x02u, 0u, 1u, 0x22u});
    t.Expect(card.backup().data()[0] == 0x11u && card.backup().data()[1] == 0x22u, "a game with 8K of FRAM does not lose its second write");
    t.Expect((session({0x05u, 0u}) & 1u) == 0u, "and the chip is not busy from then on");

    // Both are in a state.
    insert(0x10000u, "a 64K EEPROM");
    session({0x06u});
    session({0x02u, 0u, 0u, 0x5Au});
    card.WriteWord(0u, 0xA040u | (0x03u << 16u), 0x00FFFFFFu, now); // a read it ignores, and the state in the middle of it
    now += 64u;
    const auto sync = [&](emugbds::core::StateStream& s) { card.SyncState(s, now); };
    std::vector<uint8_t> state;
    t.Expect(emugbds::core::StateStream::Save(sync, state), "a state in an ignored command");
    now += 5u * kMs;
    session({0u, 0u, 0u});
    t.Expect(session({0x03u, 0u, 0u, 0u}) == 0x5Au, "the game goes on");
    t.Expect(emugbds::core::StateStream::Load(sync, state, error), "back to it: " + error);
    t.Expect(session({0u, 0u, 0u}) == 0xFFu && session({0x03u, 0u, 0u, 0u}) == 0xFFu, "the rest is ignored too, and it is still busy");
}


// Waiting for the cartridge in the loop of Nintendo's library is not run round by round. The program cannot tell: it notes the
// time at every word, and gets the same times when it writes the last test so that the emulator does not know the loop.
void TestIndsCardWait(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-card-wait";
    std::filesystem::create_directories(dir);
    const auto times = [&](uint32_t last_test, const std::vector<uint32_t>& arm7) {
        const std::vector<uint32_t> arm9 = {
            0xE3A00301u, 0xE2808F68u, // r0 = 4000000h, r8 = 40001A0h
            0xE3A04102u, 0xE3A02641u, // r4 = 80000000h, r2 = 4100000h
            0xE3A05402u, 0xE2855601u, // r5 = 2100000h
            0xE3A06502u, 0xE5806100u, // timer 0 on
            0xE3A030B7u, 0xE5883008u, // command B7h, address 0
            0xE3A03000u, 0xE588300Cu,
            0xE59F3024u, 0xE5883004u, // ROMCTRL = the word at the end
            0xE5981004u,              // loop: ldr r1,[r8,#4]
            0xE3110502u,              // tst r1,#800000h
            0x15923010u, 0x14853004u, // ldrne r3,[r2,#10h]; strne r3,[r5],#4
            0x15903100u, 0x14853004u, // ldrne r3,[r0,#100h]; strne r3,[r5],#4
            last_test,                // tst r1,#80000000h
            EncodeBranchRelativeWords(-9) ^ 0xF0000000u, // bne loop
            0xEAFFFFFEu,
            0xA1000657u,              // 200h bytes after a gap of 657h
        };
        WriteFile(dir / "wait.nds", BuildDualCpuNdsRom(arm9, arm7));
        auto core = std::make_unique<emugbds::inds::Core>();
        std::string error;
        t.Expect(core->Configure(std::nullopt, std::nullopt, std::nullopt, emugbds::core::DsBootMode::Direct, false, error) &&
            core->Initialize(error) && core->LoadPrimaryRom(dir / "wait.nds", error) && core->RunFrame(error), "the program runs: " + error);
        std::vector<uint32_t> noted;
        for (uint32_t i = 0u; i < 0x100u; ++i) {
            noted.push_back(const_cast<emugbds::inds::MemoryBus&>(core->memory()).arm9().Read32(0x02100000u + i * 4u));
        }
        return noted;
    };
    const std::vector<uint32_t> spin = {0xEAFFFFFEu};
    const std::vector<uint32_t> halt = {0xEF060000u, EncodeBranchRelativeWords(-3)};
    const auto full = times(0xE1110004u, spin); // tst r1,r4
    t.Expect((full[1] & 0xFFFFu) > 0x657u * 5u && (full[0xFFu] & 0xFFFFu) > (full[1] & 0xFFFFu) + 126u * 20u,
        "the words come after the gap, one by one: " + std::to_string(full[1] & 0xFFFFu) + " to " + std::to_string(full[0xFFu] & 0xFFFFu));
    t.Expect(times(0xE3110102u, spin) == full, "a known loop sees every word at the same time");
    t.Expect(times(0xE3110102u, halt) == full && times(0xE1110004u, halt) == full, "also while the ARM7 is halted");
}

// Two consoles on one in-process link: frames reach the other, directed frames get their ACK.
void TestIndsWifiLink(TestContext& t) {
    using emugbds::inds::MacAddress;
    using emugbds::inds::Wifi;
    using emugbds::inds::WifiPacket;
    struct Hub {
        std::array<std::vector<WifiPacket>, 2> inbox{};
        std::array<MacAddress, 2> macs{};
        std::array<bool, 2> present{};
    } hub;
    struct Endpoint final : emugbds::inds::WifiLink {
        Hub* hub = nullptr;
        size_t self = 0;
        void Exchange(const MacAddress& mac, std::vector<WifiPacket>& sent, std::vector<WifiPacket>& received,
                      std::vector<MacAddress>& peers) override {
            hub->macs[self] = mac;
            hub->present[self] = true;
            const size_t other = 1u - self;
            hub->inbox[other].insert(hub->inbox[other].end(), sent.begin(), sent.end());
            received = std::move(hub->inbox[self]);
            hub->inbox[self].clear();
            peers.clear();
            if (hub->present[other]) {
                peers.push_back(hub->macs[other]);
            }
        }
        void Leave() override { hub->present[self] = false; }
    };
    std::array<Wifi, 2> consoles;
    std::array<Endpoint, 2> links;
    for (size_t i = 0u; i < 2u; ++i) {
        links[i].hub = &hub;
        links[i].self = i;
        consoles[i].Reset();
        consoles[i].set_link(&links[i]);
    }
    const auto w16 = [&](Wifi& wifi, uint32_t offset, uint16_t value) {
        const bool high = (offset & 2u) != 0u;
        wifi.WriteWord(offset & ~3u, static_cast<uint32_t>(value) << (high ? 16u : 0u), high ? 0xFFFF0000u : 0x0000FFFFu);
    };
    const auto r16 = [&](Wifi& wifi, uint32_t offset) {
        return static_cast<uint16_t>(wifi.ReadWord(offset & ~3u) >> ((offset & 2u) != 0u ? 16u : 0u));
    };
    const auto run = [&](uint32_t us) { // both consoles side by side, in small steps
        for (uint32_t done = 0u; done < us; done += 32u) {
            consoles[0].Advance(32u * 34u);
            consoles[1].Advance(32u * 34u);
        }
    };
    for (size_t i = 0u; i < 2u; ++i) {
        Wifi& wifi = consoles[i];
        w16(wifi, 0x8018u, 0x0900u);                         // MAC 00:09:BF:00:00:0n
        w16(wifi, 0x801Au, 0x00BFu);
        w16(wifi, 0x801Cu, static_cast<uint16_t>((i + 1u) << 8u));
        w16(wifi, 0x8036u, 0u);
        w16(wifi, 0x8040u, 0x8000u);                         // powered at once
        w16(wifi, 0x8004u, 1u);
        w16(wifi, 0x8050u, 0x4C00u);
        w16(wifi, 0x8052u, 0x5F60u);
        w16(wifi, 0x8056u, 0x0600u);
        w16(wifi, 0x805Au, 0x0600u);
        w16(wifi, 0x80D0u, 0x0401u);
        w16(wifi, 0x8030u, 0x8001u);
    }
    run(600u); // both join the air
    const auto send = [&](const std::array<uint8_t, 6>& to) {
        Wifi& wifi = consoles[0];
        const uint16_t header[6] = {0u, 0u, 0u, 0u, 0x0014u, 32u};
        for (uint32_t i = 0u; i < 6u; ++i) {
            w16(wifi, 0x4000u + i * 2u, header[i]);
        }
        std::array<uint8_t, 28> ieee{0x08, 0x00, 0, 0};
        std::copy(to.begin(), to.end(), ieee.begin() + 4);
        for (uint32_t i = 0u; i < 28u; i += 2u) {
            w16(wifi, 0x400Cu + i, static_cast<uint16_t>(ieee[i] | (ieee[i + 1u] << 8u)));
        }
        w16(wifi, 0x802Cu, 0x0701u);
        w16(wifi, 0x80A0u, 0x8000u);
        w16(wifi, 0x80AEu, 0x0001u);
        run(1500u);
    };
    send({0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
    t.Expect(r16(consoles[1], 0x8054u) != 0x0600u, "a broadcast reaches the other console");
    const uint16_t after_broadcast = r16(consoles[1], 0x8054u);
    send({0x00, 0x09, 0xBF, 0x00, 0x00, 0x02});
    t.Expect(r16(consoles[0], 0x4000u) == 0x0001u && r16(consoles[0], 0x81C0u) == 0u,
        "a frame to the other console is ACKed");
    t.Expect(r16(consoles[1], 0x8054u) != after_broadcast, "and arrives there");
    send({0x00, 0x09, 0xBF, 0x00, 0x00, 0x07});
    t.Expect(r16(consoles[0], 0x4000u) == 0x0003u, "a frame to a console that is not there fails");

    // Multiplay: console 0 sends a CMD naming slave 1; console 1 (W_AID_LOW = 1) answers from REPLY1.
    const auto put = [&](Wifi& wifi, uint32_t at, std::initializer_list<uint16_t> halves) {
        for (const uint16_t half : halves) {
            w16(wifi, at, half);
            at += 2u;
        }
    };
    put(consoles[0], 0x4200u, {0u, 0u, 0u, 0u, 0x0014u, 34u,                 // TX header: 2 Mbit/s, 30 bytes + FCS
                               0x0228u, 0u, 0x0903u, 0x00BFu, 0x0000u,       // CMD to 03:09:BF:00:00:00
                               0u, 0u, 0u, 0u, 0u, 0u, 0u, 0x03E6u, 0x0002u, 0x1100u});
    put(consoles[1], 0x4400u, {0u, 0u, 0u, 0u, 0x0014u, 32u,                 // the reply, to the host's MAC
                               0x0118u, 0u, 0x0900u, 0x00BFu, 0x0100u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0x0000u, 0x0000u});
    w16(consoles[1], 0x8028u, 1u);
    w16(consoles[1], 0x8094u, 0x8200u);
    const uint16_t slave_rx = r16(consoles[1], 0x8054u);
    w16(consoles[0], 0x8010u, 0xFFFFu);
    w16(consoles[0], 0x8118u, 1000u);                    // W_CMD_COUNT running
    w16(consoles[0], 0x80EEu, 1u);
    w16(consoles[0], 0x8090u, 0x8100u);
    w16(consoles[0], 0x80AEu, 0x0002u);
    run(3000u);
    t.Expect(r16(consoles[0], 0x4200u) == 0x0001u && (r16(consoles[0], 0x8010u) & 0x1000u) != 0u,
        "the host's CMD ends with every slave replied, and IRQ12");
    t.Expect((r16(consoles[1], 0x4404u) & 0xFFu) == 1u && r16(consoles[1], 0x8098u) == 0x8200u,
        "the slave sent REPLY1 (moved to REPLY2, TXHDR[4] counted)");
    t.Expect(((r16(consoles[1], 0x8054u) - slave_rx) & 0x0FFFu) == 42u,
        "the slave heard the CMD once, then the CMD ACK");
    // W_CMD_COUNT running out at any moment (also while the CMD ACK is on the air) ends the CMD once.
    bool single_ack = true;
    for (uint16_t count = 30u; count <= 120u; ++count) {
        w16(consoles[0], 0x4000u, 0xABCDu); // nothing writes here
        w16(consoles[1], 0x8094u, 0x8200u);
        w16(consoles[0], 0x8118u, count);
        w16(consoles[0], 0x8090u, 0x8100u);
        w16(consoles[0], 0x80AEu, 0x0002u);
        run(2500u);
        single_ack = single_ack && r16(consoles[0], 0x4000u) == 0xABCDu && (r16(consoles[0], 0x8090u) & 0x8000u) == 0u;
    }
    t.Expect(single_ack, "a CMD gets one CMD ACK, however its time runs out");

    // Sequence numbers (GBATEK "DS Wifi Multiplay Master/Slave"): the CMD and its ACK use one each,
    // and a reply from REPLY2 carries W_TX_SEQNO.
    const uint16_t host_sequence = r16(consoles[0], 0x8210u);
    w16(consoles[1], 0x8094u, 0x8200u);
    w16(consoles[0], 0x8118u, 1000u);
    w16(consoles[0], 0x8090u, 0x8100u);
    w16(consoles[0], 0x80AEu, 0x0002u);
    run(3000u);
    t.Expect(r16(consoles[0], 0x8210u) == ((host_sequence + 2u) & 0x0FFFu), "the CMD and its ACK advance W_TX_SEQNO by two");
    t.Expect(r16(consoles[1], 0x4400u + 12u + 22u) == static_cast<uint16_t>(r16(consoles[1], 0x8210u) << 4u),
        "a reply carries W_TX_SEQNO");

    // Loading a state moves the console's clock back (or on); the air goes on at once either way.
    const auto sync = [&](emugbds::core::StateStream& s) { consoles[1].SyncState(s); };
    std::vector<uint8_t> state;
    std::string error;
    emugbds::core::StateStream::Save(sync, state);
    run(200000u);
    t.Expect(emugbds::core::StateStream::Load(sync, state, error), "a wifi state loads");
    run(600u);
    const uint16_t before_load = r16(consoles[1], 0x8054u);
    w16(consoles[1], 0x805Au, before_load);
    send({0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
    t.Expect(r16(consoles[1], 0x8054u) != before_load, "a console hears the others right after loading an older state");

    // Channels: with the firmware's table, a frame only reaches a console tuned to the same channel.
    std::vector<uint8_t> firmware(0x200u, 0u);
    firmware[0x40u] = 2u;
    const auto table_entry = [&](uint32_t at, uint32_t value) {
        firmware[at] = static_cast<uint8_t>(value);
        firmware[at + 1u] = static_cast<uint8_t>(value >> 8u);
        firmware[at + 2u] = static_cast<uint8_t>(value >> 16u);
    };
    for (uint32_t ch = 0u; ch < 14u; ++ch) {
        table_entry(0xF2u + ch * 6u, (5u << 18u) | (0x1000u + ch));
        table_entry(0xF5u + ch * 6u, (6u << 18u) | (0x2000u + ch));
    }
    const auto tune = [&](Wifi& wifi, uint32_t channel) {
        for (const uint32_t index : {5u, 6u}) {
            w16(wifi, 0x817Eu, static_cast<uint16_t>((index == 5u ? 0x1000u : 0x2000u) + channel - 1u));
            w16(wifi, 0x817Cu, static_cast<uint16_t>(index << 2u));
        }
    };
    for (Wifi& wifi : consoles) {
        t.Expect(wifi.Channel() == 0u, "no table: the channel is unknown");
        wifi.LoadChannelTable(firmware);
    }
    tune(consoles[0], 1u);
    tune(consoles[1], 7u);
    t.Expect(consoles[0].Channel() == 1u && consoles[1].Channel() == 7u, "the channel reads back from RF[5] and RF[6]");
    uint16_t heard = r16(consoles[1], 0x8054u);
    w16(consoles[1], 0x805Au, heard); // the RX buffer read to the end: room for what follows
    send({0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
    t.Expect(r16(consoles[1], 0x8054u) == heard, "a frame on another channel is not heard");
    tune(consoles[1], 1u);
    send({0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
    t.Expect(r16(consoles[1], 0x8054u) != heard, "a frame on the same channel is");
    consoles[0].LoadChannelTable(std::vector<uint8_t>(0x200u, 0u));
    t.Expect(consoles[0].Channel() == 0u, "a blank table leaves the channel unknown");
}

// Wifi hardware (GBATEK "DS Wifi"): IRQs, transmits, the RX buffer, timers, power.
void TestIndsWifi(TestContext& t) {
    emugbds::inds::Wifi wifi;
    wifi.Reset();
    constexpr uint32_t kRegs = 0x8000u; // 4808000h
    const auto w16 = [&](uint32_t offset, uint16_t value) {
        const bool high = (offset & 2u) != 0u;
        wifi.WriteWord(offset & ~3u, static_cast<uint32_t>(value) << (high ? 16u : 0u), high ? 0xFFFF0000u : 0x0000FFFFu);
    };
    const auto r16 = [&](uint32_t offset) {
        return static_cast<uint16_t>(wifi.ReadWord(offset & ~3u) >> ((offset & 2u) != 0u ? 16u : 0u));
    };
    const auto reg = [&](uint32_t r) { return kRegs + r; };
    const auto microseconds = [&](uint32_t us) { wifi.Advance(us * 34u); };
    t.Expect(r16(reg(0x000u)) == 0x1440u && r16(reg(0x03Cu)) == 0x0200u && r16(reg(0x052u)) == 0x4800u,
        "wifi registers start at their power-on values");
    const uint16_t random1 = r16(reg(0x044u));
    microseconds(10u);
    const uint16_t random2 = r16(reg(0x044u));
    t.Expect(random2 <= 0x7FFu && random1 != r16(reg(0x044u)), "W_RANDOM is an 11-bit value that keeps changing");

    // IRQs reach IF.Bit24 only when (W_IF AND W_IE) turns non-zero.
    w16(reg(0x012u), 0x4000u);
    w16(reg(0x21Cu), 0x4000u);
    t.Expect(wifi.ConsumeIrq() && !wifi.ConsumeIrq(), "a wifi IRQ is raised once");
    w16(reg(0x21Cu), 0x4000u);
    t.Expect(!wifi.ConsumeIrq(), "no new IRQ while (W_IF AND W_IE) stays non-zero");
    w16(reg(0x010u), 0x4000u);
    w16(reg(0x21Cu), 0x4000u);
    t.Expect(wifi.ConsumeIrq(), "after acknowledging, the next one is raised again");
    w16(reg(0x010u), 0xFFFFu);
    w16(reg(0x012u), 0u);

    // Power up: a queued enable completes with IRQ11.
    w16(reg(0x036u), 0u);
    w16(reg(0x004u), 1u);
    w16(reg(0x03Cu), 2u);
    microseconds(1100u);
    t.Expect((r16(reg(0x03Cu)) & 0x0200u) == 0u && (r16(reg(0x010u)) & 0x0800u) != 0u, "power-up ends with the wakeup IRQ");
    w16(reg(0x010u), 0xFFFFu);

    // A broadcast from LOC1: 2 Mbit/s, 24-byte IEEE header + 4-byte body + FCS = 32 bytes.
    const auto frame_at = [&](uint32_t address, uint8_t first_address_byte) {
        const uint16_t header[6] = {0u, 0u, 0u, 0u, 0x0014u, 32u};
        for (uint32_t i = 0u; i < 6u; ++i) {
            w16(0x4000u + address + i * 2u, header[i]);
        }
        const uint8_t ieee[28] = {0x08, 0x00, 0, 0, first_address_byte, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                  0x00, 0x09, 0xBF, 1, 2, 3, 0x00, 0x09, 0xBF, 1, 2, 3, 0, 0, 0xDE, 0xAD, 0xBE, 0xEF};
        for (uint32_t i = 0u; i < 28u; i += 2u) {
            w16(0x4000u + address + 12u + i, static_cast<uint16_t>(ieee[i] | (ieee[i + 1u] << 8u)));
        }
    };
    frame_at(0x000u, 0xFFu);
    w16(reg(0x02Cu), 0x0707u);
    w16(reg(0x0A0u), 0x8000u);       // LOC1 = halfword 0, requested
    w16(reg(0x0AEu), 0x0001u);       // W_TXREQ_SET LOC1
    t.Expect((r16(reg(0x0B6u)) & 1u) != 0u, "W_TXBUSY shows LOC1 while it is sent");
    microseconds(400u);               // 192 us preamble + 128 us data
    t.Expect((r16(reg(0x010u)) & 0x0082u) == 0x0082u, "a transmit raises TX start and TX done");
    t.Expect(r16(0x4000u) == 0x0001u && (r16(reg(0x0A0u)) & 0x8000u) == 0u && r16(reg(0x0B8u)) == 0x0001u,
        "a broadcast passes: TXHDR status okay, LOC1 released, W_TXSTAT done");
    t.Expect(r16(0x4000u + 12u + 22u) == 0x0000u && r16(reg(0x210u)) == 1u, "the sequence number goes in and advances");
    const auto sent = wifi.TakeTransmitted();
    t.Expect(sent.size() == 1u && sent[0].size() == 28u && sent[0][24] == 0xDEu, "the frame leaves without its FCS");
    w16(reg(0x010u), 0xFFFFu);

    // A frame to one console: no ACK, so the initial try plus two retries fail.
    frame_at(0x100u, 0x00u);
    w16(reg(0x02Cu), 0x0702u);
    w16(reg(0x0A4u), 0x8080u);       // LOC2 = halfword 80h
    w16(reg(0x0AEu), 0x0004u);
    microseconds(1200u);
    t.Expect(r16(0x4100u) == 0x0003u && (r16(reg(0x0B8u)) & 0x3003u) == 0x1003u, "a directed frame fails without its ACK");
    t.Expect(r16(reg(0x1C0u)) == 3u && r16(reg(0x1C0u)) == 0u, "each try counts a transmit error (read to clear)");
    t.Expect(wifi.TakeTransmitted().size() == 3u, "the retries go out too");
    w16(reg(0x010u), 0xFFFFu);
    // Cancelling a failing frame's request mid-air: no retry, and the slot is released.
    w16(reg(0x02Cu), 0x0707u);
    w16(reg(0x0A4u), 0x8080u);
    w16(reg(0x0AEu), 0x0004u);
    microseconds(250u);              // on the air
    w16(reg(0x0ACu), 0x0004u);       // W_TXREQ_RESET LOC2
    microseconds(400u);
    t.Expect((r16(reg(0x0B6u)) & 0x0004u) == 0u && r16(0x4100u) == 0x0003u && wifi.TakeTransmitted().size() == 1u,
        "a cancelled retry releases its slot as failed");
    r16(reg(0x1C0u));
    w16(reg(0x010u), 0xFFFFu);

    // Receive into the circular buffer at 4C00h-5F60h, then read it back through W_RXBUF_RD_DATA.
    w16(reg(0x050u), 0x4C00u);
    w16(reg(0x052u), 0x5F60u);
    w16(reg(0x056u), 0x0600u);
    w16(reg(0x05Au), 0x0600u);
    w16(reg(0x0D0u), 0x0401u);       // accept broadcasts from any BSS
    w16(reg(0x030u), 0x8001u);       // enable, latch the write cursor
    std::vector<uint8_t> frame(30u);
    frame[0] = 0x80u;                 // beacon
    for (uint32_t i = 4u; i < 10u; ++i) {
        frame[i] = 0xFFu;
    }
    frame[29] = 0x77u;
    t.Expect(wifi.Receive(frame, 20u), "a broadcast frame is received");
    t.Expect(r16(reg(0x054u)) == 0x0600u + (12u + 32u) / 2u, "W_RXBUF_WRCSR moves past the 4-byte-aligned frame");
    t.Expect((r16(reg(0x010u)) & 0x0041u) == 0x0041u, "receiving raises RX start and RX done");
    w16(reg(0x058u), 0x0C00u);
    const uint16_t flags = r16(reg(0x060u));
    r16(reg(0x060u));
    r16(reg(0x060u));
    const uint16_t rate = r16(reg(0x060u));
    const uint16_t length = r16(reg(0x060u));
    t.Expect((flags & 0x000Fu) == 1u && rate == 20u && length == 30u, "the RX header describes the beacon");
    w16(reg(0x058u), 0x0C00u + 12u + 28u);
    t.Expect(r16(reg(0x060u)) == 0x7700u, "the frame body follows the RX header");
    // A gap displacement far past the end still wraps into the ring.
    w16(reg(0x062u), 0x0C02u);
    w16(reg(0x064u), 0x0FFFu);
    w16(reg(0x058u), 0x0C00u);
    r16(reg(0x060u));
    const uint16_t cursor = r16(reg(0x058u));
    t.Expect(cursor >= 0x0C00u && cursor < 0x1F60u, "the read cursor stays inside the RX ring");
    w16(reg(0x062u), 0u);
    w16(reg(0x064u), 0u);

    // Timers: with a 2 ms beacon interval and 200h us pre-beacon, IRQ15 comes before IRQ14.
    w16(reg(0x010u), 0xFFFFu);
    w16(reg(0x08Cu), 2u);            // W_BEACONINT
    w16(reg(0x11Cu), 2u);            // W_BEACON_COUNT
    w16(reg(0x110u), 0x0200u);       // W_PRE_BEACON
    w16(reg(0x0EAu), 1u);            // compare (IRQ14/15) on
    w16(reg(0x0E8u), 1u);            // microsecond counter on
    microseconds(1600u);
    t.Expect((r16(reg(0x010u)) & 0xC000u) == 0x8000u, "the pre-beacon IRQ comes first");
    microseconds(600u);
    t.Expect((r16(reg(0x010u)) & 0x4000u) != 0u && r16(reg(0x11Cu)) == 2u, "then the beacon IRQ, reloading W_BEACON_COUNT");
    t.Expect(r16(reg(0x0F8u)) != 0u, "W_US_COUNT runs");
}

// Microphone: the touchscreen controller's AUX input (channel 6), GBATEK "DS Touch Screen Controller".
void TestIndsMicrophone(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm7 = bus.arm7();
    const auto exchange = [&](uint16_t spicnt, uint8_t out) {
        arm7.Write16(0x040001C0u, spicnt);
        arm7.Write16(0x040001C2u, out);
        return static_cast<uint8_t>(arm7.Read16(0x040001C2u));
    };
    constexpr uint16_t kTouchHold = 0x8000u | 0x0200u | 0x0800u;
    const auto convert = [&](uint8_t control, bool eight_bit) {
        exchange(kTouchHold, control);
        const uint8_t high = exchange(kTouchHold, 0u);
        const uint8_t low = exchange(0x8000u | 0x0200u, 0u);
        return eight_bit ? static_cast<uint16_t>((high << 1u) | (low >> 7u)) : static_cast<uint16_t>((high << 5u) | (low >> 3u));
    };
    constexpr uint8_t kAux12 = 0xE4u; // start, channel 6, 12-bit, single-ended
    constexpr uint8_t kAux8 = 0xECu;  // the same in 8-bit mode
    const int16_t loud[2] = {16000, -16000};
    bus.io().spi().PushMicrophoneSamples(loud, 2u);
    bus.io().spi().SetMicrophoneBlow(true);
    t.Expect(convert(kAux12, false) == 0x800u, "the microphone amplifier is off after power-up: nothing is heard");
    bus.io().spi().SetMicrophoneBlow(false);
    t.Expect(convert(kAux12, false) == 0x800u && convert(kAux12, false) == 0x800u, "neither blowing nor sound");
    exchange(0x8000u | 0x0800u, 0x02u); // power management register 2: amplifier on
    exchange(0x8000u, 0x01u);
    t.Expect(convert(kAux12, false) == 0x800u && convert(kAux8, true) == 0x80u, "a silent microphone reads mid-scale");
    const auto gain = [&](uint8_t value) {
        exchange(0x8000u | 0x0800u, 0x03u);
        exchange(0x8000u, value);
    };
    gain(2u);
    bus.io().spi().PushMicrophoneSamples(loud, 2u);
    t.Expect(convert(kAux12, false) == 0xBE8u, "a microphone sample reads as an offset from mid-scale");
    t.Expect(convert(kAux8, true) == 0x41u, "8-bit conversions take the top 8 bits");
    t.Expect(convert(kAux12, false) == 0x800u, "after the samples run out the microphone is silent");
    bus.io().spi().PushMicrophoneSamples(loud, 2u);
    gain(0u);
    const uint16_t quiet = convert(kAux12, false);
    gain(3u);
    t.Expect(quiet == 0x800u + 250u && convert(kAux12, false) == 0x800u - 2000u, "the amplifier's gain goes from a quarter to twice that");
    bus.io().spi().SetMicrophoneBlow(true);
    int loud_reads = 0;
    for (int i = 0; i < 16; ++i) {
        const int value = convert(kAux12, false);
        loud_reads += (value < 0x400 || value > 0xC00) ? 1 : 0;
    }
    t.Expect(loud_reads == 16, "blowing gives loud readings");

    std::string error;
    std::vector<uint8_t> state;
    const auto sync = [&](emugbds::core::StateStream& s) { bus.io().spi().SyncState(s, 0u); };
    const auto noise = [&] {
        std::array<uint16_t, 8> values{};
        for (uint16_t& value : values) {
            value = convert(kAux12, false);
        }
        return values;
    };
    emugbds::core::StateStream::Save(sync, state);
    const auto first = noise();
    t.Expect(noise() != first && emugbds::core::StateStream::Load(sync, state, error) && noise() == first, "a state brings back the same noise: " + error);
    bus.io().spi().SetMicrophoneBlow(false);
    bus.io().spi().PushMicrophoneSamples(loud, 2u);
    t.Expect(emugbds::core::StateStream::Load(sync, state, error) && convert(kAux12, false) == 0x800u, "what was said before the load is not heard after it");
}

void TestIndsDefaultFirmware(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-default-firmware";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    const auto read16 = [](const std::vector<uint8_t>& buf, size_t at) -> uint16_t {
        return static_cast<uint16_t>(buf[at] | (buf[at + 1u] << 8u));
    };
    const auto crc16 = [](uint16_t init, const uint8_t* data, size_t len) -> uint16_t {
        uint32_t crc = init;
        for (size_t i = 0u; i < len; ++i) {
            crc ^= data[i];
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc >> 1u) ^ ((crc & 1u) != 0u ? 0xA001u : 0u);
            }
        }
        return static_cast<uint16_t>(crc);
    };

    const auto nds = dir / "boot.nds";
    const uint32_t spin = EncodeBranchRelativeWords(-2);
    WriteFile(nds, BuildDualCpuNdsRom({spin}, {spin}));

    emugbds::inds::Core core;
    std::string error;
    t.Expect(core.Configure(std::nullopt, std::nullopt, std::nullopt, emugbds::core::DsBootMode::Direct, false, error) &&
             core.Initialize(error) && core.LoadPrimaryRom(nds, error),
        "inds core direct-boots with no BIOS or firmware file");

    const auto& bus = core.memory();
    const auto& fw = bus.firmware_image();
    t.Expect(!bus.HasFirmware(), "built-in firmware does not masquerade as a real firmware dump");
    t.Expect(bus.firmware_save_path().empty(), "built-in firmware has no on-disk save path");
    t.Expect(fw.size() == emugbds::inds::kDefaultFirmwareSize, "built-in firmware is 256 KiB");
    t.Expect(static_cast<uint32_t>(read16(fw, 0x20u)) * 8u == 0x3FE00u, "header [020h]*8 points to user settings at 3FE00h");

    // Wifi calibration CRC16 (init 0000h over [02Ch..02Ch+config_length)).
    const uint16_t cfg_len = read16(fw, 0x2Cu);
    t.Expect(cfg_len == 0x0138u, "wifi config length is 0138h");
    t.Expect(read16(fw, 0x2Au) == crc16(0x0000u, &fw[0x2Cu], cfg_len),
        "wifi calibration CRC16 matches GBATEK (initial 0)");
    t.Expect(fw[0x40u] == 2u && fw[0x41u] == 0x18u && fw[0x42u] == 0x0Cu,
        "wifi calibration uses Type2 RF9008 configuration");
    t.Expect((fw[0x36u] & 1u) == 0u && (fw[0x36u] | fw[0x37u] | fw[0x38u] | fw[0x39u] | fw[0x3Au] | fw[0x3Bu]) != 0u,
        "wifi calibration has a valid unicast MAC address");

    // Three Wifi AP slots: not configured (E7h=FFh, EFh=00h) with valid CRC16 (init 0000h over 00h..FDh).
    for (size_t base : {size_t{0x3FA00u}, size_t{0x3FB00u}, size_t{0x3FC00u}}) {
        t.Expect(fw[base + 0xE7u] == 0xFFu && fw[base + 0xEFu] == 0x00u,
            "wifi AP slot is marked not configured per GBATEK");
        t.Expect(read16(fw, base + 0xFEu) == crc16(0x0000u, &fw[base], 0xFEu),
            "wifi AP slot CRC16 matches GBATEK (initial 0)");
    }

    // Two User Settings copies: valid CRC16 (init FFFFh over 00h..6Fh), counters 0 and 1,
    // nickname "emuGBDS", English, valid colour and birthday.
    for (size_t base : {size_t{0x3FE00u}, size_t{0x3FF00u}}) {
        t.Expect(read16(fw, base + 0x00u) == 5u, "user settings version is 5");
        t.Expect(fw[base + 0x02u] <= 15u, "user settings favorite colour is in 0..15");
        t.Expect(fw[base + 0x03u] >= 1u && fw[base + 0x03u] <= 12u && fw[base + 0x04u] >= 1u && fw[base + 0x04u] <= 31u,
            "user settings birthday is valid");
        t.Expect(read16(fw, base + 0x1Au) == 7u, "user settings nickname length is 7");
        std::string nick;
        for (size_t i = 0u; i < 7u; ++i) {
            nick.push_back(static_cast<char>(read16(fw, base + 0x06u + i * 2u)));
        }
        t.Expect(nick == "emuGBDS", "user settings nickname is emuGBDS");
        t.Expect((read16(fw, base + 0x64u) & 7u) == 1u, "user settings language is English");
        t.Expect(read16(fw, base + 0x72u) == crc16(0xFFFFu, &fw[base], 0x70u),
            "user settings CRC16 matches GBATEK (initial FFFFh)");
    }
    const uint16_t count0 = read16(fw, 0x3FE70u);
    const uint16_t count1 = read16(fw, 0x3FF70u);
    t.Expect(((count1 - count0) & 0x7Fu) == 1u, "user settings copy 1 has update counter count0 + 1");

    // Direct boot copies current user settings to 027FFC80h and records flash address at 027FF868h.
    bool ram_matches = true;
    for (uint32_t i = 0u; i < 0x70u; ++i) {
        if (bus.DebugRead8(false, 0x027FFC80u + i) != fw[0x3FF00u + i]) {
            ram_matches = false;
            break;
        }
    }
    t.Expect(ram_matches, "direct boot copies built-in user settings to 027FFC80h");
    const uint32_t ram_user_addr =
        static_cast<uint32_t>(bus.DebugRead8(true, 0x027FF868u)) |
        (static_cast<uint32_t>(bus.DebugRead8(true, 0x027FF869u)) << 8u) |
        (static_cast<uint32_t>(bus.DebugRead8(true, 0x027FF86Au)) << 16u) |
        (static_cast<uint32_t>(bus.DebugRead8(true, 0x027FF86Bu)) << 24u);
    t.Expect(ram_user_addr == 0x3FE00u, "direct boot writes user settings flash offset to 027FF868h");

    // Touch calibration maps every pixel 1:1 through SetTouch and stays in valid 12-bit ADC range.
    auto& arm7 = const_cast<emugbds::inds::MemoryBus&>(bus).arm7();
    auto read_touch_adc = [&](uint8_t control) -> uint16_t {
        auto exchange = [&](uint16_t spicnt, uint8_t out) {
            arm7.Write16(0x040001C0u, spicnt);
            arm7.Write16(0x040001C2u, out);
            return static_cast<uint8_t>(arm7.Read16(0x040001C2u));
        };
        constexpr uint16_t kTouchHold = 0x8000u | 0x0200u | 0x0800u;
        exchange(kTouchHold, control);
        const uint8_t high = exchange(kTouchHold, 0u);
        const uint8_t low = exchange(0x8000u | 0x0200u, 0u);
        return static_cast<uint16_t>((high << 5u) | (low >> 3u));
    };
    const int32_t adc1_x = read16(fw, 0x3FF58u);
    const int32_t adc1_y = read16(fw, 0x3FF5Au);
    const int32_t scr1_x = fw[0x3FF5Cu];
    const int32_t scr1_y = fw[0x3FF5Du];
    const int32_t adc2_x = read16(fw, 0x3FF5Eu);
    const int32_t adc2_y = read16(fw, 0x3FF60u);
    const int32_t scr2_x = fw[0x3FF62u];
    const int32_t scr2_y = fw[0x3FF63u];
    bool touch_ok = true;
    for (const auto& [px, py] : std::array<std::pair<uint32_t, uint32_t>, 5>{{{0u, 0u}, {32u, 24u}, {128u, 96u}, {224u, 168u}, {255u, 191u}}}) {
        core.SetTouch(true, px, py);
        const int32_t ax = read_touch_adc(0xD1u);
        const int32_t ay = read_touch_adc(0x91u);
        const int32_t rx = (ax - adc1_x) * (scr2_x - scr1_x) / (adc2_x - adc1_x) + scr1_x;
        const int32_t ry = (ay - adc1_y) * (scr2_y - scr1_y) / (adc2_y - adc1_y) + scr1_y;
        if (ax <= 0 || ax >= 4095 || ay <= 0 || ay >= 4095 || rx != static_cast<int32_t>(px) || ry != static_cast<int32_t>(py)) {
            touch_ok = false;
        }
    }
    t.Expect(touch_ok, "built-in touch calibration maps pixels 1:1 across the screen");

    // Wifi channel table loaded from built-in firmware: tuning RF[5]/RF[6] selects channels 1..14.
    auto& mutable_bus = const_cast<emugbds::inds::MemoryBus&>(bus);
    auto& wifi = mutable_bus.io().wifi();
    wifi.WriteWord(0x04808184u, fw[0x41u] & 0x3Fu, 0xFFFFu); // W_RF_CNT: Type2 24-bit
    bool channels_ok = true;
    for (uint32_t ch = 1u; ch <= 14u; ++ch) {
        const size_t at = 0xF2u + (ch - 1u) * 6u;
        for (size_t k = 0u; k < 2u; ++k) {
            const uint32_t v = fw[at + k * 3u] | (fw[at + k * 3u + 1u] << 8u) | (fw[at + k * 3u + 2u] << 16u);
            wifi.WriteWord(0x0480817Eu, v & 0xFFFFu, 0xFFFFu);
            wifi.WriteWord(0x0480817Cu, (v >> 16u) & 0xFFu, 0xFFFFu);
        }
        if (wifi.Channel() != ch) {
            channels_ok = false;
        }
    }
    t.Expect(channels_ok, "wifi channel table from built-in firmware tunes all 14 channels");

    // SPI MAC delta patching still recomputes a valid wifi config CRC on the built-in image.
    mutable_bus.io().spi().set_mac_delta(3u);
    auto spi_read = [&](uint32_t addr, size_t count) {
        auto exchange = [&](uint16_t spicnt, uint8_t out) {
            arm7.Write16(0x040001C0u, spicnt);
            arm7.Write16(0x040001C2u, out);
            return static_cast<uint8_t>(arm7.Read16(0x040001C2u));
        };
        constexpr uint16_t kHold = 0x8000u | 0x0100u | 0x0800u;
        constexpr uint16_t kLast = 0x8000u | 0x0100u;
        exchange(kHold, 0x03u);
        exchange(kHold, static_cast<uint8_t>(addr >> 16u));
        exchange(kHold, static_cast<uint8_t>(addr >> 8u));
        exchange(kHold, static_cast<uint8_t>(addr));
        std::vector<uint8_t> out(count);
        for (size_t i = 0u; i < count; ++i) {
            out[i] = exchange(i + 1u == count ? kLast : kHold, 0u);
        }
        return out;
    };
    const std::vector<uint8_t> patched = spi_read(0x2Au, 2u + cfg_len);
    const uint16_t patched_crc = static_cast<uint16_t>(patched[0] | (patched[1] << 8u));
    t.Expect(patched[2u + (0x3Bu - 0x2Cu)] == static_cast<uint8_t>(fw[0x3Bu] + 3u),
        "SPI MAC delta offsets the built-in MAC address");
    t.Expect(patched_crc == crc16(0x0000u, &patched[2], cfg_len),
        "SPI MAC delta recomputes the built-in wifi config CRC16");

    // Writes to the built-in firmware stay in memory; FlushSave creates no firmware .sav on disk.
    t.Expect(core.FlushSave(error), "FlushSave succeeds with built-in firmware");
    bool any_fw_sav = false;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (entry.path().filename().string().find("firmware") != std::string::npos) {
            any_fw_sav = true;
        }
    }
    t.Expect(!any_fw_sav, "built-in firmware never writes a firmware .sav to disk");

    std::filesystem::remove_all(dir);
}

void TestIndsDldi(TestContext& t) {
    constexpr uint32_t kDldiRom = 0x500u;
    constexpr uint32_t kDldiRam = 0x02000100u;
    static constexpr uint32_t kBuffer = 0x021001FFu; // unaligned, crosses a memory boundary
    constexpr uint32_t kBootSector = 2048u;
    const auto dir = MakeTempRoot() / "inds-dldi";
    const auto retail = BuildDualCpuNdsRom({0xEAFFFFFEu}, {0xEAFFFFFEu});
    auto rom = retail;
    const std::array<uint8_t, 12> magic = {0xED, 0xA5, 0x8D, 0xBF, ' ', 'C', 'h', 'i', 's', 'h', 'm', 0};
    std::copy(magic.begin(), magic.end(), rom.begin() + kDldiRom);
    rom[kDldiRom + 0x0Cu] = 1u;
    rom[kDldiRom + 0x0Du] = 8u;
    rom[kDldiRom + 0x0Fu] = 8u;
    WriteLe32(rom, kDldiRom + 0x40u, kDldiRam);
    WriteLe32(rom, kDldiRom + 0x60u, 0x49444C44u); // "DLDI"
    for (unsigned operation = 0; operation < 6; ++operation) WriteLe32(rom, kDldiRom + 0x68u + operation * 4u, kDldiRam + 0x80u);
    WriteLe32(rom, kDldiRom + 0x80u, 0xE3A00000u); // placeholder startup returns false
    WriteLe32(rom, kDldiRom + 0x84u, 0xE12FFF1Eu);
    WriteFile(dir / "homebrew.nds", rom);
    auto small = rom;
    small[kDldiRom + 0x0Fu] = 7u;
    WriteFile(dir / "small.nds", small);
    WriteFile(dir / "retail.nds", retail);

    emugbds::inds::Core core;
    std::string error;
    core.set_save_in_memory(true);
    if (!BootSyntheticDs(t, core, dir / "homebrew.nds")) return;
    auto& bus = const_cast<emugbds::inds::MemoryBus&>(core.memory());
    auto& arm9 = bus.arm9();
    auto& cpu = const_cast<emugbds::arm::ArmCpu&>(core.arm9_cpu());
    const auto call = [&](uint32_t operation, uint32_t sector = 0, uint32_t count = 0, uint32_t address = 0x021001FFu) {
        auto& r = cpu.state().r;
        r[0] = sector; r[1] = count; r[2] = address; r[14] = 0x02000000u;
        r[15] = arm9.Read32(kDldiRam + 0x68u + operation * 4u);
        return cpu.Step(error) && cpu.Step(error) && r[15] == r[14] ? r[0] : 0xFFFFFFFFu;
    };
    t.Expect(!bus.dldi_patched() && call(0) == 0u, "the default without an image leaves the DLDI placeholder intact");
    core.ConfigureDldi(true, {}, false);
    t.Expect(core.LoadPrimaryRom(dir / "small.nds", error) && !bus.dldi_patched() && call(0) == 0u,
        "a 128-byte reservation cannot hold the driver");
    const bool patched = core.LoadPrimaryRom(dir / "homebrew.nds", error) && bus.dldi_patched();
    t.Expect(patched, "patch a version 1 DLDI placeholder: " + error);
    if (!patched) return;
    t.Expect(arm9.Read32(kDldiRam) == 0xBF8DA5EDu && arm9.Read32(kDldiRam + 0x64u) == 0x23u &&
        arm9.Read8(kDldiRam + 0x0Fu) == 8u && bus.io().card().RomByte(kDldiRom + 0x64u) == 0x23u &&
        bus.nds_rom()[kDldiRom + 0x64u] == 0u, "ARM9 and Slot-1 see the patched interface while the source ROM stays intact");
    t.Expect(call(0) == 1u && call(1) == 1u && call(4) == 1u && call(5) == 1u, "the four no-argument functions return true");
    t.Expect(call(2, kBootSector, 1) == 1u && arm9.Read8(kBuffer + 82u) == 'F' &&
        arm9.Read8(kBuffer + 510u) == 0x55u && arm9.Read8(kBuffer + 511u) == 0xAAu, "read the virtual SD FAT32 boot sector");
    t.Expect(call(2, 131071u, 2) == 0u && call(2, 0, 1, 0x03FFFF00u) == 0u &&
        call(3, 0, 2, 0x02FFFD00u) == 0u, "out-of-range sectors and non-RAM buffers return false");

    arm9.Write8(kBuffer, 0x37u);
    arm9.Write8(kBuffer + 900u, 0xA6u);
    t.Expect(call(3, 100, 2) == 1u, "two unaligned sectors write to the overlay");
    arm9.Write8(kBuffer, 0u);
    arm9.Write8(kBuffer + 900u, 0u);
    t.Expect(call(2, 100, 2) == 1u && arm9.Read8(kBuffer) == 0x37u && arm9.Read8(kBuffer + 900u) == 0xA6u,
        "reading back returns bytes from both sectors");
    std::vector<uint8_t> state;
    t.Expect(core.SaveState(state, error) && core.Reset(error) && call(0) == 1u, "reset reuses the patched ROM and mounted card");
    arm9.Write8(kBuffer, 0xC7u);
    t.Expect(call(3, 100, 1) == 1u && core.LoadState(state, error) &&
        call(2, 100, 2) == 1u && arm9.Read8(kBuffer) == 0x37u, "a state restores the earlier sector overlay: " + error);

    std::vector<uint8_t> image(512u * 1024u, 0u);
    image[510] = 0x55u; image[511] = 0xAAu;
    WriteFile(dir / "card.img", image);
    core.ConfigureDldi(false, dir / "card.img", true);
    t.Expect(core.LoadPrimaryRom(dir / "homebrew.nds", error) && bus.dldi_patched(), "an explicit image activates DLDI");
    arm9.Write8(kBuffer, 0x42u);
    t.Expect(call(3, 2, 1) == 1u, "write to the selected image");
    const auto on_disk = [&] {
        std::ifstream file(dir / "card.img", std::ios::binary);
        file.seekg(2 * 512);
        return file.get();
    };
    t.Expect(on_disk() == 0 && core.FlushDsiSd(error) && on_disk() == 0x42, "opt-in write-back reaches the disk only on flush");
    core.ConfigureDldi(true, dir / "missing.img", false);
    t.Expect(core.LoadPrimaryRom(dir / "retail.nds", error) && !bus.dldi_patched() && arm9.Read32(0x02000000u) == 0xEAFFFFFEu &&
        std::equal(retail.begin(), retail.end(), bus.nds_rom().data()), "ROMs without DLDI magic remain unchanged, even with an image configured");
}

void TestIndsSlot2Slide(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-slot2-slide";
    WriteFile(dir / "game.nds", BuildDualCpuNdsRom({0xEAFFFFFEu}, {0xEAFFFFFEu}));
    emugbds::core::BootRequest request;
    request.slot2_accessory = emugbds::core::Slot2Accessory::Slide;
    request.save_in_memory = true;
    emugbds::cores::InHouseDsCoreAdapter ds;
    std::string error;
    const bool loaded = ds.Configure(request, error) && ds.LoadPrimaryRom(dir / "game.nds", error);
    t.Expect(loaded, "boot with a Slot-2 Slide Controller: " + error);
    if (!loaded) return;
    auto& bus = const_cast<emugbds::inds::MemoryBus&>(ds.core().memory());
    auto& arm9 = bus.arm9();
    constexpr uint32_t kLatch = 0x08000000u, kData = 0x08100000u;
    const auto select = [&](uint8_t index) {
        arm9.Write16(kLatch, 0x000Cu); // power, write direction
        for (int bit = 7; bit >= 0; --bit) {
            const uint16_t pins = 0x000Cu | ((index >> bit) & 1u);
            arm9.Write16(kLatch, pins);
            arm9.Write16(kLatch, pins | 2u);
        }
        arm9.Write16(kLatch, 4u); // release the data line
    };
    const auto get = [&](int count) {
        uint8_t value = 0;
        for (int i = 0; i < count; ++i) {
            arm9.Write16(kLatch, 6u);
            value = static_cast<uint8_t>((value << 1u) | (arm9.Read16(kData) & 1u));
            arm9.Write16(kLatch, 4u);
        }
        return value;
    };
    const auto read = [&](uint8_t index) { select(index); return get(8); };
    t.Expect(read(0) == 0x03u && read(1) == 0x20u && read(2) == 0u, "serial product and revision IDs and idle status");
    emugbds::runtime::InputSnapshot input;
    input.slide_dx = 17; input.slide_dy = -5;
    ds.ApplyInput(input);
    input.slide_dx = 2; input.slide_dy = -1;
    ds.ApplyInput(input);
    t.Expect(read(2) == 0x80u && read(3) == 19u && read(3) == 0u && read(4) == 0xFAu &&
        read(4) == 0u && read(2) == 0u, "motion accumulates between polls and reading each axis clears its signed delta");
    input.slide_dx = 999; input.slide_dy = -999;
    ds.ApplyInput(input);
    t.Expect(read(2) == 0x98u && read(3) == 127u, "status reports overflow and positive motion saturates");
    select(4);
    t.Expect(get(4) == 8u, "first half of the negative saturated delta");
    std::vector<uint8_t> state;
    t.Expect(ds.SaveState(state, error) && get(4) == 0u && ds.LoadState(state, error) && get(4) == 0u,
        "a save state resumes an in-progress serial read");
    arm9.Write16(kLatch, 0x0104u);
    t.Expect(bus.rumble_active() && bus.arm7().Read16(kData) == 0u, "the latch controls rumble and the slot owner reads the sensor");
    arm9.Write16(kLatch, 0u);
    t.Expect(!bus.rumble_active() && read(2) == 0u, "power cycling clears motion and the motor output");
}

void TestIndsSlot2Accessories(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();

    // Rumble Pak: ID bit 1 cleared in open bus, and toggling AD1 pulses rumble_active().
    bus.SetSlot2Accessory(emugbds::core::Slot2Accessory::RumblePak);
    t.Expect((arm9.Read16(0x08000000u) & 0x0002u) == 0u, "Rumble Pak clears bit 1 in Slot-2 open-bus ID");
    t.Expect(!bus.rumble_active(), "Rumble Pak starts idle");
    arm9.Write16(0x08000000u, 0x0002u);
    t.Expect(bus.rumble_active(), "Rumble Pak pulses active when AD1 toggles");
    for (int i = 0; i < 4; ++i) bus.AdvanceSlot2Rumble();
    t.Expect(!bus.rumble_active(), "Rumble Pak decays back to idle after a few frames");

    // 8 MiB Memory Expansion Pak: unlock at 08240000h enables read/write at 09000000h..097FFFFFh.
    bus.SetSlot2Accessory(emugbds::core::Slot2Accessory::MemoryExpansion);
    t.Expect(arm9.Read8(0x080000B5u) == 0x24u && arm9.Read8(0x0801FFFFu) == 0x7Fu && arm9.Read16(0x08240002u) == 0u,
        "Memory Expansion Pak exposes option-pak ID and 0000h status at 08240002h");
    arm9.Write16(0x09000000u, 0xBEEFu);
    t.Expect(arm9.Read16(0x09000000u) == 0xFFFFu, "Expansion RAM ignores writes before unlock");
    arm9.Write16(0x08240000u, 0x0001u); // unlock
    arm9.Write16(0x09000000u, 0x1234u);
    arm9.Write16(0x097FFFFEu, 0xCAFEu);
    t.Expect(arm9.Read16(0x09000000u) == 0x1234u && arm9.Read16(0x097FFFFEu) == 0xCAFEu, "Unlocked 8 MiB Expansion RAM reads back");

    // Save-state round-trip preserves expansion RAM.
    std::vector<uint8_t> state;
    std::string error;
    t.Expect(emugbds::core::StateStream::Save([&](emugbds::core::StateStream& s) { bus.SyncState(s); }, state), "Memory Expansion state saves");
    arm9.Write16(0x09000000u, 0x0000u);
    t.Expect(emugbds::core::StateStream::Load([&](emugbds::core::StateStream& s) { bus.SyncState(s); }, state, error) &&
        arm9.Read16(0x09000000u) == 0x1234u && arm9.Read16(0x097FFFFEu) == 0xCAFEu, "Memory Expansion state restores: " + error);

    // Guitar Grip: 0xF9FF ID and active-low fret bits 3..6 at 0x0A000000.
    bus.SetSlot2Accessory(emugbds::core::Slot2Accessory::GuitarGrip);
    bus.SetSlot2GuitarFrets(0x0Au); // Yellow (bit 1 -> bit 4) + Green (bit 3 -> bit 6)
    t.Expect(arm9.Read16(0x08000000u) == 0xF9FFu && arm9.Read8(0x0A000000u) == static_cast<uint8_t>(~(0x0Au << 3u)),
        "Guitar Grip reports 0xF9FF ID and active-low fret buttons");

    // Taito Paddle Controller: ID 0Fh (EFFFh pulled high) and 12-bit rotary position at 0x0A000000..1.
    bus.SetSlot2Accessory(emugbds::core::Slot2Accessory::Paddle);
    t.Expect(arm9.Read16(0x08000000u) == 0xEFFFu && arm9.Read16(0x09FFFFFEu) == 0xEFFFu, "Paddle Controller exposes EFFFh ID");
    bus.SetSlot2Paddle(0x0ABCu);
    t.Expect(arm9.Read8(0x0A000000u) == 0xBCu && arm9.Read8(0x0A000001u) == 0x0Au,
        "Paddle Controller exposes 12-bit rotary position");

    // DS Motion Pak: 12-bit accelerometer X/Y/Z at 0x0A000000..5.
    bus.SetSlot2Paddle(0x0FFFu);
    t.Expect(arm9.Read8(0x0A000000u) == 0xFFu && arm9.Read8(0x0A000001u) == 0x0Fu, "the last paddle position is FFFh");
    bus.SetSlot2Paddle(static_cast<uint16_t>(bus.slot2_paddle() + 1u));
    t.Expect(arm9.Read8(0x0A000000u) == 0u && arm9.Read8(0x0A000001u) == 0u, "the paddle wraps from FFFh to zero");
    bus.SetSlot2Accessory(emugbds::core::Slot2Accessory::MotionPak);
    bus.SetSlot2Motion(50, -50);
    t.Expect(arm9.Read16(0x0A000000u) == (0x0800u + 400u) && arm9.Read16(0x0A000002u) == (0x0800u - 400u) &&
        arm9.Read16(0x0A000004u) == 0x0A00u, "DS Motion Pak reports tilted X/Y and 1g Z");

    // Easy Piano: ROM area returns E7FFh (ID 07h), and 09FFFFFEh reports 13 active-low keys (0..10, 13..14).
    bus.SetSlot2Accessory(emugbds::core::Slot2Accessory::EasyPiano);
    t.Expect(arm9.Read16(0x08000000u) == 0xE7FFu && arm9.Read16(0x09FFFFFCu) == 0xE7FFu && arm9.Read8(0x08000001u) == 0xE7u,
        "the Easy Piano returns E7FFh across the ROM area");
    t.Expect(arm9.Read16(0x09FFFFFEu) == 0xE7FFu, "no piano key is down at first");
    for (uint32_t key = 0u; key < 13u; ++key) {
        const uint32_t bit = key < 11u ? key : key + 2u;
        const uint32_t expected = 0xE7FFu & ~(1u << bit);
        bus.SetSlot2PianoKeys(static_cast<uint16_t>(1u << key));
        t.Expect(arm9.Read16(0x09FFFFFEu) == expected && arm9.Read8(0x09FFFFFEu) == (expected & 0xFFu) &&
            arm9.Read8(0x09FFFFFFu) == expected >> 8u,
            "piano key " + std::to_string(key) + " pulls its own bit low at 09FFFFFEh");
        bus.SetSlot2PianoKeys(0u);
        t.Expect(arm9.Read16(0x09FFFFFEu) == 0xE7FFu, "and lets go of it");
    }
    bus.SetSlot2PianoKeys(0xFFFFu);
    t.Expect(arm9.Read16(0x09FFFFFEu) == 0x8000u && bus.arm7().Read16(0x09FFFFFEu) == 0u, "a chord of all 13 clears bits 0..10 and 13..14; only the slot's owner sees it");
    t.Expect(emugbds::core::StateStream::Save([&](emugbds::core::StateStream& s) { bus.SyncState(s); }, state) &&
        emugbds::core::StateStream::Load([&](emugbds::core::StateStream& s) { bus.SyncState(s); }, state, error), "a state with the piano loads: " + error);
    bus.SetSlot2Accessory(emugbds::core::Slot2Accessory::None);
    t.Expect(arm9.Read16(0x09FFFFFEu) == 0xFFFFu, "without the piano its keys do nothing");
}


// A Boktai cartridge's light sensor read by a DS game, the way GBATEK's "GBA Cart Solar Sensor" does.
void TestIndsSlot2SolarSensor(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-slot2-solar";
    std::filesystem::create_directories(dir);
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    WriteLe32(rom, 0xC4u, 0x11223344u);
    WriteLe32(rom, 0xC8u, 0x55667788u);
    WriteFile(dir / "plain.gba", rom);
    rom[0xACu] = 'U';
    WriteFile(dir / "solar.gba", rom);
    constexpr uint32_t kData = 0x080000C4u;
    std::string error;
    const auto start = [&](auto& cpu) {
        cpu.Write16(0x080000C8u, 1u);
        cpu.Write16(0x080000C6u, 7u);
        cpu.Write16(kData, 2u);
        cpu.Write16(kData, 0u);
    };
    const auto count = [&](auto& cpu, uint32_t limit = 256u) {
        uint32_t clocks = 0u;
        for (; clocks < limit && (cpu.Read16(kData) & 8u) == 0u; ++clocks) {
            cpu.Write16(kData, 1u);
            cpu.Write16(kData, 0u);
        }
        return clocks;
    };
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    t.Expect(!bus.HasSolarSensor() && bus.LoadSlot2Rom(dir / "solar.gba", error) && bus.HasSolarSensor(), "a Boktai cartridge brings its sensor: " + error);
    t.Expect(arm9.Read32(kData) == 0x11223344u, "the ROM shows until the game turns reading on");
    const auto read = [&](uint32_t percent) {
        bus.SetSunlight(percent);
        start(arm9);
        return count(arm9);
    };
    const std::array<uint32_t, 5> light{read(0u), read(25u), read(50u), read(75u), read(100u)};
    t.Expect(light[0] == 0xE9u && light[4] == 0x51u, "E8h counts in the dark, 50h in full sun");
    t.Expect(light[0] > light[1] && light[1] > light[2] && light[2] > light[3] && light[3] > light[4], "and evenly in between");
    for (uint32_t i = 0u; i < light.size(); ++i) {
        t.Expect(light[i] == 0xE8u - i * 25u * (0xE8u - 0x50u) / 100u + 1u, "the count for " + std::to_string(i * 25u) + "%");
    }
    t.Expect(arm9.Read32(0x080000C8u) == 0x55660001u && arm9.Read8(0x080000C6u) == 7u && arm9.Read8(0x080000C5u) == 0u &&
        arm9.Read8(0x080000C3u) == rom[0xC3u] && arm9.Read8(0x080000CAu) == 0x66u, "only the six bytes are ports");
    arm9.Write8(0x080000C8u, 0u);
    t.Expect(arm9.Read16(0x080000C8u) == 1u, "byte writes do not reach the ROM bus");
    bus.arm7().Write16(0x080000C8u, 0u);
    t.Expect(arm9.Read16(0x080000C8u) == 1u && bus.arm7().Read16(kData) == 0u, "nor does the CPU without the slot");

    bus.SetSunlight(100u);
    start(arm9);
    count(arm9, 0x20u);
    std::vector<uint8_t> state;
    const auto sync = [&](emugbds::core::StateStream& s) { bus.SyncState(s); };
    t.Expect(emugbds::core::StateStream::Save(sync, state), "a state in the middle of a reading");
    bus.ResetMemory();
    t.Expect(arm9.Read32(kData) == 0x11223344u, "a reset turns the ports off");
    t.Expect(emugbds::core::StateStream::Load(sync, state, error) && count(arm9) == 0x51u - 0x20u, "goes on where it was: " + error);

    bus.SetSlot2Accessory(emugbds::core::Slot2Accessory::RumblePak);
    t.Expect(!bus.HasSolarSensor(), "another accessory takes the cartridge's place");
    bus.SetSlot2Accessory(emugbds::core::Slot2Accessory::Auto);
    arm9.Write16(0x04000204u, 0x0080u); // EXMEMCNT: the GBA slot goes to the ARM7
    start(bus.arm7());
    t.Expect(count(bus.arm7()) == 0x51u, "the ARM7 reads it when it has the slot");

    emugbds::inds::MemoryBus plain;
    t.Expect(plain.LoadSlot2Rom(dir / "plain.gba", error) && !plain.HasSolarSensor(), "other cartridges have none");
    plain.SetSunlight(100u);
    start(plain.arm9());
    t.Expect(plain.arm9().Read32(kData) == 0x11223344u && plain.arm9().Read32(0x080000C8u) == 0x55667788u, "and keep showing their ROM");

    // The player's setting, through the adapter.
    WriteFile(dir / "game.nds", BuildDualCpuNdsRom({0xEAFFFFFEu}, {0xEAFFFFFEu}));
    emugbds::cores::InHouseDsCoreAdapter ds;
    emugbds::core::BootRequest request;
    request.save_in_memory = request.slot2_save_in_memory = true;
    t.Expect(ds.Configure(request, error) && ds.SetSecondaryRom(dir / "solar.gba", error) && ds.LoadPrimaryRom(dir / "game.nds", error), "a DS game with Boktai in Slot-2: " + error);
    auto& cpu = const_cast<emugbds::inds::MemoryBus&>(ds.core().memory()).arm9();
    emugbds::runtime::InputSnapshot input;
    ds.ApplyInput(input);
    start(cpu);
    const uint32_t dark = count(cpu);
    input.sunlight = 100u;
    ds.ApplyInput(input);
    start(cpu);
    t.Expect(dark == 0xE9u && count(cpu) == 0x51u, "Game > Sunlight reaches the cartridge");
}

} // namespace

std::vector<NamedTest> DsDevicesTests() {
    return {
        {"inds_default_firmware", &TestIndsDefaultFirmware},
        {"inds_empty_card_slot", &TestIndsEmptyCardSlot},
        {"inds_spi_devices", &TestIndsSpiDevices},
        {"inds_cartridge_reads", &TestIndsCartridgeReads},
        {"inds_card_key1_boot", &TestIndsCardKey1Boot},
        {"inds_microphone", &TestIndsMicrophone},
        {"inds_touch_pressure", &TestIndsTouchPressure},
        {"inds_wifi", &TestIndsWifi},
        {"inds_wfc_protocols", &TestIndsWfcProtocols},
        {"inds_wfc_loopback", &TestIndsWfcLoopback},
        {"inds_wifi_link", &TestIndsWifiLink},
        {"inds_backup_memory", &TestIndsBackupMemory},
        {"inds_card_infrared", &TestIndsCardInfrared},
        {"inds_infrared_link", &TestIndsInfraredLink},
#ifdef _WIN32
        {"inds_infrared_windows", &TestIndsInfraredWindows},
        {"udp_link_peers_and_players", &TestUdpLinkPeersAndPlayers},
#endif
        {"inds_geometry_and_wifi_stubs", &TestIndsGeometryAndWifiStubs},
        {"inds_sound", &TestIndsSound},
        {"inds_slot2_cartridge", &TestIndsSlot2Cartridge},
        {"inds_slot2_accessories", &TestIndsSlot2Accessories},
        {"inds_slot2_slide", &TestIndsSlot2Slide},
        {"inds_dldi", &TestIndsDldi},
        {"inds_slot2_solar_sensor", &TestIndsSlot2SolarSensor},
        {"inds_math_unit", &TestIndsMathUnit},
        {"inds_rtc", &TestIndsRtc},
        {"inds_rtc_interrupts", &TestIndsRtcInterrupts},
        {"inds_rtc_wakes_console", &TestIndsRtcWakesConsole},
        {"inds_save_chip_busy", &TestIndsSaveChipBusy},
        {"inds_card_wait", &TestIndsCardWait},
    };
}

} // namespace emugbds::tests
