# DSi foundation (Milestone 1)

The implementation follows GBATEK's DSi SCFG, shared WRAM, NDMA, AES register
ordering, and eMMC image/encryption descriptions. AES-128 and SHA-1 are original
implementations of FIPS-197 and FIPS-180-4. No emulator code was copied; the
project's MIT license is unchanged.

Sources:

- https://problemkaputt.de/gbatek.htm#dsicontrolregistersscfg
- https://problemkaputt.de/gbatek.htm#dsinewsharedwram
- https://problemkaputt.de/gbatek.htm#dsinewdmandma
- https://problemkaputt.de/gbatek.htm#dsiadvancedencryptionstandardaes
- https://problemkaputt.de/gbatek.htm#dsisdmmcfilesystem
- https://doi.org/10.6028/NIST.FIPS.197-upd1
- https://doi.org/10.6028/NIST.FIPS.180-4

Hardware details that differ from the initial milestone brief:

- SCFG_EXT RAM modes 0 and 1 select 4 MiB; mode 2 selects 16 MiB. Mode 3
  safely aliases the available 16 MiB rather than allocating debugger RAM.
- ARM7 writes MBK9 to protect individual slot assignments from ARM9 writes.
  ARM9 writes MBK1..5; ARM7 reads them. Both CPUs own their MBK6..8 windows.
- SCFG_JTAG occupies the upper halfword at 04004006h on ARM7; ARM9 has
  SCFG_RST there. SCFG_ROM is set-only on ARM7 and read-only on ARM9.

`ConsoleModel::Ds` remains the default. DS allocates no new WRAM and appends no
DSi state fields. DSi RAM/WRAM pages use the existing fast memory tables;
new-WRAM windows hide older WRAM even when the selected slot is unassigned.
State files must be loaded on the same console model; RAM sizes and DSi section
tags reject a model mismatch without changing the DS format.

NAND base images are opened only through `std::ifstream` in binary input mode.
Guest sector writes are volatile overlays of encrypted/raw sectors, as seen by
the MMC controller. Closing or reopening the handler discards the overlay.
Footer identities or explicitly supplied identities are required for decryption;
there is no key discovery or recovery. SHA-1 digest bytes become the DSi
little-endian counter unchanged. Sector N starts at counter + N*32.

Milestone 2 can reuse `DsiCrypto` for the AES engine, `DsiNand` for the MMC
sector backend, `RequestIrq2` for new interrupt sources, and `TriggerNdma` for
logical-block FIFO transfers. The NDMA foundation implements word transfers
and address/count/IRQ semantics synchronously; physical-block arbitration and
BCNT delays still need scheduler events for cycle-accurate peripheral timing.
The foundation does not yet boot DSi firmware or expose DSi UI/CLI settings.
