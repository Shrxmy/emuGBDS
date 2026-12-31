# Virtual DSi SD card

Nintendo DSi mode enables a temporary 64 MiB SD card by default. In Settings >
Nintendo DS > DSi SD card, disable it or choose a raw FAT32 `.img` / `.bin` image.
An empty image path uses the built-in formatted card. Restart the game after
changing these settings.

For command-line launches, use `--sd-dsi <path>` to select an image or
`--no-sd-dsi` to leave the external slot empty. Custom images must have a size
representable by SDHC CSD v2: a multiple of 512 KiB, no larger than 32 GiB.

By default image files are opened for reading only. Guest writes live in a sparse
sector overlay, survive emulated hardware resets, and are included in save states.
Closing the session discards writes unless a save state was saved. Loading a
state requires the same SD base image (checked by full-file identity and size)
and the same enabled/disabled configuration. Older states have no SD contents;
they retain the currently configured card, while initializing its extra protocol
state. Internal NAND retains its separate read-only image and sector overlay.

The built-in card contains an MBR, a FAT32 partition with one sector per cluster,
two FATs, primary/backup boot sectors and FSInfo sectors, and an empty root
directory. Unallocated sectors take no memory. It uses SDHC block addressing even
though its small synthetic capacity is below retail SDHC capacities.

## Keeping writes

"Save writes back to SD image" (off by default) writes the changed sectors into the
image chosen in Settings when the game is closed or restarted. "Create blank 64 MiB
SD image..." makes a formatted card in `dsi-sd/` next to the program and selects it;
it does not tick that box. Images given with `--sd-dsi` are never written.

- Only sectors that differ are written, in place. There is no journal: a power cut
  during those moments can leave a half-updated card, so keep a copy of a card you
  care about.
- If the image cannot be written, the game stays open and says so. Closing it again
  drops the changes.
- The card stays read-only, with a notice, if another window has it, if the file is
  read-only, if it is one of the configured DSi system files, or if its first sector
  lacks the `55 AA` signature (an encrypted NAND dump does).
- Save states are tied to the card's contents. Once a session has changed the image,
  states made before it was closed no longer load in later sessions.

## Behavior and provenance

TMIO controller 0 selects external SD on port 0 and internal eMMC on port 1.
The cards keep separate RCA, APP_CMD, addressing and protocol state. Data
transfers latch their destination. SD initialization exposes CMD8, ACMD41 with
ready/CCS, a synthetic CID, CSD v2, SCR, SD Status (ACMD13) and 1/4-bit bus setup. Ordinary 512-byte
single/multi-block I/O uses the existing TMIO FIFO, DMA and completion paths.
Save-state format 18 adds external card data and port state, with version gates.

Sources consulted:

- [GBATEK: DSi SD/MMC protocol and I/O ports](https://problemkaputt.de/gbatek.htm#dsisdmmcprotocolandioprots)
- [DSiBrew: SD/MMC/SDIO registers](https://dsibrew.org/wiki/SD/MMC/SDIO_Registers)
- [SD Association simplified specifications](https://www.sdcard.org/downloads/pls/)
- [Microsoft FAT specification](https://academy.cba.mit.edu/classes/networking_communications/SD/FAT.pdf)
- Existing project-owned TMIO/NAND interfaces, synthetic tests and behavior of
  the locally supplied DSi applications.

Copied code: none. No upstream emulator implementation was consulted. License
impact: none; original project-owned implementation under the existing license.
