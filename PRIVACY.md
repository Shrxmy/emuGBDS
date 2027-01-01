# Privacy

emuGBDS runs on your PC. It has no accounts, no ads and no telemetry, and it installs no background service. Nobody
gets usage statistics, crash reports or a list of your games.

This page describes version 0.9.0.

## Online features are off by default

emuGBDS never connects to the internet by itself. It does not look for new versions. Network traffic requires enabling multiplayer
or DS Online Wi-Fi as described below. Both are off by default.

**Release page** in **Tools → About emuGBDS** opens the project's page on GitHub in your browser, and only when you press it. From there the
browser's own rules and the
[GitHub Privacy Statement](https://docs.github.com/en/site-policy/privacy-policies/github-general-privacy-statement) apply.

## Local wireless, infrared and link cable

Off until you turn on multiplayer in **Settings → General**. Settings from an older version, where it was on at first, are kept.

DS wireless then connects emulator windows on the same PC. While a DS game runs, emuGBDS listens on one UDP port from 7064
to 7071. For the link cable it listens on one from 7072 to 7079 while a Game Boy game runs, and on one from 7080 to 7083
while a Game Boy Advance game runs. DS games whose card has an infrared port also use 7084 or 7085. As long as **Peer IP** is empty, all of them are on this PC's loopback address (127.0.0.1) only. Other devices cannot reach
them, but other programs on your PC could.

If you turn on multiplayer and enter the IPv4 address of another PC under **Peer IP**, emuGBDS listens on the same ports on all of this PC's
network connections while a game runs, and sends to those ports on the addresses you entered and on 127.0.0.1. Packets from any other address are dropped.

- They hold what the link cable, DS wireless or infrared port carries, such as a name or chat message in a game, and the console's MAC address
  for DS wireless. They are not encrypted, so use this on a network you trust.
- Only numeric addresses are accepted. emuGBDS never looks up a name (no DNS), and it does not search the network for other PCs.
- An address outside your own network is used just the same: the packets then go over the internet.
- If any part of the field is not a valid address, all of it is ignored and nothing leaves this PC.
- The addresses are kept in `emugbds.ini`. The diagnostic report leaves them out.

## DS Online Wi-Fi (WFC indirect AP)

**Off by default**, independently of multiplayer. Turn it on in **Settings → General → DS Online Wi-Fi (WFC indirect AP)**,
then restart the DS game. In the game's WFC Connection Setup, select the virtual open **emuGBDS** AP (channel 1).
It takes precedence over DS local wireless when both switches are on. GB/GBA multiplayer is independent.

- Disabled WFC emits no AP frames and opens no host sockets. Even when enabled, beacons, authentication, association,
  ARP, DHCP and gateway ping stay inside the emulator and open no sockets.
- Once associated, DS software can send UDP and TCP to numeric IPv4 destinations, including the internet or services on your
  own PC/network. emuGBDS opens nonblocking outbound sockets on demand, with no incoming listener or automatic server discovery.
  Payloads, such as game data or player names, go to the destinations selected by the DS software. The AP adds no encryption.
- **WFC DNS server (IPv4)** advertises the numeric address you enter to the DS. DS DNS packets may reach that server;
  the emulator never calls host DNS lookup APIs or inherits your PC's DNS servers. Empty advertises the virtual gateway
  `10.64.0.1`, with no upstream DNS service. Queries addressed to the gateway are forwarded only when you configure a DNS address.
- The AP is `10.64.0.1`, and DHCP assigns `10.64.0.2` with netmask `255.255.255.0`. These are virtual guest addresses;
  your operating system sees ordinary outbound connections from emuGBDS.
- The switch and DNS address are saved in `emugbds.ini`. Restarting/resetting the guest, loading a save state, powering down
  Wi-Fi, leaving the AP or closing the game disconnects current WFC sockets. Idle flows expire and resource counts are bounded.
- Host socket operations for WFC remain in `host/src/inds/UdpWifiLink.cpp`, the existing privacy-check allowlist entry.
  Automated forwarding tests use only local `127.0.0.1` servers and never contact internet hosts.

See [DS WFC notes](docs/DS_WFC.md) for setup, protocol limits and clean-room provenance.

## Microphone

Off until you turn on **Settings → Nintendo DS → Use the PC microphone**. It is then open only while a DS game runs and is
not paused. The sound goes to the game. emuGBDS makes no recording, but a game can keep what it hears in its own save
or memory, as on a real DS, so it can end up in a save state.

## Webcam

Off until you turn on **Settings → Nintendo DS → Use PC webcam for DSi Camera**. It is then open only while a game runs in DSi mode and
is not paused. The pictures go to the game. emuGBDS keeps no recording, but what the game holds in its memory can end up in a save state,
and photos it saves can end up on the virtual SD card if you keep that card's changes.

## What is kept on your PC

These files are not encrypted, and emuGBDS sends none of them. Beside `emugbds.exe`:

| File or folder | What is in it |
| --- | --- |
| `emugbds.ini` | Settings (with the peer IPs you entered), the recent and pinned games, playing time per game, the last folder, the window's place. Games and BIOS files are listed with their full paths. |
| `emugbds.log`, `emugbds.log.old` | When it started, and errors. Messages can name files and folders. A log past 256 KB becomes the `.old` one. |
| `states` | Save states: the console's memory, a small picture and the playing time. |
| `screenshots`, `dumps`, `reports` | Only what you make yourself. |
| `cheats` | The cheats you enter, one file per game, named after the game. |
| `dsi-sd` | SD card images you make under **Settings → Nintendo DS**. They hold what DSi software writes to the card, if you turned on keeping it. |
| `textures` | Your DS texture packs, and the textures a game shows while **Dump 3D textures** is on. |
| `rescued-saves` | Copies of saves that could not be written to their place. |

Beside each game: its save (`.sav`), up to 20 earlier versions in `.sav.vault` (five at first), and a `.sav.lock` while it
is in use. Beside a DS firmware file: a `.sav` with what the DS menu saves, such as the user name and birthday set there.

**Clear list** in **File → Open recent** forgets the recent games that are not pinned. It does not remove their playing
time, own settings or remembered cartridges. To forget all of that, close emuGBDS and delete `emugbds.ini`; your saves stay.
If the folder is synchronized or backed up by another program, such as OneDrive, that program copies these files too.

## Reports, memory and performance

- **Tools → Diagnostic report** describes your PC (Windows, processor threads, memory, graphics card), settings and speed,
  and the size and save chip of the game. The game's title and code are added only if you tick the box. File names and folders
  are left out. You see all of it first. It stays on your PC until you copy or save it and pass it on yourself.
- **Tools → Dump memory** writes a part of the console's memory to `dumps`. It can hold names you typed in the game and parts of
  the game itself. Look at it before you share it. The same goes for save states.
- **Tools → Memory viewer** only shows memory. It writes nothing.
- **Performance monitor**, in the CPU / IO panel (`F1`), reads emuGBDS's own processor time and memory, and the battery, once a
  second while it is open. The last two minutes stay in memory and are gone when emuGBDS closes.

## Graphics devices

Settings → Video lists local Vulkan graphics devices and their types. SDL loads the installed system Vulkan loader
for this query and for Vulkan rendering. Device information stays on your PC; the selected device name is kept in
`emugbds.ini` alongside the other video settings.

## Checking this

The source is open. `python tools/privacy-check.py --exe emugbds.exe` checks that nothing but opt-in DS WFC, local wireless, infrared and the link cable uses the network,
which addresses are built in and which libraries the program loads. It runs with the other tests.
