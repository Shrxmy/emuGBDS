#include "TestSupport.h"
#include "emugbds/inds/DsiCrypto.h"
#include "emugbds/inds/DsiNand.h"

namespace emugbds::tests {
namespace {

using namespace emugbds::inds;

template <size_t Size>
std::array<uint8_t, Size> Hex(const char* text) {
    std::array<uint8_t, Size> bytes{};
    auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    for (size_t i = 0; i < Size; ++i) {
        bytes[i] = static_cast<uint8_t>((digit(text[i * 2]) << 4) | digit(text[i * 2 + 1]));
    }
    return bytes;
}

void TestAes(TestContext& t) {
    const auto key = Hex<16>("000102030405060708090a0b0c0d0e0f");
    const auto plain = Hex<16>("00112233445566778899aabbccddeeff");
    const auto cipher = Hex<16>("69c4e0d86a7b0430d8cdb78070b4c55a");
    t.Expect(DsiCrypto::EncryptBlock(key, plain) == cipher, "FIPS-197 AES-128 encryption vector");
    t.Expect(DsiCrypto::DecryptBlock(key, cipher) == plain, "FIPS-197 AES-128 decryption vector");
    // NIST SP800-38A CTR example also fixes counter direction independently of round trips.
    const auto ctr_key = Hex<16>("2b7e151628aed2a6abf7158809cf4f3c");
    const auto counter = Hex<16>("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
    const auto ctr_plain = Hex<32>("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51");
    const auto expected = Hex<32>("874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff");
    std::array<uint8_t, 32> result{};
    DsiCrypto::CryptCtr(ctr_key, counter, ctr_plain.data(), result.data(), result.size());
    t.Expect(result == expected, "AES-CTR known answer across counter carry");
    DsiCrypto::CryptCtr(ctr_key, counter, result.data(), result.data(), result.size());
    t.Expect(result == ctr_plain, "AES-CTR in-place round trip");
    std::array<uint8_t, 31> reversed_plain{}, reversed_cipher{};
    for (unsigned i = 0; i < 31; ++i) {
        reversed_plain[i] = ctr_plain[(i & ~15u) + 15u - (i & 15u)];
        reversed_cipher[i] = expected[(i & ~15u) + 15u - (i & 15u)];
    }
    std::array<uint8_t, 31> dsi_result{};
    DsiCrypto::CryptCtrDsi(DsiCrypto::Reverse(ctr_key), DsiCrypto::Reverse(counter),
        reversed_plain.data(), dsi_result.data(), dsi_result.size());
    t.Expect(dsi_result == reversed_cipher, "DSi little-endian key, counter and FIFO ordering, including partial block");
    DsiCrypto::CryptCtrDsi(DsiCrypto::Reverse(ctr_key), DsiCrypto::Reverse(counter),
        dsi_result.data(), dsi_result.data(), dsi_result.size());
    t.Expect(dsi_result == reversed_plain, "DSi AES-CTR in-place partial-block round trip");
    auto overflow = Hex<16>("ffffffffffffffffffffffffffffffff");
    DsiCrypto::AddCounter(overflow, 1);
    t.Expect(overflow == DsiCrypto::Block{}, "128-bit counter wraps without undefined shifts");
}

void TestSha1AndScrambler(TestContext& t) {
    const std::string abc = "abc";
    t.Expect(DsiCrypto::Sha1(reinterpret_cast<const uint8_t*>(abc.data()), abc.size()) ==
        Hex<20>("a9993e364706816aba3e25717850c26c9cd0d89d"), "SHA-1 abc known answer");
    t.Expect(DsiCrypto::Sha1(nullptr, 0) == Hex<20>("da39a3ee5e6b4b0d3255bfef95601890afd80709"), "SHA-1 empty input");
    const std::string long_text = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    t.Expect(DsiCrypto::Sha1(reinterpret_cast<const uint8_t*>(long_text.data()), long_text.size()) ==
        Hex<20>("84983e441c3bd26ebaae4aa1f95129e5e54670f1"), "SHA-1 padding spans two blocks");
    t.Expect(DsiCrypto::ScrambleKey({}, {}) == Hex<16>("a538edfbffe7f93c697c3da0a9600964"), "DSi zero-key scrambler vector");
    t.Expect(DsiCrypto::ScrambleKey(Hex<16>("000102030405060708090a0b0c0d0e0f"), Hex<16>("101112131415161718191a1b1c1d1e1f")) ==
        Hex<16>("e5782d3c40243a7da9bc7de0e9a049a4"), "DSi scrambler carry and rotation vector");
}

void TestNand(TestContext& t) {
    const auto path = MakeTempRoot() / "dsi" / "synthetic-nand.bin";
    DsiNand::Identity id;
    id.cid = Hex<16>("00112233445566778899aabbccddeeff");
    id.console = Hex<8>("1122334455667708");
    const auto keys = DsiCrypto::DeriveNandKeys(id.console, id.cid);
    std::vector<uint8_t> file(4 * 512 + 64, 0);
    file[446 + 4] = 0x0B;
    WriteLe32(file, 446 + 8, 1);
    WriteLe32(file, 446 + 12, 3);
    file[510] = 0x55;
    file[511] = 0xAA;
    DsiCrypto::CryptCtrDsi(keys.key, keys.iv, file.data(), file.data(), 512);
    // Encrypt a second sector at its absolute block offset.
    DsiCrypto::Block counter = DsiCrypto::Reverse(keys.iv);
    DsiCrypto::AddCounter(counter, 32);
    std::fill_n(file.begin() + 512, 512, 0xA7);
    DsiCrypto::CryptCtrDsi(keys.key, DsiCrypto::Reverse(counter), file.data() + 512, file.data() + 512, 512);
    constexpr char magic[] = "DSi eMMC CID/CPU";
    std::copy_n(magic, 16, file.begin() + 2048);
    std::copy(id.cid.begin(), id.cid.end(), file.begin() + 2064);
    std::copy(id.console.begin(), id.console.end(), file.begin() + 2080);
    WriteFile(path, file);
    DsiNand nand;
    std::string error;
    t.Expect(nand.Open(path, error), "opens synthetic footer NAND");
    t.Expect(nand.has_footer() && nand.has_identity() && nand.sector_count() == 4, "footer excluded from sector count");
    t.Expect(nand.identity() && nand.identity()->cid == id.cid && nand.identity()->console == id.console, "footer CID and console ID parsed byte-exactly");
    t.Expect(nand.VerifyDecryptedMbr(), "synthetic encrypted partition table verifies");
    DsiNand::Sector sector{};
    t.Expect(nand.ReadDecryptedSector(1, sector) && std::all_of(sector.begin(), sector.end(), [](uint8_t b) { return b == 0xA7; }),
        "random-sector decryption adds sector*32 to IV");
    sector.fill(0x5C);
    t.Expect(nand.WriteSectors(1, 1, sector.data()), "sector overlay accepts guest write");
    sector.fill(0);
    t.Expect(nand.ReadSectors(1, 1, sector.data()) && sector[0] == 0x5C && sector[511] == 0x5C, "overlay shadows backing sector");
    t.Expect(!nand.WriteSectors(3, 2, sector.data()) && !nand.ReadSectors(0xFFFFFFFFu, 2, sector.data()), "overflow and out-of-range sector requests rejected");
    t.Expect(!nand.ReadSectors(0, 1, nullptr) && !nand.WriteSectors(0, 1, nullptr), "null transfer buffers rejected");
    nand.Close();
    std::ifstream original(path, std::ios::binary | std::ios::in);
    const std::vector<uint8_t> after{std::istreambuf_iterator<char>(original), std::istreambuf_iterator<char>()};
    t.Expect(after == file, "NAND backing file unchanged byte for byte");
    original.close();
    t.Expect(nand.Open(path, error) && nand.ReadSectors(1, 1, sector.data()) && sector[0] == file[512], "reopening discards transient overlay");
    nand.Close();
    file.resize(2048);
    WriteFile(path, file);
    t.Expect(nand.Open(path, error) && !nand.has_identity() && !nand.VerifyDecryptedMbr(), "raw NAND opens without keys and fails decryption safely");
    nand.Close();
    t.Expect(nand.Open(path, error, id) && nand.VerifyDecryptedMbr(), "raw NAND accepts external identity");
    nand.Close();
    file.pop_back();
    WriteFile(path, file);
    t.Expect(!nand.Open(path, error), "non-sector-aligned raw NAND rejected");
}

void TestDsiRamAndBios(TestContext& t) {
    MemoryBus bus(ConsoleModel::Dsi);
    auto& a9 = bus.arm9();
    auto& a7 = bus.arm7();
    const uint32_t ext = a9.Read32(0x04004008u);
    a9.Write32(0x04004008u, (ext & ~0xC000u) | 0x8000u);
    a9.Write32(0x02000100u, 0x11223344u);
    a9.Write32(0x02400100u, 0x55667788u);
    t.Expect(a7.Read32(0x02000100u) == 0x11223344u && a7.Read32(0x02400100u) == 0x55667788u, "DSi has independent RAM above 4 MiB on both CPUs");
    t.Expect(a9.Read32(0x0C400100u) == 0x55667788u && bus.DebugPeek(false, 0x0D400100u) == bus.DebugPeek(true, 0x02400100u), "16 MiB RAM aliases agree in pointer paths");
    a9.Write32(0x04004008u, ext & ~0xC000u);
    t.Expect(a9.Read32(0x02400100u) == 0x11223344u && a7.Read32(0x02C00100u) == 0x11223344u, "SCFG_EXT switches both CPUs to 4 MiB mirrors");
    a9.Write32(0x04004008u, (ext & ~0xC000u) | 0x4000u);
    t.Expect(a9.Read32(0x02400100u) == 0x11223344u, "RAM mode 1 also selects 4 MiB per GBATEK");
    a9.Write32(0x04004008u, ext | 0xC000u);
    t.Expect(a9.Read32(0x02400100u) == 0x55667788u, "switching RAM size keeps hidden physical bytes");
    t.Expect(bus.arm9().fast_memory()->read_pages[0x02400000u >> 14] != bus.arm9().fast_memory()->read_pages[0x02000000u >> 14], "fast pages track RAM mode");

    std::vector<uint8_t> bios(65536);
    std::fill_n(bios.begin(), 32768, 0x19);
    std::fill(bios.begin() + 32768, bios.end(), 0x73);
    const auto path = MakeTempRoot() / "dsi" / "synthetic-bios.bin";
    WriteFile(path, bios);
    std::string error;
    t.Expect(bus.LoadBios7(path, error) && bus.LoadBios9(path, error), "64 KiB BIOS files accepted only by DSi");
    t.Expect(a9.Read8(0xFFFF0000u) == 0x19 && a9.Read8(0xFFFFFFFFu) == 0x73 && a7.Read8(0xFFFFu) == 0x73, "full 64 KiB DSi BIOS ranges mapped");
    a9.Write16(0x04004000u, 0x101);
    t.Expect(a9.Read8(0xFFFF8000u) == 0x73, "ARM9 cannot write ROM lock");
    a7.Write16(0x04004000u, 0x101);
    t.Expect(a9.Read8(0xFFFF8000u) == 0 && a7.Read8(0x8000u) == 0 && a7.Read8(0x7FFFu) == 0x19, "ARM7 locks upper halves of both BIOSes");
    t.Expect(bus.DebugPeek(true, 0xFFFF8000u) == nullptr && bus.DebugPeek(false, 0x8000u) == nullptr &&
        a7.fast_memory()->read_pages[2] == nullptr, "BIOS locks cover debug pointers and fast pages");
    a7.Write16(0x04004000u, 0);
    t.Expect(a7.Read16(0x04004000u) == 0x101 && a7.Read8(0x8000u) == 0, "ROM locks cannot be undone");
    a9.Write32(0x04004008u, ext & ~0x80000000u);
    a9.Write32(0x04004008u, ext);
    t.Expect(a9.Read32(0x04004008u) == 0, "SCFG_EXT lock cannot be reopened");
    MemoryBus ds;
    t.Expect(ds.model() == ConsoleModel::Ds && !ds.LoadBios7(path, error), "DS remains default and rejects 64 KiB BIOS");
    t.Expect(ds.arm9().Read32(0x04004008u) == 0, "DS does not expose DSi registers");
}

void TestMbk(TestContext& t) {
    MemoryBus bus(ConsoleModel::Dsi);
    auto& a9 = bus.arm9();
    auto& a7 = bus.arm7();
    // A0 -> ARM9 slot0; A1 -> ARM7 slot1. Both CPUs get a 256 KiB image.
    a9.Write32(0x04004040u, 0x00008580u);
    a9.Write32(0x04004054u, 0x00403000u);
    a7.Write32(0x04004054u, 0x00403000u);
    a9.Write32(0x03000010u, 0xAABBCCDDu);
    a7.Write32(0x03010010u, 0x12345678u);
    t.Expect(a9.Read32(0x03000010u) == 0xAABBCCDDu && a7.Read32(0x03010010u) == 0x12345678u, "MBK1 and per-CPU MBK6 map physical A slots");
    t.Expect(a7.Read32(0x03000010u) == 0 && a9.Read32(0x03010010u) == 0, "unowned A slots hide legacy WRAM");
    t.Expect(bus.DebugPeek(true, 0x03000010u) == a9.fast_memory()->read_pages[0x03000000u >> 14] + 0x10, "MBK slow pointer agrees with fast page");
    a9.Write32(0x04004060u, 1);
    t.Expect(a7.Read32(0x04004060u) == 0, "ARM9 cannot write MBK9");
    a7.Write32(0x04004060u, 1);
    a9.Write8(0x04004040u, 0x81);
    t.Expect(a9.Read8(0x04004040u) == 0x80 && a9.Read32(0x03000010u) == 0xAABBCCDDu, "ARM7 MBK9 protects A0 slot from ARM9");
    a7.Write8(0x04004041u, 0x80);
    t.Expect(a7.Read8(0x04004041u) == 0x85, "ARM7 sees slot assignments as read-only");
    a7.Write32(0x04004060u, 0);
    a9.Write8(0x04004040u, 0x81);
    t.Expect(a9.Read32(0x03000010u) == 0 && a7.Read32(0x03000010u) == 0xAABBCCDDu, "slot ownership change updates both CPU page tables");
    // Map all eight B and C slots, alternating owners, at separate windows.
    a9.Write32(0x04004044u, 0x8D888580u);
    a9.Write32(0x04004048u, 0x9D989590u);
    a9.Write32(0x0400404Cu, 0x8D888580u);
    a9.Write32(0x04004050u, 0x9D989590u);
    for (auto* cpu : {&a9, &a7}) {
        cpu->Write32(0x04004058u, 0x00803040u); // B: 3040000h..307ffffh
        cpu->Write32(0x0400405Cu, 0x00C03080u); // C: 3080000h..30bffffh
    }
    for (unsigned slot = 0; slot < 8; ++slot) {
        auto& owner = (slot & 1) ? a7 : a9;
        auto& other = (slot & 1) ? a9 : a7;
        for (uint32_t base : {0x03040000u, 0x03080000u}) {
            const uint32_t address = base + slot * 0x8000u;
            owner.Write32(address, base + slot);
            t.Expect(owner.Read32(address) == base + slot && other.Read32(address) == 0, "MBK2..5 map each B/C physical slot in isolation");
            t.Expect(bus.DebugPeek((slot & 1) == 0, address) == owner.fast_memory()->read_pages[address >> 14], "B/C fast pages and slow pointers agree");
        }
    }
    a7.Write32(0x04004060u, 0x00010100u);
    a9.Write8(0x04004044u, 0x81);
    a9.Write8(0x0400404Cu, 0x81);
    t.Expect(a9.Read8(0x04004044u) == 0x80 && a9.Read8(0x0400404Cu) == 0x80, "MBK9 protects B and C assignments individually");
    // Smaller logical images repeat without moving any physical banks.
    for (unsigned size_code = 0; size_code < 3; ++size_code) {
        a9.Write32(0x04004058u, 0x00800040u | (size_code << 12));
        const uint32_t mirror = 0x03040000u + (0x8000u << size_code);
        t.Expect(bus.DebugPeek(true, mirror) == bus.DebugPeek(true, 0x03040000u), "MBK7 image size repeats selected slots at 32/64/128 KiB");
    }
    a7.Write32(0x04004054u, 0x00403010u);
    t.Expect(a7.Read32(0x03010010u) == 0x12345678u, "MBK slot index uses absolute address with a nonzero window start");
    // C supplies the underlying window, but an empty A window must cover it.
    a9.Write32(0x04004054u, 0x00C03080u);
    t.Expect(a9.Read32(0x03080000u) == 0, "A window has priority over C even with an empty slot");
    bus.set_wramcnt(0);
    t.Expect(a9.fast_memory()->read_pages[0x03080000u >> 14] == nullptr, "legacy WRAM changes preserve DSi holes");
}

void TestDsiInterruptsAndClock(TestContext& t) {
    MemoryBus bus(ConsoleModel::Dsi);
    auto& io = bus.io();
    auto& a9 = bus.arm9();
    auto& a7 = bus.arm7();
    a9.Write16(0x04004004u, 0x85);
    t.Expect(io.arm9_fast_clock() && io.Arm9ClockScale() == 4, "SCFG_CLK bit0 selects 134 MHz ARM9");
    int64_t balance = 24;
    io.BeginSlice(0, balance, 40);
    t.Expect(io.Now(0) == 4, "134 MHz slice position converts to bus clock");
    a9.Write16(0x04004004u, 0x84);
    t.Expect(io.Now(0) == 4, "changing SCFG_CLK does not reinterpret elapsed slice cycles");
    io.EndSlice(0);
    a9.Write16(0x04004004u, 0x84);
    t.Expect(!io.arm9_fast_clock() && io.Arm9ClockScale() == 2, "ARM9 returns to 67 MHz");
    io.RequestIrq2(0x108);
    t.Expect(!io.IrqAsserted(1) && !io.WakeRequested(1), "masked IE2 request does not wake ARM7");
    a7.Write32(0x04000218u, 0x108);
    t.Expect(io.WakeRequested(1) && !io.IrqAsserted(1), "extended interrupt releases ARM7 halt with IME clear");
    a7.Write32(0x04000208u, 1);
    t.Expect(io.IrqAsserted(1) && !io.IrqAsserted(0), "IE2/IF2 contributes to ARM7 IRQ assertion");
    a7.Write8(0x0400021Cu, 8);
    t.Expect(a7.Read32(0x0400021Cu) == 0x100 && io.IrqAsserted(1), "IF2 byte W1C leaves other lanes alone");
    a7.Write8(0x0400021Du, 1);
    t.Expect(!io.IrqAsserted(1) && !io.WakeRequested(1), "IF2 W1C clears extended wake source");
    a9.Write32(0x04000218u, ~0u);
    t.Expect(a9.Read32(0x04000218u) == 0, "extended interrupt registers are ARM7-only");
    MemoryBus ds;
    ds.io().RequestIrq2(~0u);
    ds.arm7().Write32(0x04000218u, ~0u);
    ds.arm7().Write32(0x04000208u, 1);
    t.Expect(!ds.io().IrqAsserted(1), "RequestIrq2 does nothing on DS");
}

void TestNdma(TestContext& t) {
    MemoryBus bus(ConsoleModel::Dsi);
    for (unsigned cpu_index = 0; cpu_index < 2; ++cpu_index) {
        auto& cpu = cpu_index ? bus.arm7() : bus.arm9();
        cpu.Write32(0x04004100u, ~0u);
        t.Expect(cpu.Read32(0x04004100u) == 0x800F0000u, "NDMAGCNT masks unused bits");
        const uint32_t source = 0x02010000u, dest = 0x02020000u;
        for (unsigned i = 0; i < 4; ++i) {
            cpu.Write32(source + i * 4, 0x01020300u + i);
        }
        for (unsigned ch = 0; ch < 4; ++ch) {
            const uint32_t base = 0x04004104u + ch * 0x1Cu;
            cpu.Write32(base, source);
            cpu.Write32(base + 4, dest);
            cpu.Write32(base + 12, 4);
            cpu.Write32(base + 24, 0xD0000000u);
            t.Expect(cpu.Read32(dest) == 0x01020300u && cpu.Read32(dest + 12) == 0x01020303u, "NDMA immediate copies all logical words");
            t.Expect(!(cpu.Read32(base + 24) & 0x80000000u) && (bus.io().iflags(cpu_index) & (1u << (8 + ch))), "NDMA immediate clears enable and requests channel IRQ");
            cpu.Write32(0x04000214u, 1u << (8 + ch));
            cpu.Write32(base + 4, dest + 12);
            cpu.Write32(base + 20, 0xBEEFCAFEu);
            cpu.Write32(base + 24, 0x90006400u); // fill source, decrement destination
            t.Expect(cpu.Read32(dest) == 0xBEEFCAFEu && cpu.Read32(dest + 12) == 0xBEEFCAFEu, "NDMA fill with decrement destination");
            cpu.Write32(base, source + 12);
            cpu.Write32(base + 4, dest);
            cpu.Write32(base + 24, 0x90002000u); // decrement source
            t.Expect(cpu.Read32(dest) == 0x01020303u && cpu.Read32(dest + 12) == 0x01020300u, "NDMA source decrement");
            cpu.Write32(base, source);
            cpu.Write32(base + 24, 0x90004000u); // fixed source
            t.Expect(cpu.Read32(dest) == 0x01020300u && cpu.Read32(dest + 12) == 0x01020300u, "NDMA fixed source repeats the addressed word");
            cpu.Write32(base + 24, 0x90000800u); // fixed destination
            t.Expect(cpu.Read32(dest) == 0x01020303u, "NDMA fixed destination receives successive source words");
        }
        const uint32_t base = 0x04004104u;
        cpu.Write32(base, source);
        cpu.Write32(base + 4, dest);
        cpu.Write32(base + 8, 3); // final trigger transfers only one word
        cpu.Write32(base + 12, 2);
        cpu.Write32(base + 24, 0x48000000u | 0x80000000u);
        bus.io().TriggerNdma(cpu_index, 7);
        t.Expect(cpu.Read32(base + 24) & 0x80000000u, "NDMA waits for selected peripheral trigger");
        bus.io().TriggerNdma(cpu_index, 8);
        t.Expect((cpu.Read32(base + 24) & 0x80000000u) && !(bus.io().iflags(cpu_index) & (1u << 8)), "partial NDMA total remains enabled without completion IRQ");
        bus.io().TriggerNdma(cpu_index, 8);
        t.Expect(!(cpu.Read32(base + 24) & 0x80000000u) && cpu.Read32(dest + 8) == 0x01020302u, "NDMA clips final logical block to remaining total");
        cpu.Write32(base + 4, dest);
        cpu.Write32(base + 8, 4);
        cpu.Write32(base + 12, 2);
        cpu.Write32(base + 24, 0x88009000u); // reload source/destination after block
        bus.io().TriggerNdma(cpu_index, 8);
        cpu.Write32(source, 0x76543210u);
        bus.io().TriggerNdma(cpu_index, 8);
        t.Expect(cpu.Read32(dest) == 0x76543210u, "NDMA source and destination reload for each trigger");
    }
}

void TestDsiState(TestContext& t) {
    MemoryBus bus(ConsoleModel::Dsi);
    bus.arm9().Write32(0x04004040u, 0x80);
    bus.arm9().Write32(0x04004054u, 0x00101000u);
    bus.arm9().Write32(0x03000000u, 0x12345678u);
    bus.arm9().Write16(0x04004004u, 0x85);
    bus.arm7().Write32(0x04000218u, 8);
    bus.io().RequestIrq2(8);
    auto writer = core::StateStream::Writer();
    bus.SyncState(writer);
    bus.ResetMemory();
    auto reader = core::StateStream::Reader(writer.data());
    bus.SyncState(reader);
    t.Expect(reader.ok() && reader.at_end(), "DSi memory and I/O state round trip");
    t.Expect(bus.arm9().Read32(0x03000000u) == 0x12345678u && bus.io().arm9_fast_clock() && bus.io().WakeRequested(1), "DSi state rebuilds WRAM pages, clock and extended IRQ cache");
    t.Expect(bus.DebugPeek(true, 0x03000000u) == bus.arm9().fast_memory()->read_pages[0x03000000u >> 14], "state load restores fast-page and decoder agreement");
}

} // namespace

std::vector<NamedTest> DsiTests() {
    return {{"DSi AES known answers and byte ordering", TestAes},
        {"DSi SHA-1 and key scrambler known answers", TestSha1AndScrambler},
        {"DSi NAND footer, decryption and read-only overlay", TestNand},
        {"DSi main RAM, BIOS and SCFG locks", TestDsiRamAndBios},
        {"DSi MBK windows, slot ownership and protection", TestMbk},
        {"DSi extended interrupts and ARM9 clock", TestDsiInterruptsAndClock},
        {"DSi NDMA immediate and peripheral transfers", TestNdma},
        {"DSi conditional memory and I/O save state", TestDsiState}};
}

} // namespace emugbds::tests
