# DS WFC indirect access point

Enable **Settings > General > DS Online Wi-Fi (WFC indirect AP)** and restart the DS game.
In its Nintendo WFC Connection Setup, search for an access point and select **emuGBDS**, without a WEP key.
If your custom WFC service requires a DNS override, enter its numeric IPv4 address in **WFC DNS server (IPv4)** before restarting.
There is no default public DNS server. An empty DNS override advertises the gateway, which has no upstream resolver.
Host names, lists, short addresses, leading-zero octets and non-unicast addresses are refused.

WFC takes precedence on the DS radio over the local wireless switch. It works with that switch off.
The GB/GBA link cable settings are independent. WFC currently uses the existing Windows transport; source builds on
other operating systems run the AP protocols but cannot forward host traffic.
Note: while WFC is enabled, forwarded unicast IPv4 traffic can also reach localhost (`127.x`) and private LAN addresses,
so only turn WFC on for trusted ROMs. If you run a local WFC server, its DNS replies should return a non-loopback LAN IP
(the DS network stack itself rejects `127.0.0.1` replies with error 52200).

## Behavior specification

This is a virtual infrastructure BSS attached to the existing WifiLink interface, not a physical wireless adapter.
It advertises SSID `emuGBDS`, BSSID `00:09:BF:00:00:01`, channel 1, 1/2 Mbit basic rates and no privacy capability.
Beacons repeat at 100 TU using emulated time. Wildcard/matching SSID probes receive probe responses; open-system authentication
transaction 1 receives transaction 2, followed by association/reassociation with AID 1. Deauthentication and disassociation
stop guest data and close flows. The radio model recognizes the BSSID as a peer for transmission acknowledgments.

Data uses ToDS/FromDS 802.11 headers and LLC/SNAP. ARP resolves the gateway. DHCP Discover/Request receive Offer/ACK,
with address `10.64.0.2`, mask `255.255.255.0`, router/server `10.64.0.1`, a one-day lease and the configured DNS address.
DHCP stays internal, never broadcast on the host network. Echo requests to the gateway receive ICMP echo replies.

UDP tuples use connected nonblocking host datagram sockets; replies preserve remote IP and ports in the virtual network.
TCP SYN opens a nonblocking host connection. Success produces SYN-ACK, and failure produces RST-ACK. Guest and host
sequence spaces are independent. The proxy buffers up to 32 KiB of guest writes, handles partial host sends, advertises
the remaining window, suppresses repeated guest data, and allows one unacknowledged segment toward the DS (up to 1200 bytes,
limited by the guest MSS and receive window). It retransmits unacknowledged segments every 500 ms, with ten retries.
Guest FIN drains buffered writes before host send shutdown; host EOF becomes a guest FIN; guest RST and completed FIN/ACK
close the connection. Reset, power-down, state load and session teardown discard host network state.

Every IPv4 header and TCP/ICMP checksum is validated; nonzero incoming UDP checksums are validated. All generated packets
have IPv4 and transport checksums. Truncated headers/options, IP fragments and protected/fragmented 802.11 data are dropped.
No IP reassembly, IPv6, WEP/WPA, incoming port forwarding or arbitrary ICMP forwarding is provided. UDP payloads are limited
to 1472 bytes to avoid fragmentation. TCP supports ordinary stream connections without negotiated extensions such as window
scaling or SACK. Zero-window connections wait for a guest window update and are bounded by the idle timeout.
There are at most 64 host flows, 64 input/output frames per exchange and four UDP receives per flow per exchange.
UDP flows expire after 60 seconds of host time without traffic, TCP after 120 seconds. Pausing does not poll host sockets.

No network socket is created for a disabled AP, scanning, association, DHCP, ARP or ping. The only host socket implementation
is the original project file `host/src/inds/UdpWifiLink.cpp`; protocol parsing is isolated in `WfcAccessPoint.cpp`.
DNS queries are guest datagrams, never host DNS API calls. Gateway DNS requests can be redirected only to the configured numeric server.

## Verification and compatibility

`inds_wfc_protocols` verifies disabled behavior, scanning, authentication, AID 1, ARP, DHCP options and gateway ping.
`inds_wfc_loopback` binds ephemeral UDP/TCP servers exclusively to `127.0.0.1`, then verifies datagram echo and TCP
connect/data/FIN teardown through real AP frames, checksums, duplicate suppression and resource cleanup. It never uses a public server.
Frontend tests round-trip the opt-in and numeric DNS settings and reject malformed values. Retail WFC game/custom server
compatibility still needs manual testing; the original Nintendo WFC service is not supplied by this feature.

## Clean-room provenance

Sources: IEEE 802.11 management/data frame formats and open-system authentication; RFC 2131 (DHCP), RFC 791 (IPv4),
RFC 792 (ICMP), RFC 768 (UDP), RFC 793 (TCP); GBATEK "DS Wifi" and the existing project-owned WifiLink interface.
Behavior was specified in the task and the notes above, then implemented originally without consulting other emulator code.
Copied code: none. License impact: none; new project-owned code uses the repository's GPLv3 license.
