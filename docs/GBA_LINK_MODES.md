# GBA serial link modes

Enable Multiplayer in Settings > General to connect GBA windows on the same PC. Normal 8-bit, Normal 32-bit, Multi-Player and UART
share the existing `UdpWifiLink` transport on UDP ports 7080–7083. To reach another PC, enter its numeric IPv4 address and choose
different player slots on the two PCs. No address means loopback only. LAN behavior uses the same path, but has not been verified
between physical PCs.

Normal transfers exchange the data registers when one console supplies the clock and the other has armed an external-clock transfer.
Both consoles clear Start and can request the serial interrupt on completion. The peer's idle SO line is reflected in SI for ready handshakes.
The master receives ones without a peer; an external-clock
console keeps waiting. Linked completion can be delayed by transport quanta (2048 emulated cycles) and a missing answer times out after
16 quanta. A newly enabled link waits two quanta to discover a peer on the first transfer, including when no peer answers.
With Multiplayer disabled, the original unplugged bit timing is retained. This is a functional link rather than bit-level cable timing.

UART implements seven/eight-bit data, baud-based transmit timing, a shift register and optional four-entry transmit/receive FIFOs.
Reading SIODATA8 consumes one received byte, including when the CPU reads a halfword or word. The unused high byte does not consume
data. Status reads report receive empty, transmit full and overrun, and clear the error latch. IRQ enable gates transmit/receive events.
CTS uses the peer's receive readiness. Parity framing errors and physical line noise are not modeled.

## Experimental Wireless Adapter

Select GBA Wireless Adapter in General settings, or let a game perform the documented GPIO reset/wake sequence with Multiplayer enabled.
The selected accessory can answer its local login even without Multiplayer, while exchanging air packets requires Multiplayer.

The adapter handles the documented halfword login (ending in adapter ID 8001h), SO/SI handshakes, `9966` command/acknowledgment headers,
parameter collection and response reads. It also accepts command headers after attachment to allow a game's accessory reset path to recover.
The command interpreter provides Hello/reset, status, six-word game/user introductions, host advertising, directory scanning, client
selection, connection polling, data send/receive, clock-handoff notifications and disconnect/Bye. Queues and received packet lengths are
bounded. Stable transport slots identify adapters even when a peer leaves.

**This is an experimental two-adapter model. Pokémon FireRed/LeafGreen/Emerald Union Room compatibility is not established.**
GBATEK documents RFU framing and login, but leaves many commands unnamed and payload layouts unspecified or tentative. The directory,
status and data command payloads here are an original interoperability model for two instances of this emulator, not a hardware-verified
implementation of the retail game's RFU library. Four-child RFU sessions, RF acknowledgments/retransmission, signal strength and detailed
adapter clock switching are not implemented. Synthetic tests prove the modeled command/transport behavior, not retail game compatibility.
Unsupported commands return an error response rather than reporting false success.

Link connection, RFU protocol and UART FIFO state are deliberately excluded from save states, as was the existing Multi-Player link.
Loading disconnects the current session and cancels connected Normal/UART transfers. The game must reconnect or reset its adapter.
The serialized layout is unchanged and both version 22 and version 23 GBA states are tested.

## Clean-room provenance

- Sources consulted: the existing project-owned serial/transport interfaces, and GBATEK sections
  [GBA Communication Ports](https://problemkaputt.de/gbatek.htm#gbacommunicationports) and
  [GBA Wireless Adapter](https://problemkaputt.de/gbatek.htm#gbawirelessadapter).
- Design notes: reuse the quantum exchange boundary, retain unplugged timing and Multi-Player packets, latch Normal
  output before replacing input, bound UART/RFU queues, and keep connection state outside the existing serialized layout. RFU framing is
  specified; the higher-level RFU command payloads require hardware/game validation and are explicitly experimental.
- Copied code: none. No other emulator implementation was consulted. No new networking implementation or socket file was introduced.
- License impact: original project-owned GPLv3 code; no additional third-party code or licensing obligations.
