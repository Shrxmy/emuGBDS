#include "TestSupport.h"
#include "emugbds/boot/BootPolicy.h"
#include "emugbds/cores/InHouseDsCoreAdapter.h"
#include "emugbds/cores/InHouseGbCoreAdapter.h"
#include "emugbds/cores/InHouseGbaCoreAdapter.h"
#include "emugbds/inds/DsiCrypto.h"
#include "emugbds/inds/DsiNand.h"
#include "emugbds/inds/DsiNandFs.h"
#include "emugbds/inds/DsiWarmboot.h"
#include "emugbds/frontend/Session.h"
#include "emugbds/inds/DefaultFirmware.h"
#include "emugbds/runtime/RuntimeKernel.h"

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

void WriteAesBlock(arm::IBus& cpu, uint32_t address, const DsiCrypto::Block& fips, bool fifo = false) {
    const auto bytes = DsiCrypto::Reverse(fips);
    for (unsigned word = 0; word < 4; ++word) {
        uint32_t value = 0;
        for (unsigned byte = 0; byte < 4; ++byte) value |= uint32_t(bytes[word * 4 + byte]) << (byte * 8);
        cpu.Write32(address + (fifo ? 0 : word * 4), value);
    }
}
DsiCrypto::Block ReadAesBlock(arm::IBus& cpu) {
    DsiCrypto::Block bytes{};
    for (unsigned word = 0; word < 4; ++word) {
        const uint32_t value = cpu.Read32(0x0400440C);
        for (unsigned byte = 0; byte < 4; ++byte) bytes[word * 4 + byte] = static_cast<uint8_t>(value >> (byte * 8));
    }
    return DsiCrypto::Reverse(bytes);
}

void TestAesHardware(TestContext& t) {
    MemoryBus bus(ConsoleModel::Dsi);
    auto& cpu = bus.arm7();
    const auto key = Hex<16>("2b7e151628aed2a6abf7158809cf4f3c");
    const auto iv = Hex<16>("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
    const auto plain = Hex<16>("6bc1bee22e409f96e93d7e117393172a");
    const auto cipher = Hex<16>("874d6191b620e3261bef6864990db6ce");
    WriteAesBlock(cpu, 0x04004440, key);
    WriteAesBlock(cpu, 0x04004420, iv);
    cpu.Write32(0x04004404, 1u << 16);
    WriteAesBlock(cpu, 0x04004408, plain, true);
    t.Expect((cpu.Read32(0x04004400) & 31) == 4, "AES input FIFO accepts words while disabled");
    cpu.Write32(0x04004400, 0xE1000000);
    t.Expect(ReadAesBlock(cpu) == cipher, "AES hardware CTR NIST known answer and fixed little-endian FIFO order");
    t.Expect(!(cpu.Read32(0x04004400) >> 31) && (cpu.Read32(0x0400021C) & (1u << 12)), "AES completes and raises IF2 bit12");
    cpu.Write32(0x04004400, 0xF1000000);
    WriteAesBlock(cpu, 0x04004408, cipher, true);
    t.Expect(ReadAesBlock(cpu) == plain, "AES mode3 is also CTR");
    // Selecting a different slot without applying it keeps the current working key.
    cpu.Write32(0x04004400, 0xAC000000);
    WriteAesBlock(cpu, 0x04004408, plain, true);
    t.Expect(ReadAesBlock(cpu) == cipher, "AES key changes need explicit apply strobe");
    WriteAesBlock(cpu, 0x040044E0, {});
    WriteAesBlock(cpu, 0x040044F0, {});
    cpu.Write32(0x04004400, 0xAD000000);
    WriteAesBlock(cpu, 0x04004408, plain, true);
    auto expected = plain;
    const auto stream = DsiCrypto::EncryptBlock(DsiCrypto::Reverse(DsiCrypto::ScrambleKey({}, {})), iv);
    for (unsigned j = 0; j < 16; ++j) expected[j] ^= stream[j];
    t.Expect(ReadAesBlock(cpu) == expected, "AES last KeyY word scrambles selected KeyX/KeyY slot");
    t.Expect(cpu.Read32(0x04004440) == 0 && cpu.Read32(0x04004420) == 0 && cpu.Read32(0x04004404) == 0,
        "AES key, IV and block count registers are write only");
    cpu.Write32(0x04004400, 0x00C00000);
    t.Expect(!(cpu.Read32(0x04004400) & 0x00C00000), "DSi ignores nonexistent byte/word order flags");

    // Independent standard CCM answer generated with Python cryptography AESCCM.
    WriteAesBlock(cpu, 0x04004440, Hex<16>("000102030405060708090a0b0c0d0e0f"));
    WriteAesBlock(cpu, 0x04004420, Hex<16>("00000000000102030405060708090a0b"));
    const auto message = Hex<16>("101112131415161718191a1b1c1d1e1f");
    const auto encrypted = Hex<16>("2304e174c895d2a6690ad3fb1ef79b9f");
    const auto tag = Hex<16>("377add8a1566fb81ac22d6a7a8e4dce5");
    cpu.Write32(0x04004404, 1u << 16);
    cpu.Write32(0x04004400, 0x91070000);
    WriteAesBlock(cpu, 0x04004408, message, true);
    t.Expect(ReadAesBlock(cpu) == encrypted && ReadAesBlock(cpu) == tag, "AES CCM ciphertext and MAC match independent known answer");
    WriteAesBlock(cpu, 0x04004430, tag);
    cpu.Write32(0x04004400, 0x81170000);
    WriteAesBlock(cpu, 0x04004408, encrypted, true);
    t.Expect(ReadAesBlock(cpu) == message && (cpu.Read32(0x04004400) & (1u << 21)), "CCM decryption verifies AES_MAC and sets bit21");
    cpu.Write8(0x04004430, 0);
    cpu.Write32(0x04004400, 0x81170000);
    WriteAesBlock(cpu, 0x04004408, encrypted, true);
    t.Expect(ReadAesBlock(cpu) == message && !(cpu.Read32(0x04004400) & (1u << 21)), "CCM rejects modified MAC");
    cpu.Write32(0x04004400, 0x81070000);
    WriteAesBlock(cpu, 0x04004408, encrypted, true);
    t.Expect(cpu.Read32(0x04004400) >> 31, "CCM waits for FIFO authentication block");
    WriteAesBlock(cpu, 0x04004408, tag, true);
    t.Expect(ReadAesBlock(cpu) == message && (cpu.Read32(0x04004400) & (1u << 21)), "CCM verifies MAC from WRFIFO");
    cpu.Write32(0x04004400, 0x91000000);
    WriteAesBlock(cpu, 0x04004408, message, true);
    t.Expect(ReadAesBlock(cpu) == encrypted && ReadAesBlock(cpu) == Hex<16>("8b8486ca000000000000000000000000"), "CCM minimum MAC size pads unused bytes to zero");
    cpu.Write32(0x04004404, 0x00010001);
    cpu.Write32(0x04004400, 0x91070000);
    WriteAesBlock(cpu, 0x04004408, plain, true);
    WriteAesBlock(cpu, 0x04004408, message, true);
    t.Expect(ReadAesBlock(cpu) == encrypted, "CCM associated blocks authenticate without changing payload counter");
    const auto associated_tag = ReadAesBlock(cpu);
    WriteAesBlock(cpu, 0x04004430, associated_tag);
    cpu.Write32(0x04004400, 0x81170000);
    WriteAesBlock(cpu, 0x04004408, plain, true);
    WriteAesBlock(cpu, 0x04004408, encrypted, true);
    t.Expect(ReadAesBlock(cpu) == message && (cpu.Read32(0x04004400) & (1u << 21)), "CCM associated data authentication round trip");

    bus.ResetMemory();
    WriteAesBlock(cpu, 0x04004440, key);
    WriteAesBlock(cpu, 0x04004420, iv);
    WriteAesBlock(cpu, 0x02010000, plain);
    const uint32_t channel = 0x04004104;
    cpu.Write32(channel, 0x02010000); cpu.Write32(channel + 4, 0x04004408);
    cpu.Write32(channel + 8, 4); cpu.Write32(channel + 12, 4);
    cpu.Write32(channel + 24, 0x8A000800); // AES input, fixed destination.
    cpu.Write32(channel + 0x1C, 0x0400440C); cpu.Write32(channel + 0x20, 0x02020000);
    cpu.Write32(channel + 0x24, 4); cpu.Write32(channel + 0x28, 4);
    cpu.Write32(channel + 0x34, 0x8B004000); // AES output, fixed source.
    cpu.Write32(0x04004404, 1u << 16);
    cpu.Write32(0x04004400, 0xE1003000);
    const auto bytes = DsiCrypto::Reverse(cipher);
    bool matches = true;
    for (unsigned j = 0; j < 16; ++j) matches &= cpu.Read8(0x02020000 + j) == bytes[j];
    t.Expect(matches && !(cpu.Read32(channel + 24) >> 31) && !(cpu.Read32(channel + 0x34) >> 31),
        "AES starts input/output NDMA modes10/11 and completes both transfers");
}

void I2cSend(arm::IBus& cpu, uint8_t data, uint8_t control) {
    cpu.Write8(0x04004500, data); cpu.Write8(0x04004501, control);
}
uint8_t BptwlRead(arm::IBus& cpu, uint8_t reg) {
    I2cSend(cpu, 0x4A, 0x82); I2cSend(cpu, reg, 0x80);
    I2cSend(cpu, 0x4B, 0x82); cpu.Write8(0x04004501, 0xA1);
    return cpu.Read8(0x04004500);
}
void TestI2c(TestContext& t) {
    MemoryBus bus(ConsoleModel::Dsi); auto& cpu = bus.arm7();
    t.Expect(BptwlRead(cpu, 0x70) == 0 && BptwlRead(cpu, 0x20) == 0x8F, "BPTWL cold boot and healthy battery defaults");
    I2cSend(cpu, 0x4A, 0xC2);
    t.Expect((cpu.Read8(0x04004501) & 0x90) == 0x10 && (cpu.Read32(0x0400021C) & (1u << 13)), "I2C address ACK, synchronous completion and IF2 bit13");
    I2cSend(cpu, 0x70, 0x80); I2cSend(cpu, 1, 0x81);
    t.Expect(BptwlRead(cpu, 0x70) == 1, "BPTWL warm boot flag write/read with repeated start");
    I2cSend(cpu, 0x78, 0x82); I2cSend(cpu, 0, 0x80); I2cSend(cpu, 0, 0x80);
    I2cSend(cpu, 0x79, 0x82); cpu.Write8(0x04004501, 0xB0);
    const auto high = cpu.Read8(0x04004500); cpu.Write8(0x04004501, 0xA1);
    t.Expect(high == 0x22 && cpu.Read8(0x04004500) == 0x80, "camera stub ACKs and returns stable chip ID");
    auto cam_write16 = [&](uint8_t dev, uint16_t reg, uint16_t val) {
        I2cSend(cpu, dev, 0x82); I2cSend(cpu, static_cast<uint8_t>(reg >> 8), 0x80); I2cSend(cpu, static_cast<uint8_t>(reg), 0x80);
        I2cSend(cpu, static_cast<uint8_t>(val >> 8), 0x80); I2cSend(cpu, static_cast<uint8_t>(val), 0x81);
    };
    auto cam_read16 = [&](uint8_t dev, uint16_t reg) -> uint16_t {
        I2cSend(cpu, dev, 0x82); I2cSend(cpu, static_cast<uint8_t>(reg >> 8), 0x80); I2cSend(cpu, static_cast<uint8_t>(reg), 0x80);
        I2cSend(cpu, static_cast<uint8_t>(dev | 1u), 0x82);
        cpu.Write8(0x04004501, 0xB0); const uint8_t hi = cpu.Read8(0x04004500);
        cpu.Write8(0x04004501, 0xA1); const uint8_t lo = cpu.Read8(0x04004500);
        return static_cast<uint16_t>((uint16_t{hi} << 8) | lo);
    };
    cam_write16(0x7Au, 0x0018u, 0x4028u); // clear standby bit 0
    t.Expect((cam_read16(0x7Au, 0x0018u) & 0x4000u) == 0u && (cam_read16(0x7Au, 0x301Au) & 0x0004u) != 0u,
        "camera standby wakeup clears 0018h.bit14 and sets 301Ah.bit2 WakeupDone");
    cam_write16(0x7Au, 0x0014u, 0x21FBu); // enable PLL bit 1
    t.Expect((cam_read16(0x7Au, 0x0014u) & 0x8000u) != 0u, "camera PLL enable reports lock in 0014h.bit15");
    cam_write16(0x7Au, 0x098Cu, 0xA104u);
    t.Expect(cam_read16(0x7Au, 0x0990u) == 3u, "camera sequencer reports the preview state");
    cam_write16(0x7Au, 0x098Cu, 0xA103u); cam_write16(0x7Au, 0x0990u, 2u);
    t.Expect(cam_read16(0x7Au, 0x0990u) == 0u, "camera sequencer command completes");
    cam_write16(0x7Au, 0x098Cu, 0xA104u);
    t.Expect(cam_read16(0x7Au, 0x0990u) == 7u && cam_read16(0x78u, 0x0990u) == 0u, "only the addressed camera enters the capture state");
    cam_write16(0x7Au, 0x098Cu, 0x2103u); cam_write16(0x7Au, 0x0990u, 0x0100u);
    cam_write16(0x7Au, 0x098Cu, 0x2104u);
    t.Expect(cam_read16(0x7Au, 0x0990u) == 0x0300u, "16-bit sequencer accesses use the high byte");
    for (const uint8_t other : {uint8_t{0xA0}, uint8_t{0xE0}}) {
        I2cSend(cpu, other, 0x82);
        const bool nack = !(cpu.Read8(0x04004501) & 0x90);
        I2cSend(cpu, other | 1, 0x82); cpu.Write8(0x04004501, 0xA1);
        t.Expect(nack && cpu.Read8(0x04004500) == 0xFF, "the other make's camera addresses NACK and read FFh");
    }
    I2cSend(cpu, 0xFE, 0x82);
    t.Expect(!(cpu.Read8(0x04004501) & 0x90), "absent I2C device NACKs without hanging");
}

void TestWifiSdio(TestContext& t) {
    DsiWifiSdio wifi;
    const std::array<uint8_t, 6> mac{2, 3, 4, 5, 6, 7};
    wifi.SetMacAddress(mac); wifi.SetBoardType(2); wifi.Reset();
    t.Expect(wifi.ReadByte(0, 0x1004) == 1 && wifi.ReadByte(0, 0x1005) == 2,
        "AR6013 manufacturer CIS survives reset");
    wifi.WriteByte(0, 2, 2);
    t.Expect(wifi.ReadByte(0, 3) == 2 && wifi.ReadByte(0, 0x110) == 128, "SDIO enable/ready and function block size");
    const auto send = [&](const std::vector<uint8_t>& p) { wifi.WriteBlock(1, 0x1000 - static_cast<uint32_t>(p.size()), true, p.data(), static_cast<uint32_t>(p.size())); };
    const auto receive = [&]() { std::array<uint8_t, 128> p{}; wifi.ReadBlock(1, 0xF80, true, p.data(), 128); return p; };
    send({8, 0, 0, 0});
    std::array<uint8_t, 16> info{}; wifi.ReadBlock(1, 0x800, false, info.data(), 16);
    t.Expect(info[0] == 255 && info[4] == 12 && info[8] == 0x24 && info[11] == 0x23 && info[12] == 2,
        "BMI extended target-info response identifies AR6013");
    send({3, 0, 0, 0, 1, 0x10, 0x50, 0, 3, 0, 0, 0, 0x12, 0x34, 0x56});
    send({2, 0, 0, 0, 0, 0x10, 0x50, 0, 4, 0, 0, 0});
    std::array<uint8_t, 4> read{}; wifi.ReadBlock(1, 0x800, false, read.data(), 4);
    t.Expect(read == std::array<uint8_t, 4>{0, 0x12, 0x34, 0x56}, "BMI memory writes preserve byte lanes");
    send({1, 0, 0, 0});
    auto p = receive();
    t.Expect(p[0] == 0 && p[2] == 8 && p[6] == 1 && p[8] == 8 && p[10] == 0 && p[11] == 6,
        "BMI_DONE emits padded HTC ready with credits");
    for (uint8_t service = 0; service < 5; ++service) {
        send({0, 0, 8, 0, 0, 0, 2, 0, service, 1, 0, 0, 0, 0});
        p = receive();
        t.Expect(p[6] == 3 && p[8] == service && p[10] == 0 && p[11] == service + 1,
            "HTC connects each WMI control/data service");
    }
    wifi.WriteByte(0, 4, 3); wifi.WriteByte(1, 0x418, 1);
    send({0, 0, 2, 0, 0, 0, 4, 0});
    auto writer = core::StateStream::Writer(); wifi.SyncState(writer);
    DsiWifiSdio resumed; auto reader = core::StateStream::Reader(writer.data()); resumed.SyncState(reader);
    auto repeated = core::StateStream::Writer(); resumed.SyncState(repeated);
    t.Expect(repeated.data() == writer.data(), "SDIO internal-memory state has deterministic address order after load");
    t.Expect(reader.ok() && reader.at_end() && resumed.Advance(1000000) && resumed.IrqPending(),
        "SDIO state resumes delayed WMI startup and IRQ mask");
    t.Expect(wifi.Advance(1000000) && wifi.IrqPending(), "HTC setup schedules WMI startup");
    DsiSdMmc controller; controller.Reset(); controller.AttachWifi(&wifi);
    controller.WriteWord(0x34, 1, 0xFFFF, nullptr);
    controller.WriteWord(0x38, 6, 0xFFFF, nullptr);
    t.Expect(controller.TakeIrq() && controller.TakeCardIrq(), "TMIO routes pending card IRQ to controller and raw DATA1 lines");
    controller.RefreshCardIrq();
    t.Expect(!controller.TakeIrq(), "unchanged card level does not create repeated IRQ edges");
    p = receive();
    t.Expect(p[1] == 2 && p[6] == 1 && p[7] == 10, "HTC startup supplies endpoint credit trailer");
    p = receive();
    t.Expect(p[0] == 1 && p[6] == 6 && p[7] == 0x10, "WMI regulatory event uses control endpoint");
    p = receive();
    t.Expect(p[2] == 14 && p[6] == 1 && p[7] == 0x10 &&
        std::equal(mac.begin(), mac.end(), p.begin() + 8) && p[14] == 2 && p[16] == 0x6C && p[19] == 0x23,
        "DSi WMI ready uses MAC/PHY/padding/version layout, not generic ABI layout");
    controller.RefreshCardIrq();
    t.Expect(!wifi.IrqPending() && !(controller.ReadWord(0x34, ~0u) & 0x10000), "draining mailbox releases card IRQ");
    send({1, 0, 2, 0, 0, 0, 8, 0}); receive();
    wifi.WriteByte(0, 6, 8);
    t.Expect(!wifi.IrqPending() && wifi.ReadByte(0, 4) == 0 && wifi.ReadByte(0, 0x1004) == 1,
        "CCCR reset clears transport and masks while retaining board identity");

    MemoryBus bus(ConsoleModel::Dsi); auto& cpu = bus.arm7();
    const auto cmd52 = [&](bool write, uint32_t fn, uint32_t address, uint8_t data) {
        cpu.Write32(0x04004A04, (write ? 0x80000000u : 0u) | (fn << 28) | (address << 9) | data);
        cpu.Write16(0x04004A00, 52);
        return cpu.Read8(0x04004A0C);
    };
    t.Expect(cmd52(false, 0, 0, 0) == 0x32 && cmd52(true, 0, 2, 2) == 2 && cmd52(false, 0, 3, 0) == 2,
        "SDIO CMD52 traverses ARM7 TMIO registers to CCCR");
}

std::array<uint8_t, 0x20> AutoLoadBlock(uint64_t title) {
    std::array<uint8_t, 0x20> block{};
    std::copy_n("TLNC", 4, block.begin()); block[4] = 1; block[5] = 0x18;
    for (unsigned i = 0; i < 8; ++i) block[16 + i] = static_cast<uint8_t>(title >> (i * 8));
    block[24] = 0x17;
    const uint16_t crc = FirmwareCrc16(0xFFFF, block.data() + 8, block[5]);
    block[6] = static_cast<uint8_t>(crc); block[7] = static_cast<uint8_t>(crc >> 8);
    return block;
}

void TestWarmbootParameters(TestContext& t) {
    auto block = AutoLoadBlock(0x00030017484E4145ull);
    auto parsed = DsiAutoLoad::Parse(block);
    t.Expect(parsed && parsed->new_title == 0x00030017484E4145ull && parsed->flags == 0x17, "TLNC decodes little-endian title and validates BIOS CRC16");
    auto bad = block; bad[16] ^= 1;
    t.Expect(!DsiAutoLoad::Parse(bad), "corrupt TLNC title fails CRC");
    bad = block; bad[5] = 0;
    t.Expect(!DsiAutoLoad::Parse(bad), "TLNC zero length rejected");
    bad[5] = 0x19;
    t.Expect(!DsiAutoLoad::Parse(bad), "TLNC oversized CRC range rejected");
    bad = block; bad[0] = 0;
    t.Expect(!DsiAutoLoad::Parse(bad), "TLNC magic required");
    bad = block; bad[24] &= ~1;
    const uint16_t crc = FirmwareCrc16(0xFFFF, bad.data() + 8, bad[5]);
    bad[6] = static_cast<uint8_t>(crc); bad[7] = static_cast<uint8_t>(crc >> 8);
    t.Expect(!DsiAutoLoad::Parse(bad), "TLNC requires IsValid flag even with a correct CRC");
    MemoryBus bus(ConsoleModel::Dsi); auto& cpu = bus.arm7();
    const auto write = [&](uint8_t reg, uint8_t value) { I2cSend(cpu, 0x4A, 0x82); I2cSend(cpu, reg, 0x80); I2cSend(cpu, value, 0x81); };
    write(0x70, 1); write(0x11, 2);
    t.Expect(!bus.io().dsi_reset_requested(), "BPTWL reset-prevention value does not request reset");
    write(0x11, 1);
    t.Expect(bus.io().dsi_reset_requested() && BptwlRead(cpu, 0x11) == 0, "BPTWL force-reset strobe is latched and reads zero");
    auto writer = core::StateStream::Writer(); bus.SyncState(writer); bus.ResetMemory();
    auto reader = core::StateStream::Reader(writer.data()); bus.SyncState(reader);
    t.Expect(reader.ok() && bus.io().dsi_reset_requested(), "pending reset survives state round trip");
    bus.ResetMemory(true);
    t.Expect(!bus.io().dsi_reset_requested() && BptwlRead(cpu, 0x70) == 1, "warm hardware reset consumes strobe and preserves BPTWL boot flags");
    bus.ResetMemory();
    t.Expect(BptwlRead(cpu, 0x70) == 0, "cold reset clears warmboot flag");
}

void TestVirtualSd(TestContext& t) {
    MemoryBus bus(ConsoleModel::Dsi); auto& cpu = bus.arm7(); std::string error;
    auto command = [&](unsigned cmd, uint32_t arg = 0) {
        cpu.Write32(0x0400481C, 0); cpu.Write32(0x04004804, arg);
        cpu.Write16(0x04004800, static_cast<uint16_t>(cmd)); return cpu.Read32(0x0400480C);
    };
    auto status = [&] { return cpu.Read32(0x0400481C); };
    auto read = [&](uint32_t sector) {
        command(17, sector); DsiSdCard::Sector bytes{};
        for (unsigned i = 0; i < 256; ++i) {
            const uint16_t v = cpu.Read16(0x04004830);
            bytes[2 * i] = static_cast<uint8_t>(v); bytes[2 * i + 1] = static_cast<uint8_t>(v >> 8);
        }
        return bytes;
    };
    auto word = [](const DsiSdCard::Sector& b, unsigned at) {
        return uint32_t(b[at]) | (uint32_t(b[at + 1]) << 8) | (uint32_t(b[at + 2]) << 16) | (uint32_t(b[at + 3]) << 24);
    };
    t.Expect((status() & 0xB8) == 0xB0, "built-in SD inserted, writable and insertion event pending");
    cpu.Write32(0x0400481C, ~0x10u);
    t.Expect((status() & 0xB8) == 0xA0, "insertion event acknowledges without clearing physical card detection");
    command(0); t.Expect(status() & 1, "SD CMD0 resets and completes");
    t.Expect(command(0x408, 0x1AA) == 0x1AA && !(status() & (1u << 22)), "SD2 CMD8 echoes voltage/check pattern");
    t.Expect(command(55) & 0x20, "SD CMD55 sets APP_CMD response bit");
    t.Expect(command(41, 0x40FF8000) == 0xC0FF8000, "ACMD41 reports ready SDHC OCR and CCS");
    command(2); t.Expect(cpu.Read32(0x04004818) != 0, "SD CMD2 returns synthetic CID");
    t.Expect((command(3) >> 16) == 1, "SD CMD3 assigns RCA independently from MMC");
    command(9, 0x10000);
    std::array<uint8_t, 16> csd{};
    for (unsigned i = 1; i < 16; ++i) csd[i] = cpu.Read8(0x0400480B + i);
    auto bits = [&](unsigned low, unsigned width) {
        uint32_t v = 0; for (unsigned i = 0; i < width; ++i) v |= uint32_t((csd[(low + i) / 8] >> ((low + i) & 7)) & 1) << i;
        return v;
    };
    t.Expect(bits(126, 2) == 1 && (bits(48, 22) + 1) * 1024 == 131072 && bits(80, 4) == 9,
        "SDHC CSD v2 describes exact 64 MiB capacity and 512-byte blocks");
    t.Expect((command(7, 0x10000) & 0x1F00) == 0x900, "SD CMD7 enters transfer state");
    cpu.Write16(0x04004826, 8); command(55, 0x10000); command(51);
    t.Expect(cpu.Read16(0x04004830) == 0x0502, "SCR is SD2 with 1-bit and 4-bit support in wire order");
    for (unsigned i = 0; i < 3; ++i) cpu.Read16(0x04004830);
    t.Expect(status() & 4, "SCR transfer completes after exactly eight bytes");
    command(55, 0x10000); t.Expect(!(command(6, 2) & (1u << 22)), "ACMD6 selects 4-bit bus");
    t.Expect(!(command(0x40 | 6, 2) & (1u << 22)), "TMIO ACMD command type supplies automatic APP_CMD prefix");
    command(0x40 | 13);
    t.Expect(cpu.Read16(0x04004830) == 0x80, "ACMD13 SD Status reports the negotiated 4-bit bus");
    for (unsigned i = 1; i < 32; ++i) cpu.Read16(0x04004830);
    t.Expect(status() & 4, "ACMD13 data phase completes after 64 bytes");
    command(55, 0x10000); t.Expect(!(command(42, 0) & (1u << 22)), "ACMD42 disconnects card detect pull-up");
    t.Expect(!(command(16, 512) & (1u << 29)) && (command(16, 1024) & (1u << 29)), "SDHC accepts only fixed block length");
    cpu.Write16(0x04004826, 512);
    const auto mbr = read(0); const uint32_t start = word(mbr, 454), total = word(mbr, 458);
    t.Expect(mbr[510] == 0x55 && mbr[511] == 0xAA && mbr[450] == 0x0C && start + total == 131072,
        "virtual SD has in-range FAT32 LBA partition and valid MBR signature");
    const auto bpb = read(start); const uint32_t fat = word(bpb, 36), reserved = bpb[14] | (bpb[15] << 8);
    const uint32_t clusters = (total - reserved - bpb[16] * fat) / bpb[13];
    t.Expect(bpb[11] == 0 && bpb[12] == 2 && bpb[13] == 1 && bpb[16] == 2 && word(bpb, 32) == total &&
        word(bpb, 44) == 2 && clusters >= 65525 && fat * 128 >= clusters + 2 && bpb[510] == 0x55 && bpb[511] == 0xAA,
        "FAT32 BPB geometry, cluster classification and FAT capacity are consistent");
    t.Expect(read(start + 6) == bpb, "FAT32 backup boot sector matches");
    const auto info = read(start + 1);
    t.Expect(word(info, 0) == 0x41615252 && word(info, 484) == 0x61417272 && word(info, 488) == clusters - 1 &&
        word(info, 492) == 3 && word(info, 508) == 0xAA550000 && read(start + 7) == info, "FAT32 FSInfo and backup have valid signatures/free space");
    const auto table = read(start + reserved);
    t.Expect(word(table, 0) == 0x0FFFFFF8 && word(table, 4) == 0xFFFFFFFF && word(table, 8) == 0x0FFFFFFF &&
        read(start + reserved + fat) == table, "both FATs mark reserved entries and root end-of-chain");
    t.Expect(read(start + reserved + 2 * fat) == DsiSdCard::Sector{}, "root directory starts empty and terminates immediately");
    command(24, 10000);
    for (unsigned i = 0; i < 256; ++i) cpu.Write16(0x04004830, 0xA531);
    auto data = read(10000);
    t.Expect(data[0] == 0x31 && data[511] == 0xA5 && (status() & 4), "SD single block write/read uses sector addressing");
    cpu.Write16(0x04004808, 0x100); cpu.Write16(0x0400480A, 2);
    cpu.Write16(0x040048D8, 2); cpu.Write16(0x04004900, 2);
    command(25, 10001);
    for (unsigned i = 0; i < 256; ++i) cpu.Write32(0x0400490C, i < 128 ? 0x12345678 : 0xABCDEF01);
    command(18, 10001); bool matches = true;
    for (unsigned i = 0; i < 256; ++i) matches &= cpu.Read32(0x0400490C) == (i < 128 ? 0x12345678u : 0xABCDEF01u);
    t.Expect(matches && (status() & 4), "SD multi-block DATA32 read/write completes with auto stop");
    command(18, 10000); const uint32_t first = cpu.Read32(0x0400490C);
    auto writer = core::StateStream::Writer(); bus.SyncState(writer);
    cpu.Read32(0x0400490C); data.fill(0); bus.dsi_sd()->WriteSectors(10000, 1, data.data());
    auto reader = core::StateStream::Reader(writer.data()); bus.SyncState(reader);
    t.Expect(reader.ok() && reader.at_end() && cpu.Read32(0x0400490C) == first &&
        bus.dsi_sd()->ReadSectors(10000, 1, data.data()) && data[0] == 0x31,
        "state restores SD overlay, transfer destination and partially consumed FIFO");
    command(12); t.Expect((status() & 4) && (command(13) & 0x1F00) == 0x900, "CMD12 stops active transfer and CMD13 reports ready");
    command(17, 131072); t.Expect(status() & (1u << 19), "SD rejects out-of-range transfer");
    command(17, 0xFFFFFFFF); t.Expect(status() & (1u << 19), "SD rejects overflowing block address");
    const auto path = MakeTempRoot() / "dsi" / "sd-isolation.bin";
    std::vector<uint8_t> nand(4096, 0x69); WriteFile(path, nand);
    t.Expect(bus.LoadDsiNand(path, error), "SD isolation test mounts independent NAND");
    cpu.Write16(0x04004802, 1);
    t.Expect((status() & 0xA0) == 0xA0, "physical SD insertion and write-protect switches remain visible when NAND is selected");
    command(0); command(1, 0x40000000); command(3, 0x20000); command(7, 0x20000);
    command(24, 1); for (unsigned i = 0; i < 128; ++i) cpu.Write32(0x0400490C, 0xFACEB00C);
    command(17, 1); t.Expect(cpu.Read32(0x0400490C) == 0xFACEB00C, "port1 NAND write/read remains functional after SD initialization");
    command(12); cpu.Write16(0x04004802, 0);
    t.Expect((command(13) & 0x1F00) == 0x900, "SD state survives independent NAND reset and RCA assignment");
    command(17, 1); t.Expect(cpu.Read32(0x0400490C) == 0, "NAND writes do not alter external SD"); command(12);
    command(17, 10000); t.Expect(cpu.Read32(0x0400490C) == first, "SD contents survive NAND commands"); command(12);
    cpu.Write16(0x04004802, 1); command(17, 1);
    t.Expect(cpu.Read32(0x0400490C) == 0xFACEB00C, "SD reads do not change NAND overlay"); command(12);
    cpu.Write16(0x04004802, 0); command(25, 10010);
    for (unsigned i = 0; i < 4; ++i) cpu.Write32(0x0400490C, 0x7351A6C2);
    cpu.Write16(0x04004802, 1);
    for (unsigned i = 4; i < 256; ++i) cpu.Write32(0x0400490C, 0x7351A6C2);
    t.Expect((command(13) & 0x1F00) == 0x900 && bus.dsi_sd()->ReadSectors(10011, 1, data.data()) &&
        data[0] == 0xC2 && data[511] == 0x73, "active SD multi-block write keeps its destination and card state when the port mux changes");
    cpu.Write16(0x04004802, 0);
    t.Expect(bus.ConfigureDsiSd(false, {}, error) && (status() & 0xA8) == 8, "disabling SD clears inserted/writable physical status");
    command(8, 0x1AA); t.Expect(status() & (1u << 22), "disabled SD returns response timeout");
    t.Expect(bus.ConfigureDsiSd(true, {}, error) && (status() & 0xB0) == 0xB0, "empty path recreates built-in card");
}

void TestOldSdState(TestContext& t) {
    DsiSdMmc controller; DsiSdCard sd; controller.AttachSd(&sd); controller.Reset();
    const auto path = MakeTempRoot() / "dsi" / "sd-old-nand.bin";
    WriteFile(path, std::vector<uint8_t>(512, 0)); DsiNand nand; std::string open_error;
    nand.Open(path, open_error); controller.AttachNand(&nand); controller.PrepareDirectBoot();
    auto sync = [&](core::StateStream& stream) { controller.SyncState(stream); };
    std::vector<uint8_t> old; core::StateStream::Save(sync, old);
    // Version 17 ended the controller section at sectors_read_, with no external-port fields.
    old.erase(old.end() - 21, old.end() - 8); WriteLe32(old, 4, 17);
    uint64_t checksum = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < old.size() - 8; ++i) checksum = (checksum ^ old[i]) * 0x100000001B3ull;
    for (unsigned i = 0; i < 8; ++i) old[old.size() - 8 + i] = static_cast<uint8_t>(checksum >> (8 * i));
    std::string error;
    t.Expect(core::StateStream::Load(sync, old, error), "version17 controller state loads with default external-port protocol state");
    controller.WriteWord(4, 0, ~0u, nullptr); controller.WriteWord(0, 13, 0xFFFF, &nand);
    t.Expect((controller.ReadWord(0xC, ~0u) & 0x1F00) == 0x900, "older state retains selected eMMC transfer state");
    controller.WriteWord(0, 0, 0xFFFF0000, nullptr); // select SD using the upper halfword of SD_PORT_SEL
    controller.WriteWord(4, 0x1AA, ~0u, nullptr); controller.WriteWord(0, 8, 0xFFFF, nullptr);
    t.Expect(controller.ReadWord(0xC, ~0u) == 0x1AA, "external SD initializes after loading an older controller state");
}

void TestSdImage(TestContext& t) {
    const auto path = MakeTempRoot() / "dsi" / "sd-image.img";
    std::vector<uint8_t> image(1024 * 1024, 0x37); WriteFile(path, image);
    DsiSdCard sd; std::string error; DsiSdCard::Sector b{};
    t.Expect(sd.Open(path, error) && sd.sector_count() == 2048 && sd.ReadSectors(3, 1, b.data()) && b[0] == 0x37,
        "custom SD image opens read-only with exact capacity");
    b.fill(0x95); sd.WriteSectors(3, 1, b.data());
    auto writer = core::StateStream::Writer(); sd.SyncState(writer);
    b.fill(0); sd.WriteSectors(3, 1, b.data());
    auto reader = core::StateStream::Reader(writer.data()); sd.SyncState(reader);
    t.Expect(reader.ok() && sd.ReadSectors(3, 1, b.data()) && b[0] == 0x95, "custom SD overlay survives state round trip");
    t.Expect(!sd.ReadSectors(2047, 2, b.data()) && !sd.WriteSectors(0xFFFFFFFF, 2, b.data()), "SD backend rejects overflowing ranges");
    sd.Close();
    std::ifstream in(path, std::ios::binary); const std::vector<uint8_t> after{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    t.Expect(after == image, "custom SD backing image remains byte-for-byte unchanged"); in.close();
    image[800000] ^= 1; WriteFile(path, image); sd.Open(path, error);
    auto mismatch = core::StateStream::Reader(writer.data()); sd.SyncState(mismatch);
    t.Expect(!mismatch.ok(), "state refuses a different base image even with matching size and first sector");
    sd.Close(); WriteFile(path, {1, 2, 3});
    t.Expect(!sd.Open(path, error) && !error.empty() && sd.sector_count() == 0, "SD rejects image sizes not representable by SDHC CSD");
}

void TestSdWriteBack(TestContext& t) {
    const auto path = MakeTempRoot() / "dsi" / "sd-write-back.img";
    const auto on_disk = [&] {
        std::ifstream in(path, std::ios::binary);
        return std::vector<uint8_t>{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    };
    std::filesystem::remove(path);
    const std::vector<uint8_t> image(1024 * 1024, 0x37);
    WriteFile(path, image);
    std::string error;
    DsiSdCard::Sector b{};
    const auto filled = [](uint8_t value) { DsiSdCard::Sector s; s.fill(value); return s; };
    {
        DsiSdCard off;
        t.Expect(off.Open(path, error) && off.WriteSectors(3, 1, filled(0x95).data()) && off.dirty_sectors() == 0 && off.Flush(error) &&
            off.ReadSectors(3, 1, b.data()) && b == filled(0x95), "without write-back a write is seen by the game only");
    }
    t.Expect(on_disk() == image, "and the image is untouched");

    DsiSdCard sd;
    t.Expect(sd.Open(path, error, true) && sd.WriteSectors(3, 1, filled(0x11).data()) && sd.WriteSectors(2047, 1, filled(0x22).data()) &&
        sd.WriteSectors(9, 1, filled(0x37).data()) && sd.dirty_sectors() == 3, "write-back notes the changed sectors");
    t.Expect(on_disk() == image, "nothing is written before the flush");
    auto early = core::StateStream::Writer(); sd.SyncState(early); // 3 and 2047 changed, 5 not yet
    sd.WriteSectors(5, 1, filled(0x33).data());
    t.Expect(sd.Flush(error) && sd.dirty_sectors() == 0, "the flush succeeds: " + error);
    auto expected = image;
    std::fill_n(expected.begin() + 3 * 512, 512, uint8_t{0x11});
    std::fill_n(expected.begin() + 5 * 512, 512, uint8_t{0x33});
    std::fill_n(expected.begin() + 2047 * 512, 512, uint8_t{0x22});
    t.Expect(on_disk() == expected, "the image has exactly the changed sectors, and its size");
    {
        DsiSdCard fresh;
        t.Expect(fresh.Open(path, error) && fresh.ReadSectors(3, 1, b.data()) && b == filled(0x11) &&
            fresh.ReadSectors(2047, 1, b.data()) && b == filled(0x22), "a new card reads them back");
    }
    // A state from before the flush brings the old contents back, first to the game and then to the image.
    auto reader = core::StateStream::Reader(early.data()); sd.SyncState(reader);
    t.Expect(reader.ok() && sd.ReadSectors(5, 1, b.data()) && b == filled(0x37) && sd.ReadSectors(3, 1, b.data()) && b == filled(0x11),
        "a state made before the flush still loads as it was");
    std::fill_n(expected.begin() + 5 * 512, 512, uint8_t{0x37});
    t.Expect(sd.Flush(error) && on_disk() == expected, "and the next flush follows it");

    using std::filesystem::perms;
    const auto all_write = perms::owner_write | perms::group_write | perms::others_write; // on Windows only all three make a file read-only
    sd.WriteSectors(7, 1, filled(0x44).data());
    std::filesystem::permissions(path, all_write, std::filesystem::perm_options::remove);
    t.Expect(!sd.Flush(error) && !error.empty() && sd.dirty_sectors() == 1, "a read-only image is an error and keeps the changes");
    std::filesystem::permissions(path, all_write, std::filesystem::perm_options::add);
    error.clear();
    t.Expect(sd.Flush(error) && on_disk()[7 * 512] == 0x44, "which the next try writes");
    sd.WriteSectors(8, 1, filled(0x55).data());
    WriteFile(path, {1, 2, 3});
    t.Expect(!sd.Flush(error) && on_disk().size() == 3, "a file that is no longer the card is left alone");
    sd.Close();
    std::filesystem::remove(path);
    t.Expect(sd.Flush(error), "a closed card has nothing to write");
}

void TestSdMmc(TestContext& t) {
    const auto path = MakeTempRoot() / "dsi" / "mmc.bin";
    std::vector<uint8_t> file(8 * 512 + 64);
    for (unsigned j = 0; j < 4096; ++j) file[j] = static_cast<uint8_t>(j / 512 + j);
    std::copy_n("DSi eMMC CID/CPU", 16, file.begin() + 4096);
    const auto cid = Hex<16>("01aabbccddeeff112233445566778899");
    std::copy(cid.begin(), cid.end(), file.begin() + 4112);
    const auto console = Hex<8>("1122334455667708");
    std::copy(console.begin(), console.end(), file.begin() + 4128);
    WriteFile(path, file);
    MemoryBus bus(ConsoleModel::Dsi); auto& cpu = bus.arm7(); std::string error;
    t.Expect(bus.LoadDsiNand(path, error), "TMIO attaches synthetic read-only eMMC");
    auto command = [&](unsigned cmd, uint32_t arg = 0) {
        cpu.Write32(0x0400481C, 0); cpu.Write32(0x04004804, arg); cpu.Write16(0x04004800, static_cast<uint16_t>(cmd));
        return cpu.Read32(0x0400480C);
    };
    command(1);
    t.Expect(cpu.Read32(0x0400480C) & (1u << 22), "SD port0 rejects MMC CMD1");
    cpu.Write16(0x04004802, 0x401); cpu.Write32(0x04004820, 0);
    command(0);
    command(0x408, 0x1AA);
    t.Expect((cpu.Read32(0x0400481C) & (1u << 22)) && !(cpu.Read32(0x0400481C) & (1u << 24)),
        "MMC rejects manual SD CMD8 probe without starting a spurious data transfer");
    t.Expect(command(55) & (1u << 22), "MMC rejects the SD APP_CMD prefix instead of pretending to be SD");
    t.Expect(command(1) & 0x80000000, "MMC OCR reports ready");
    command(2);
    bool matches = true;
    for (unsigned j = 0; j < 15; ++j) matches &= cpu.Read8(0x0400480C + j) == cid[j];
    t.Expect(matches && cpu.Read8(0x0400481B) == 0, "TMIO preserves footer CID's existing 120-bit CRC-omitted representation");
    command(3, 0x10000); command(7, 0x10000); command(8);
    std::array<uint8_t, 512> ext{};
    for (unsigned j = 0; j < 256; ++j) {
        const uint16_t v = cpu.Read16(0x04004830); ext[j * 2] = static_cast<uint8_t>(v); ext[j * 2 + 1] = static_cast<uint8_t>(v >> 8);
    }
    t.Expect(ext[192] == 3 && ext[212] == 8 && (cpu.Read32(0x0400481C) & 4), "MMC EXT_CSD advertises revision and real sector count");
    t.Expect(cpu.Read32(0x0400021C) & (1u << 8), "TMIO command/data completion raises IF2 bit8");
    cpu.Write32(0x0400021C, 1u << 8);
    cpu.Read32(0x0400481C);
    t.Expect(!(cpu.Read32(0x0400021C) & (1u << 8)), "TMIO IF2 is edge triggered after acknowledgement");
    cpu.Write16(0x04004808, 0x100); cpu.Write16(0x0400480A, 2);
    command(18, 512);
    matches = true;
    for (unsigned j = 0; j < 512; ++j) {
        const uint16_t v = cpu.Read16(0x04004830);
        matches &= static_cast<uint8_t>(v) == file[512 + j * 2] && static_cast<uint8_t>(v >> 8) == file[513 + j * 2];
    }
    t.Expect(matches && (cpu.Read32(0x0400481C) & 4), "CMD18 multi-sector read through DATA16 with auto stop");
    cpu.Write16(0x040048D8, 2); cpu.Write16(0x04004900, 2);
    cpu.Write16(0x04004908, 2); cpu.Write16(0x04004904, 512);
    const uint32_t channel = 0x04004104;
    cpu.Write32(channel, 0x0400490C); cpu.Write32(channel + 4, 0x02010000);
    cpu.Write32(channel + 8, 256); cpu.Write32(channel + 12, 128);
    cpu.Write32(channel + 24, 0x88004000);
    command(18, 1024);
    matches = true;
    for (unsigned j = 0; j < 1024; ++j) matches &= cpu.Read8(0x02010000 + j) == file[1024 + j];
    t.Expect(matches && !(cpu.Read32(channel + 24) >> 31) && cpu.Read16(0x04004908) == 1,
        "CMD18 DATA32 drives SD NDMA mode8 through two logical blocks");
    command(25, 2048);
    for (unsigned j = 0; j < 256; ++j) cpu.Write32(0x0400490C, 0xBADC0FFE);
    DsiNand::Sector sector{};
    t.Expect(bus.dsi_nand()->ReadSectors(4, 1, sector.data()) && sector[0] == 0xFE && sector[511] == 0xBA &&
        bus.dsi_nand()->ReadSectors(5, 1, sector.data()) && sector[0] == 0xFE, "CMD25 multi-block writes enter volatile NAND overlay");
    // System Settings arms the channel before the command, also right after a write.
    cpu.Write32(channel + 24, 0x88004000);
    t.Expect((cpu.Read32(channel + 24) >> 31) != 0u, "the FIFO left empty by a write does not feed a waiting SD read NDMA");
    command(18, 0);
    matches = true;
    for (unsigned j = 0; j < 1024; ++j) matches &= cpu.Read8(0x02010000 + j) == file[j];
    t.Expect(matches && !(cpu.Read32(channel + 24) >> 31), "that NDMA takes both sectors of the next CMD18");
    // For a write, the CPU supplies block 0 after arming, and the NDMA only the others.
    for (unsigned j = 0; j < 128; ++j) cpu.Write32(0x02012000 + j * 4, 0x22222222);
    command(25, 2048);
    for (unsigned j = 0; j < 256; ++j) cpu.Write32(0x0400490C, 0xBADC0FFE);
    cpu.Write16(0x04004900, 0x402);
    cpu.Write32(channel, 0x02012000); cpu.Write32(channel + 4, 0x0400490C);
    cpu.Write32(channel + 8, 128); cpu.Write32(channel + 24, 0x88000800);
    t.Expect((cpu.Read32(channel + 24) >> 31) != 0u, "SD write NDMA waits for the command");
    for (unsigned j = 0; j < 128; ++j) cpu.Write32(0x0400490C, 0x11111111);
    command(25, 1024);
    DsiNand::Sector second{};
    t.Expect(bus.dsi_nand()->ReadSectors(2, 1, sector.data()) && bus.dsi_nand()->ReadSectors(3, 1, second.data()) &&
        sector[0] == 0x11 && sector[511] == 0x11 && second[0] == 0x22 && second[511] == 0x22 &&
        (cpu.Read32(0x0400481C) & 4) && !(cpu.Read32(channel + 24) >> 31),
        "CMD25 takes block 0 from the CPU and block 1 from the NDMA, and ends");
    std::ifstream input(path, std::ios::binary);
    const std::vector<uint8_t> after{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    t.Expect(after == file, "CMD25 never changes base NAND bytes");
    t.Expect(cpu.Read32(0x04004D00) == 0x44332211 && cpu.Read32(0x04004D04) == 0x08776655 && cpu.Read32(0x04004D08) == 0,
        "read-only ConsoleID comes directly from NAND identity");
    cpu.Write32(0x04004D00, 0);
    t.Expect(cpu.Read32(0x04004D00) == 0x44332211, "ConsoleID ignores writes");
    for (unsigned j = 0; j < 128; ++j) cpu.Write32(0x0400490C, 0x12345678);
    command(24, 3072);
    t.Expect(bus.dsi_nand()->ReadSectors(6, 1, sector.data()) && sector[0] == 0x78 && sector[511] == 0x12 &&
        (cpu.Read32(0x0400481C) & 4), "CMD24 accepts a DATA32 block prefilled before the command");
    command(18, 0); cpu.Read32(0x0400490C);
    auto writer = core::StateStream::Writer(); bus.SyncState(writer);
    cpu.Read32(0x0400490C);
    sector.fill(0); bus.dsi_nand()->WriteSectors(4, 1, sector.data());
    auto reader = core::StateStream::Reader(writer.data()); bus.SyncState(reader);
    t.Expect(reader.ok() && reader.at_end() && cpu.Read32(0x0400490C) == 0x07060504 &&
        bus.dsi_nand()->ReadSectors(4, 1, sector.data()) && sector[0] == 0xFE, "DSi state restores active TMIO FIFO position and NAND overlay");
    command(12);
    cpu.Write32(0x04004820, 0x8B7F031D);
    cpu.Write16(0x04004900, 2);
    command(17, 0);
    cpu.Write32(0x0400021C, 1u << 8);
    cpu.Write16(0x04004900, 0x802);
    t.Expect(!(cpu.Read32(0x0400021C) & (1u << 8)), "enabling pending DATA32 ready IRQ does not generate a new edge");
    for (unsigned j = 0; j < 128; ++j) cpu.Read32(0x0400490C);
    command(17, 0);
    t.Expect(cpu.Read32(0x0400021C) & (1u << 8), "new DATA32 block ready edge raises IF2 even while status IRQs are masked");
    cpu.Write16(0x04004000, 0x400);
    t.Expect(cpu.Read32(0x04004D00) == 0 && cpu.Read32(0x04004D04) == 0, "SCFG_ROM bit10 disables ConsoleID reads");
}

void TestSdAesStreaming(TestContext& t) {
    const auto path = MakeTempRoot() / "dsi" / "stream.bin";
    std::vector<uint8_t> plain(3 * 512), encrypted(plain.size());
    for (unsigned i = 0; i < plain.size(); ++i) plain[i] = static_cast<uint8_t>(i * 17 + i / 19);
    DsiCrypto::CryptCtrDsi({}, {}, plain.data(), encrypted.data(), plain.size());
    WriteFile(path, encrypted);
    for (unsigned in = 0; in < 4; ++in) for (unsigned out = 0; out < 4; ++out) {
        MemoryBus bus(ConsoleModel::Dsi); auto& cpu = bus.arm7(); std::string error;
        t.Expect(bus.LoadDsiNand(path, error), "streaming test attaches synthetic encrypted NAND");
        cpu.Write16(0x04004802, 1);
        cpu.Write16(0x040048D8, 2); cpu.Write16(0x04004900, 0x802);
        cpu.Write16(0x04004808, 0x100); cpu.Write16(0x0400480A, 3);
        cpu.Write16(0x04004904, 512); cpu.Write16(0x04004908, 3);
        cpu.Write16(0x04004800, 18); // FIFO ready before NDMA is armed.
        cpu.Write32(0x0400021C, 1u << 8);
        WriteAesBlock(cpu, 0x04004440, {}); WriteAesBlock(cpu, 0x04004420, {});
        cpu.Write32(0x04004404, 96u << 16);
        cpu.Write32(0x04004400, 0xE1000000 | (in << 12) | (out << 14));
        const uint32_t input = 0x04004120, output = 0x0400413C;
        cpu.Write32(input, 0x0400490C); cpu.Write32(input + 4, 0x04004408);
        cpu.Write32(input + 8, 384); cpu.Write32(input + 12, 16 - in * 4);
        // Exercise both the SD and AES input request paths and split CNT writes.
        cpu.Write16(input + 24, 0x4810); // Reserved low bits read back zero.
        t.Expect(cpu.Read32(input + 24) == 0x4800, "NDMA CNT low halfword masks reserved bits without enabling");
        cpu.Write16(input + 26, (in & 1) ? 0xCA00 : 0xC800);
        t.Expect(cpu.Read32(input + 24) >> 31, "late input NDMA starts then waits on AES backpressure");
        const auto levels = cpu.Read32(0x04004400);
        t.Expect((levels & 0x3E0) == 0x200 && (levels & 31) <= 16 && (levels & 31) >= 4,
            "AES backpressure holds a full output FIFO and bounded input without dropping SD data");
        cpu.Write32(output, 0x0400440C); cpu.Write32(output + 4, 0x02020000);
        cpu.Write32(output + 8, 384); cpu.Write32(output + 12, (out + 1) * 4);
        cpu.Write32(output + 24, 0xCB004000); // Output already ready before enable.
        bool matches = true;
        for (unsigned j = 0; j < plain.size(); ++j) matches &= cpu.Read8(0x02020000 + j) == plain[j];
        t.Expect(matches, "SD to AES to RAM streams three complete sectors at every DMA threshold");
        t.Expect(!(cpu.Read32(input + 24) >> 31) && !(cpu.Read32(output + 24) >> 31) &&
            !(cpu.Read32(0x04004400) & 0x800003FF) && (cpu.Read32(0x0400481C) & 4),
            "streaming drains both FIFOs and completes AES, SD, and both NDMA channels");
        t.Expect(bus.io().dsi_sectors_read() == 3 && bus.io().dsi_aes_operations() == 1 &&
            (bus.io().iflags(1) & 0x60000000) == 0x60000000 && (cpu.Read32(0x0400021C) & (1u << 12)),
            "streaming counts real sector reads and delivers transfer completion IRQs");
    }
}

void TestPeripheralState(TestContext& t) {
    MemoryBus bus(ConsoleModel::Dsi); auto& cpu = bus.arm7();
    const auto key = Hex<16>("2b7e151628aed2a6abf7158809cf4f3c");
    const auto iv = Hex<16>("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
    WriteAesBlock(cpu, 0x04004440, key); WriteAesBlock(cpu, 0x04004420, iv);
    cpu.Write32(0x04004404, 1u << 16); cpu.Write32(0x04004400, 0xA1000000);
    cpu.Write32(0x04004408, 0x7393172A); cpu.Write32(0x04004408, 0xE93D7E11);
    I2cSend(cpu, 0x4A, 0x82); I2cSend(cpu, 0x70, 0x80);
    auto writer = core::StateStream::Writer(); bus.SyncState(writer);
    bus.ResetMemory();
    auto reader = core::StateStream::Reader(writer.data()); bus.SyncState(reader);
    cpu.Write32(0x04004408, 0x2E409F96); cpu.Write32(0x04004408, 0x6BC1BEE2);
    const auto expected = Hex<16>("874d6191b620e3261bef6864990db6ce");
    t.Expect(reader.ok() && reader.at_end() && ReadAesBlock(cpu) == expected, "DSi save state resumes partial AES FIFO with applied key and CTR");
    I2cSend(cpu, 1, 0x81);
    t.Expect(BptwlRead(cpu, 0x70) == 1, "DSi state restores I2C index phase for an in-flight transaction");
}

void TestCoreDsiBoot(TestContext& t) {
    const auto root = MakeTempRoot() / "dsi" / "boot";
    std::vector<uint8_t> bios(65536, 0), firmware(131072, 0), nand(512, 0);
    // Original synthetic ARM reset program: increment R0 once and loop forever.
    WriteLe32(bios, 0, 0xE2800001); WriteLe32(bios, 4, 0xEAFFFFFE);
    WriteFile(root / "bios7.bin", bios); WriteFile(root / "bios9.bin", bios);
    WriteFile(root / "firmware.bin", firmware); WriteFile(root / "nand.bin", nand);
    auto machine = std::make_unique<Core>(ConsoleModel::Dsi);
    machine->set_firmware_save_in_memory(true); machine->set_save_in_memory(true);
    std::string error;
    t.Expect(machine->Configure(root / "bios7.bin", root / "bios9.bin", root / "firmware.bin", core::DsBootMode::Auto, false, error) &&
        machine->LoadDsiNand(root / "nand.bin", error) && machine->Initialize(error), "DSi Core boots supplied system files even in Auto mode");
    t.Expect(machine->arm9().r[15] == 0xFFFF0000 && machine->arm7().r[15] == 0, "DSi Core starts both CPUs at their real BIOS reset vectors");
    t.Expect(machine->RunFrame(error) && machine->arm9().r[0] == 1 && machine->arm7().r[0] == 1 &&
        machine->arm9().r[15] == 0xFFFF0004 && machine->arm7().r[15] == 4, "DSi firmware boot activates both CPU interpreters");
    std::vector<uint8_t> state;
    t.Expect(machine->SaveState(state, error) && machine->Reset(error) && machine->LoadState(state, error) &&
        machine->arm9().r[15] == 0xFFFF0004, "whole DSi Core save-state round trip");
    t.Expect(!std::filesystem::exists(root / "firmware.sav") && !std::filesystem::exists(root / "firmware.rtc"), "in-memory firmware boot creates no sidecars");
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
    const uint32_t ext7 = a7.Read32(0x04004008u);
    a7.Write32(0x04004008u, (ext7 & ~0xC000u) | 0xC000u);
    t.Expect((a7.Read32(0x04004008u) & 0xC000u) == 0x8000u &&
        (a9.Read32(0x04004008u) & 0xC000u) == 0x8000u,
        "SCFG_EXT7 RAM limit bits are read-only mirrors of SCFG_EXT9");
    a9.Write32(0x02000100u, 0x11223344u);
    a9.Write32(0x02400100u, 0x55667788u);
    t.Expect(a7.Read32(0x02000100u) == 0x11223344u && a7.Read32(0x02400100u) == 0x55667788u, "DSi has independent RAM above 4 MiB on both CPUs");
    t.Expect(a9.Read32(0x0C400100u) == 0x55667788u && bus.DebugPeek(false, 0x0D400100u) == bus.DebugPeek(true, 0x02400100u), "16 MiB RAM aliases agree in pointer paths");
    a9.Write32(0x04004008u, ext & ~0xC000u);
    t.Expect(a9.Read32(0x02400100u) == 0x11223344u && a7.Read32(0x02C00100u) == 0x11223344u, "SCFG_EXT switches both CPUs to 4 MiB mirrors");
    t.Expect((a7.Read32(0x04004008u) & 0xC000u) == 0u &&
        bus.DebugPeek(false, 0x02C00100u) == bus.DebugPeek(true, 0x02000100u) &&
        a7.fast_memory()->read_pages[0x02C00000u >> 14] == a9.fast_memory()->read_pages[0x02000000u >> 14],
        "shared RAM limit updates ARM7 register reads, debug pointers and fast pages together");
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

void TestMainRamPriority(TestContext& t) {
    const auto path = MakeTempRoot() / "dsi" / "ram-priority.nds";
    WriteFile(path, BuildDualCpuNdsRom({0xEAFFFFFEu}, {0xEAFFFFFEu}));
    auto machine = std::make_unique<Core>(ConsoleModel::Dsi);
    if (!BootSyntheticDs(t, *machine, path)) return;
    auto& bus = const_cast<MemoryBus&>(machine->memory());
    bus.ResetMemory();
    auto& a9 = bus.arm9();
    auto& a7 = bus.arm7();
    a9.Write32(0x04004008u, 0x83078000u);
    a9.Write16(0x04000204u, 0x8000u); // ARM7 has main-RAM priority
    const std::array<uint32_t, 4> code9{0xE5801000u, 0xE3A02001u, 0xE5832000u, 0xEAFFFFFEu};
    const std::array<uint32_t, 6> code7{0xE8A003FCu, 0xE1500001u, 0x1AFFFFFCu, 0xE3A02001u, 0xE58A2000u, 0xEAFFFFFEu};
    for (size_t i = 0; i < code9.size(); ++i) a9.Write32(0x02010000u + static_cast<uint32_t>(i) * 4u, code9[i]);
    for (size_t i = 0; i < code7.size(); ++i) a7.Write32(0x03800000u + static_cast<uint32_t>(i) * 4u, code7[i]);
    auto& state9 = const_cast<arm::CpuState&>(machine->arm9());
    auto& state7 = const_cast<arm::CpuState&>(machine->arm7());
    state9.r[15] = 0x02010000u; state9.r[0] = 0x04004008u; state9.r[1] = 0x03000000u; state9.r[3] = 0x022A0000u;
    state7.r[15] = 0x03800000u; state7.r[0] = 0x026C0000u; state7.r[1] = 0x027FF000u; state7.r[10] = 0x022B0000u;
    for (unsigned r = 2; r <= 9; ++r) state7.r[r] = 0u;
    a9.Write32(0x022C0000u, 0x11223344u);
    std::string error;
    t.Expect(machine->RunFrame(error) && a9.Read32(0x022A0000u) == 0u,
        "priority ARM7 RAM bursts hold uncached ARM9 fetches before a size change");
    for (unsigned frame = 0; frame < 4u; ++frame) t.Expect(machine->RunFrame(error), "concurrent RAM cleanup runs");
    t.Expect(a9.Read32(0x022A0000u) == 1u && a7.Read32(0x022B0000u) == 1u &&
        a7.Read32(0x022C0000u) == 0x11223344u && (a7.Read32(0x04004008u) & 0xC000u) == 0u,
        "ARM9 switches shared RAM size after ARM7 cleanup without wiping the NTR binary");
}

void TestNtrProgressiveFastSet(TestContext& t) {
    const auto path = MakeTempRoot() / "dsi" / "ntr-fastset.nds";
    WriteFile(path, BuildDualCpuNdsRom({0xEAFFFFFEu}, {
        0xEF0C0000u, // CpuFastSet, with the registers supplied below
        0xE5804004u, // save nonvolatile results before an IRQ can use scratch registers
        0xE580C008u,
        0xE10FB000u, // mrs r11,cpsr
        0xE580B00Cu,
        0xE3A0A001u, // done marker in r10
        0xEAFFFFFEu,
    }));
    auto machine = std::make_unique<Core>(ConsoleModel::Dsi);
    if (!BootSyntheticDs(t, *machine, path)) return;
    auto& bus = const_cast<MemoryBus&>(machine->memory());
    auto& state = const_cast<arm::CpuState&>(machine->arm7());
    constexpr uint32_t dest = 0x02100000u, bytes = 0x80000u;
    for (uint32_t at = dest; at < dest + bytes; at += 4u) bus.arm7().Write32(at, 0xDEADBEEFu);
    bus.arm7().Write32(0x03800000u, 0x12345678u);
    state.r[0] = 0x03800000u;
    state.r[1] = dest;
    state.r[2] = 0x01000000u | (bytes / 4u);
    state.r[4] = 0x44556677u;
    state.r[10] = 0u;
    state.r[12] = 0xAABBCCDDu;
    // Original VBlank handler: acknowledge, perform a nested WaitByLoop SWI,
    // and return through the replacement BIOS IRQ dispatcher.
    const std::array<uint32_t, 11> handler{
        0xE3A00301u, 0xE3A01001u, 0xE5801214u,
        0xE3A00001u, 0xEF030000u, 0xE59F000Cu, 0xE5901000u,
        0xE2811001u, 0xE5801000u, 0xE12FFF1Eu, 0x03800200u,
    };
    for (size_t i = 0; i < handler.size(); ++i) bus.arm7().Write32(0x03800100u + static_cast<uint32_t>(i) * 4u, handler[i]);
    bus.arm7().Write32(0x0380FFFCu, 0x03800100u);
    bus.arm7().Write16(0x04000004u, 8u);
    bus.arm7().Write32(0x04000210u, 1u);
    bus.arm7().Write32(0x04000208u, 1u);
    state.cpsr &= ~0x80u;
    const uint32_t cpsr = state.cpsr;
    std::string error;
    t.Expect(machine->RunFrame(error) && bus.arm7().Read32(dest) == 0x12345678u &&
        bus.arm7().Read32(dest + bytes - 4u) == 0xDEADBEEFu,
        "large NTR CpuFastSet fills progressively across frames");
    std::vector<uint8_t> saved;
    t.Expect(machine->SaveState(saved, error), "in-flight BIOS copy can be saved");
    for (unsigned frame = 0; frame < 8u && state.r[10] != 1u; ++frame) t.Expect(machine->RunFrame(error), "progressive fill runs");
    t.Expect(state.r[10] == 1u && bus.arm7().Read32(dest + bytes - 4u) == 0x12345678u && bus.arm7().Read32(0x03800200u) != 0u,
        "CpuFastSet completes while VBlank handlers make nested SWIs");
    t.Expect(bus.arm7().Read32(0x03800004u) == 0x44556677u, "progressive BIOS copy preserves r4");
    t.Expect(bus.arm7().Read32(0x03800008u) == 0xAABBCCDDu, "progressive BIOS copy preserves r12");
    t.Expect(bus.arm7().Read32(0x0380000Cu) == cpsr,
        "progressive BIOS copy restores CPSR: " + std::to_string(bus.arm7().Read32(0x0380000Cu)) + " expected " + std::to_string(cpsr));
    t.Expect(machine->LoadState(saved, error), "in-flight BIOS copy restores");
    for (unsigned frame = 0; frame < 8u && state.r[10] != 1u; ++frame) t.Expect(machine->RunFrame(error), "restored fill runs");
    t.Expect(state.r[10] == 1u && bus.arm7().Read32(dest + bytes - 4u) == 0x12345678u,
        "restored BIOS copy resumes its exact remaining transfer");

    auto copy = std::make_unique<Core>(ConsoleModel::Dsi);
    if (!BootSyntheticDs(t, *copy, path)) return;
    auto& copy_bus = const_cast<MemoryBus&>(copy->memory());
    auto& copy_state = const_cast<arm::CpuState&>(copy->arm7());
    for (uint32_t i = 0; i < 34u; ++i) {
        copy_bus.arm7().Write32(0x03800000u + i * 4u, 0x10203000u + i);
        copy_bus.arm7().Write32(dest + i * 4u, 0xEEEEEEEEu);
    }
    copy_state.r[0] = 0x03800000u; copy_state.r[1] = dest; copy_state.r[2] = 33u;
    t.Expect(copy->RunFrame(error), "block-and-tail CpuFastSet copy runs");
    bool exact = copy_bus.arm7().Read32(dest + 33u * 4u) == 0xEEEEEEEEu;
    for (uint32_t i = 0; i < 33u; ++i) exact = exact && copy_bus.arm7().Read32(dest + i * 4u) == 0x10203000u + i;
    t.Expect(exact, "CpuFastSet copies its exact word count across block and scalar paths");
    for (uint32_t source : {0x200u, 0xFFFFFFFCu}) {
        t.Expect(copy->LoadPrimaryRom(path, error), "copy guard fixture resets");
        copy_bus.arm7().Write32(dest, 0xABCDEF01u);
        copy_state.r[0] = source; copy_state.r[1] = dest; copy_state.r[2] = 33u;
        t.Expect(copy->RunFrame(error) && copy_bus.arm7().Read32(dest) == 0xABCDEF01u,
            "ARM7 CpuFastSet rejects BIOS and wrapping source ranges");
    }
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
            t.Expect(!(cpu.Read32(base + 24) & 0x80000000u) && (bus.io().iflags(cpu_index) & (1u << (28 + ch))), "NDMA immediate clears enable and requests channel IRQ");
            t.Expect(!(bus.io().iflags(cpu_index) & (1u << (8 + ch))), "NDMA does not signal the legacy DMA interrupt bit");
            cpu.Write32(0x04000214u, 1u << (28 + ch));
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
        t.Expect((cpu.Read32(base + 24) & 0x80000000u) && !(bus.io().iflags(cpu_index) & (1u << 28)), "partial NDMA total remains enabled without completion IRQ");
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

void TestHleStage1(TestContext& t) {
    const auto root = MakeTempRoot() / "dsi" / "stage1";
    std::vector<uint8_t> bios(0x10000), nand(0xC00 + 64), firmware(0x20000);
    WriteLe32(bios, 0, 0xEA001FFEu); // original reset branch to absent Stage-1
    for (unsigned cpu = 0; cpu < 2; ++cpu) {
        const unsigned at = 0x220 + cpu * 16, offset = 0x800 + cpu * 0x200;
        WriteLe32(nand, at, offset); WriteLe32(nand, at + 4, 8);
        WriteLe32(nand, at + 8, 0x037B8000); WriteLe32(nand, at + 12, 512);
        WriteLe32(nand, offset, 0xE3A00009u - cpu * 2); // MOV R0,9 / MOV R0,7
        WriteLe32(nand, offset + 4, 0xEAFFFFFEu);
    }
    const auto cid = Hex<16>("00112233445566778899aabbccddeeff");
    const auto id = Hex<8>("1122334455667708");
    const char magic[] = "DSi eMMC CID/CPU";
    std::copy_n(magic, 16, nand.begin() + 0xC00);
    std::copy(cid.begin(), cid.end(), nand.begin() + 0xC10);
    std::copy(id.begin(), id.end(), nand.begin() + 0xC20);
    WriteFile(root / "bios.bin", bios); WriteFile(root / "nand.bin", nand); WriteFile(root / "firmware.bin", firmware);
    auto machine = std::make_unique<Core>(ConsoleModel::Dsi);
    machine->set_firmware_save_in_memory(true); machine->set_save_in_memory(true);
    std::string error;
    const bool loaded = machine->Configure(root / "bios.bin", root / "bios.bin", root / "firmware.bin", core::DsBootMode::Auto, false, error) &&
        machine->LoadDsiNand(root / "nand.bin", error) && machine->Initialize(error);
    t.Expect(loaded, "blank Stage-1 BIOS uses plaintext diagnostic NAND loader: " + error);
    if (!loaded) return;
    auto& memory = const_cast<MemoryBus&>(machine->memory());
    t.Expect(machine->arm9().r[15] == 0x037B8000 && machine->arm7().r[15] == 0x037B8000, "HLE starts both Stage-2 entrypoints");
    t.Expect(memory.arm9().Read32(0x037B8000) != memory.arm7().Read32(0x037B8000), "same Stage-2 VA maps independent physical WRAM");
    t.Expect(memory.arm7().Read16(0x04004000) == 0x101 && memory.arm7().Read32(0) == 0xEA001FFEu &&
        memory.arm9().Read32(0xFFFF0000) == 0xEA001FFEu, "HLE locks only upper BIOS halves, preserving runtime vectors");
    auto& cpu = memory.arm7();
    WriteAesBlock(cpu, 0x04004420, {});
    cpu.Write32(0x04004404, 1u << 16);
    WriteAesBlock(cpu, 0x04004408, {}, true);
    cpu.Write32(0x04004400, 0xAD000000);
    const auto keys = DsiCrypto::DeriveNandKeys(id, cid);
    t.Expect(ReadAesBlock(cpu) == DsiCrypto::EncryptBlock(DsiCrypto::Reverse(keys.key), {}), "HLE preloads NAND normal key in AES slot3");
    t.Expect(machine->RunFrame(error) && machine->arm9().r[0] == 9 && machine->arm7().r[0] == 7,
        "both original Stage-2 routines execute without WRAM collision");
    t.Expect(memory.io().dsi_sectors_read() == 3, "HLE records header and both payload reads");
    // A retail-looking RSA block must never be interpreted as plaintext code.
    nand[0x300] = 1;
    WriteFile(root / "encrypted.bin", nand);
    t.Expect(machine->LoadDsiNand(root / "encrypted.bin", error) && !machine->Reset(error) && error.find("RSA/AES") != std::string::npos,
        "encrypted Stage-2 reports missing boot key material instead of executing ciphertext");
    WriteLe32(bios, 0x8000, 0xE3A00055u); WriteLe32(bios, 0x8004, 0xEAFFFFFEu);
    WriteFile(root / "full-bios.bin", bios);
    t.Expect(machine->Configure(root / "full-bios.bin", root / "full-bios.bin", root / "firmware.bin", core::DsBootMode::Auto, false, error) &&
        machine->Reset(error) && machine->arm9().r[15] == 0xFFFF0000 && machine->arm7().r[15] == 0 &&
        machine->RunFrame(error) && machine->arm9().r[0] == 0x55 && machine->arm7().r[0] == 0x55 && memory.io().dsi_sectors_read() == 0,
        "nonblank Stage-1 executes original BIOS reset path without HLE NAND reads");
}

void TestDsiBringupPorts(TestContext& t) {
    MemoryBus memory(ConsoleModel::Dsi);
    auto& cpu = memory.arm7();
    cpu.Write16(0x04000004, 0);
    memory.arm9().Write16(0x04000004, 0);
    t.Expect((cpu.Read16(0x04000004) & 0x40) && (memory.arm9().Read16(0x04000004) & 0x40),
        "DSi LCD initialization-ready bit is read-only and present on both CPUs");
    t.Expect(cpu.Read8(0x04004C00) == 0xD7, "GPIO reflects idle inputs with headphones absent");
    cpu.Write8(0x04004C01, 0x80); cpu.Write8(0x04004C00, 0);
    t.Expect(cpu.Read8(0x04004C00) == 0x57, "GPIO output-low drives sound enable low");
    cpu.Write8(0x04004C00, 0x80); cpu.Write8(0x04004C02, 0xFF); cpu.Write8(0x04004C03, 0xFF);
    cpu.Write16(0x04004C04, 0xFFFF);
    t.Expect(cpu.Read32(0x04004C00) == 0xF7F780D7u && cpu.Read16(0x04004C04) == 0x101, "GPIO byte lanes and reserved bits");
    cpu.Write8(0x04004C00, 0); cpu.Write8(0x04004C00, 0x80);
    t.Expect(cpu.Read32(0x0400021C) & 0x80, "enabled rising GPIO edge raises matching IF2 request");
    cpu.Write16(0x04004700, 0xA008); cpu.Write16(0x04004700, 0x8004);
    t.Expect(cpu.Read16(0x04004700) == 0xA004, "SNDEXCNT frequency stays fixed while microphone enabled");
    cpu.Write16(0x04004700, 0); cpu.Write16(0x04004700, 0x8008);
    t.Expect(cpu.Read16(0x04004700) == 0x8008 && cpu.Read16(0x04004600) == 0x100 && cpu.Read32(0x04004604) == 0,
        "SNDEXCNT frequency changes while disabled; idle microphone FIFO is empty");
    memory.arm9().Write16(0x04004200, 0x22);
    t.Expect(memory.arm9().Read16(0x04004200) == 0x22 && memory.arm9().Read32(0x04004204) == 0, "camera probe retains module control with no pixels");
    t.Expect(memory.arm9().Read16(0x0400430C) == 0x1D00, "stopped DSP has empty FIFO and no updated replies");
    cpu.Write16(0x04004A00, 5);
    t.Expect((cpu.Read32(0x04004A1C) & 1) != 0 && !(cpu.Read32(0x04004A1C) & (1u << 22)), "attached Atheros SDIO responds to reset");
    auto writer = core::StateStream::Writer(); memory.SyncState(writer);
    memory.ResetMemory(); auto reader = core::StateStream::Reader(writer.data()); memory.SyncState(reader);
    t.Expect(reader.ok() && reader.at_end() && cpu.Read16(0x04004700) == 0x8008 && cpu.Read8(0x04004C01) == 0x80,
        "DSi peripheral controls survive save/load");
    MemoryBus ds;
    t.Expect(!(ds.arm7().Read16(0x04000004) & 0x40) && !(ds.arm9().Read16(0x04000004) & 0x40),
        "DS retains reserved DISPSTAT bit6 as zero");
    t.Expect(ds.model() == ConsoleModel::Ds && ds.arm7().Read16(0x04004700) == 0, "new ports remain DSi-only");
}

void TestTwlDirectBoot(TestContext& t) {
    const auto root = MakeTempRoot() / "dsi" / "twl";
    std::vector<uint8_t> rom(0x3000);
    rom[0x12] = 2; rom[0x1C] = 7; rom[0x1AF] = 3;
    // Original ARM payloads branch into each separately loaded TWL extension.
    for (unsigned cpu = 0; cpu < 2; ++cpu) {
        const unsigned base = 0x20 + cpu * 16, ext = 0x1C0 + cpu * 16;
        const uint32_t addr = 0x02000000 + cpu * 0x100000;
        WriteLe32(rom, base, 0x1000 + cpu * 0x100);
        WriteLe32(rom, base + 4, addr); WriteLe32(rom, base + 8, addr); WriteLe32(rom, base + 12, 4);
        WriteLe32(rom, 0x1000 + cpu * 0x100, 0xEA00003Eu); // B loadaddr+100h
        WriteLe32(rom, ext, 0x2000 + cpu * 0x100);
        WriteLe32(rom, ext + 8, addr + 0x100); WriteLe32(rom, ext + 12, 8);
        WriteLe32(rom, 0x2000 + cpu * 0x100, 0xE3A00009u - cpu * 2);
        WriteLe32(rom, 0x2004 + cpu * 0x100, 0xEAFFFFFEu);
    }
    WriteLe32(rom, 0x180, 0x8D898581); WriteLe32(rom, 0x194, 0x00403000);
    WriteLe32(rom, 0x1A0, 0x00803040); WriteLe32(rom, 0x1AC, 0x0300000F);
    WriteLe32(rom, 0x230, 0x41424344); WriteLe32(rom, 0x234, 0x00030000);
    WriteLe32(rom, 0x220, 0x2000); WriteLe32(rom, 0x224, 8);
    DsiCrypto::Block key{};
    std::copy_n(rom.begin(), 16, key.begin());
    DsiCrypto::CryptCtrDsi(key, {}, rom.data() + 0x2000, rom.data() + 0x2000, 8);
    WriteFile(root / "test.nds", rom);
    nds::NdsCartridgeHeaderInfo header;
    std::string error;
    t.Expect(nds::InspectNdsCartridgeHeader(root / "test.nds", header, error) && header.arm9i_rom_offset == 0x2000 &&
        header.arm7i_load_address == 0x02100100 && header.mbk[0] == 0x8D898581 && header.arm7_mbk[0] == 0x00803040 &&
        header.title_id == 0x0003000041424344ull && header.dsi_flags == 7, "extended TWL header retains binary, MBK, flags and 64-bit title fields");
    auto machine = std::make_unique<Core>(ConsoleModel::Dsi);
    machine->set_save_in_memory(true); machine->set_firmware_save_in_memory(true);
    const bool loaded = machine->Configure(std::nullopt, std::nullopt, std::nullopt, core::DsBootMode::Auto, false, error) &&
        machine->LoadPrimaryRom(root / "test.nds", error) && machine->Initialize(error);
    t.Expect(loaded, "synthetic modcrypted TWL direct boot: " + error);
    if (!loaded) return;
    auto& memory = const_cast<MemoryBus&>(machine->memory());
    t.Expect(memory.arm9().Read32(0x02000100) == 0xE3A00009 && memory.arm7().Read32(0x02100100) == 0xE3A00007,
        "TWL loads and decrypts ARM9i while retaining plaintext ARM7i");
    t.Expect(memory.arm9().Read8(0x02FFE012) == 2 && memory.arm9().Read32(0x04004040) == header.mbk[0] &&
        memory.arm7().Read32(0x04004054) == header.arm7_mbk[0] && memory.io().arm9_fast_clock(), "TWL copies extended header and applies per-CPU MBK and fast clock");
    t.Expect(machine->RunFrame(error) && machine->arm9().r[0] == 9 && machine->arm7().r[0] == 7, "both TWL extension programs execute");
    // Truncation must not expose an implicit zero-filled extended header.
    rom.resize(512); WriteFile(root / "truncated.nds", rom);
    t.Expect(nds::InspectNdsCartridgeHeader(root / "truncated.nds", header, error) && !header.has_dsi_header &&
        !machine->LoadPrimaryRom(root / "truncated.nds", error), "short TWL images remain inspectable but cannot direct boot");
}

// Original, small executable shared by FAT16 and stripped-cartridge fixtures.
std::vector<uint8_t> M3bExecutable() {
    std::vector<uint8_t> rom(0x2400);
    rom[0x12] = 3; rom[0x1AF] = 3;
    for (unsigned cpu = 0; cpu < 2; ++cpu) {
        const uint32_t addr = 0x02010000 + cpu * 0x10000;
        const unsigned base = 0x20 + cpu * 16, ext = 0x1C0 + cpu * 16;
        WriteLe32(rom, base, 0x1000 + cpu * 0x200);
        WriteLe32(rom, base + 4, addr); WriteLe32(rom, base + 8, addr); WriteLe32(rom, base + 12, 8);
        WriteLe32(rom, 0x1000 + cpu * 0x200, 0xE3A00009u - cpu * 2);
        WriteLe32(rom, 0x1004 + cpu * 0x200, 0xEAFFFFFE);
        WriteLe32(rom, ext, 0x2000 + cpu * 0x200);
        WriteLe32(rom, ext + 8, addr + 0x100); WriteLe32(rom, ext + 12, 32);
        WriteLe32(rom, 0x2000 + cpu * 0x200, 0xEAFFFFFEu - cpu);
    }
    WriteLe32(rom, 0x230, 0x484E4145); WriteLe32(rom, 0x234, 0x00030017);
    return rom;
}

void TestStrippedTwl(TestContext& t) {
    const auto root = MakeTempRoot() / "dsi" / "m3b-fallback";
    // The supplied TWL BIOS must not service NTR exceptions after fallback.
    // This sentinel image cannot run either payload successfully as a BIOS.
    const auto bios = root / "twl-bios.bin";
    WriteFile(bios, std::vector<uint8_t>(0x10000, 0xFE));
    for (unsigned variant = 0; variant < 6; ++variant) {
        auto rom = M3bExecutable(); rom[0x12] = 2;
        if (variant < 2) std::fill(rom.begin() + 0x2000, rom.end(), variant ? 0xFF : 0);
        if (variant == 2) std::copy_n(rom.begin() + 0x2000, 32, rom.begin() + 0x2200);
        if (variant == 3) WriteLe32(rom, 0x1D0, 0xFFFFFF00);
        if (variant == 4) WriteLe32(rom, 0x1CC, 0);
        if (variant == 5) rom.resize(0x1400); // extension outside image
        const auto path = root / (std::to_string(variant) + ".nds");
        WriteFile(path, rom);
        auto machine = std::make_unique<Core>(ConsoleModel::Dsi);
        machine->set_save_in_memory(true); machine->set_firmware_save_in_memory(true);
        std::string error;
        const bool loaded = machine->Configure(bios, bios, {}, core::DsBootMode::Auto, false, error) && machine->LoadPrimaryRom(path, error);
        t.Expect(loaded, "stripped enhanced executable selects NTR: " + error);
        if (loaded) {
            auto& bus = const_cast<MemoryBus&>(machine->memory());
            t.Expect(!bus.HasBios7() && !bus.HasBios9() && (bus.ReadDsiMemoryControl(1, 0x04004000) & 0x303) == 0x303,
                "NTR BIOS selection uses existing replacement instead of the incompatible TWL dump");
            bus.arm9().Write32(0x02300000, 0x12345678);
            t.Expect(bus.arm7().Read32(0x02F00000) == 0x12345678 && !bus.io().arm9_fast_clock(), "fallback selects 4 MiB mirrors and NTR clock");
            t.Expect(machine->RunFrame(error) && machine->arm9().r[0] == 9 && machine->arm7().r[0] == 7, "both NTR payloads run after stripped TWL fallback");
        }
        machine.reset();
        rom[0x12] = 3; WriteFile(path, rom);
        auto only = std::make_unique<Core>(ConsoleModel::Dsi);
        only->set_save_in_memory(true); only->set_firmware_save_in_memory(true);
        t.Expect(only->Configure({}, {}, {}, core::DsBootMode::Auto, false, error) && !only->LoadPrimaryRom(path, error) &&
            error.find("stripped") != std::string::npos, "DSi-only stripped executable gives explicit error");
    }
}

void TestNandFat16Title(TestContext& t) {
    constexpr uint32_t partition = 32, total = 8192, fat = partition + 1, root = fat + 32, data = root + 2;
    auto app = M3bExecutable();
    WriteLe32(app, 0x1CC, 4);
    WriteLe32(app, 0x1D4, 0x03808000u); // ARM7 Device List destination
    WriteLe32(app, 0x2000, 0); // valid installed-title data; not cartridge dumper filler
    std::vector<uint8_t> plain((partition + total) * 512);
    plain[450] = 6; WriteLe32(plain, 454, partition); WriteLe32(plain, 458, total);
    plain[510] = 0x55; plain[511] = 0xAA;
    const size_t bpb = partition * 512;
    WriteLe16(plain, bpb + 11, 512); plain[bpb + 13] = 1;
    WriteLe16(plain, bpb + 14, 1); plain[bpb + 16] = 1; WriteLe16(plain, bpb + 17, 32);
    WriteLe16(plain, bpb + 19, total); WriteLe16(plain, bpb + 22, 32);
    plain[bpb + 510] = 0x55; plain[bpb + 511] = 0xAA;
    const auto cluster_pos = [&](unsigned cluster) { return size_t(data + cluster - 2) * 512; };
    const auto entry = [&](size_t at, const char* name, uint8_t attr, uint16_t cluster, uint32_t size = 0) {
        std::copy_n(name, 11, plain.begin() + at); plain[at + 11] = attr;
        WriteLe16(plain, at + 26, cluster); WriteLe32(plain, at + 28, size);
    };
    WriteLe16(plain, fat * 512, 0xFFF8); WriteLe16(plain, fat * 512 + 2, 0xFFFF);
    for (unsigned c = 2; c <= 8; ++c) WriteLe16(plain, fat * 512 + c * 2, 0xFFFF);
    entry(root * 512, "TITLE      ", 16, 2); entry(root * 512 + 32, "SYS        ", 16, 6);
    entry(cluster_pos(2), "00030017   ", 16, 3); entry(cluster_pos(3), "484E4145   ", 16, 4);
    entry(cluster_pos(4), "CONTENT    ", 16, 5);
    entry(cluster_pos(5), "TITLE   TMD", 0x20, 7, 0x22C);
    // TMD spans two clusters; boot index 3 selects the second record, not the first .app.
    WriteLe16(plain, fat * 512 + 7 * 2, 8);
    std::vector<uint8_t> tmd(0x22C);
    tmd[0x1DF] = 2; tmd[0x1E1] = 3; tmd[0x1E7] = 1;
    tmd[0x20B] = 0x42; tmd[0x20D] = 3;
    std::copy_n(tmd.begin(), 512, plain.begin() + cluster_pos(7));
    std::copy(tmd.begin() + 512, tmd.end(), plain.begin() + cluster_pos(8));
    entry(cluster_pos(5) + 32, "00000001APP", 0x20, 10, 1);
    entry(cluster_pos(5) + 64, "00000042APP", 0x20, 10, static_cast<uint32_t>(app.size()));
    // Fragmented chain exercises FAT traversal rather than contiguous host reads.
    for (unsigned i = 0; i < app.size() / 512; ++i) {
        const unsigned cluster = 10 + i * 2;
        WriteLe16(plain, fat * 512 + cluster * 2, i + 1 == app.size() / 512 ? 0xFFFF : static_cast<uint16_t>(cluster + 2));
        std::copy_n(app.begin() + i * 512, 512, plain.begin() + cluster_pos(cluster));
    }
    entry(cluster_pos(6), "HWINFO_NDAT", 0x20, 60, 0x9C);
    entry(cluster_pos(6) + 32, "HWINFO_SDAT", 0x20, 61, 0xA0);
    for (unsigned c : {60, 61}) {
        WriteLe16(plain, fat * 512 + c * 2, 0xFFFF);
        for (unsigned i = 0x88; i < 0xA0; ++i) plain[cluster_pos(c) + i] = static_cast<uint8_t>(i + c);
    }
    // A second original executable proves that TLNC selects a new NAND title.
    auto launched_app = app;
    WriteLe32(launched_app, 0x230, 0x41424344); WriteLe32(launched_app, 0x234, 0x00030004);
    WriteLe32(launched_app, 0x1000, 0xE3A00013); // mov r0,#19
    launched_app[0x1D] |= 1; // jumpable
    entry(cluster_pos(2) + 32, "00030004   ", 16, 62);
    entry(cluster_pos(62), "41424344   ", 16, 63);
    entry(cluster_pos(63), "CONTENT    ", 16, 64);
    entry(cluster_pos(64), "TITLE   TMD", 0x20, 7, 0x22C);
    entry(cluster_pos(64) + 32, "00000042APP", 0x20, 70, static_cast<uint32_t>(launched_app.size()));
    for (unsigned c : {62, 63, 64}) WriteLe16(plain, fat * 512 + c * 2, 0xFFFF);
    for (unsigned i = 0; i < launched_app.size() / 512; ++i) {
        const unsigned cluster = 70 + i * 2;
        WriteLe16(plain, fat * 512 + cluster * 2, i + 1 == launched_app.size() / 512 ? 0xFFFF : static_cast<uint16_t>(cluster + 2));
        std::copy_n(launched_app.begin() + i * 512, 512, plain.begin() + cluster_pos(cluster));
    }
    DsiNand::Identity id{Hex<16>("01aabbccddeeff112233445566778899"), Hex<8>("1122334455667708")};
    const auto keys = DsiCrypto::DeriveNandKeys(id.console, id.cid);
    auto encrypted = plain;
    DsiCrypto::CryptCtrDsi(keys.key, keys.iv, encrypted.data(), encrypted.data(), encrypted.size());
    encrypted.resize(encrypted.size() + 64);
    const size_t footer = plain.size();
    std::copy_n("DSi eMMC CID/CPU", 16, encrypted.begin() + footer);
    std::copy(id.cid.begin(), id.cid.end(), encrypted.begin() + footer + 16);
    std::copy(id.console.begin(), id.console.end(), encrypted.begin() + footer + 32);
    const auto path = MakeTempRoot() / "dsi" / "m3b-fat.bin";
    WriteFile(path, encrypted);
    DsiNand nand; std::string error, launcher;
    t.Expect(nand.Open(path, error), "opens encrypted synthetic FAT16 NAND");
    DsiNandFs fs(nand); std::vector<DsiNandFs::Entry> entries; std::vector<uint8_t> bytes, normal, serial;
    t.Expect(fs.Mount(error) && fs.ListDirectory("/TiTlE/00030017/484e4145/content", entries, error) && entries.size() == 3,
        "FAT16 nested case-insensitive 8.3 directory listing: " + error);
    const std::string expected = "/title/00030017/484e4145/content/00000042.app";
    t.Expect(fs.FindLauncherContent(launcher, error) && launcher == expected, "TMD selects boot content ID by big-endian index: " + error);
    t.Expect(fs.ReadFile(launcher, bytes, error) && bytes == app, "FAT16 reads exact file through fragmented chain");
    t.Expect(fs.ReadHardwareInfo(normal, serial, error) && normal.size() == 0x9C && serial.size() == 0xA0, "optional hardware info helper reads both files");
    t.Expect(!fs.ReadFile("/title/../sys", bytes, error) && bytes.empty(), "rejects dot traversal");
    t.Expect(!fs.ListDirectory(expected, entries, error), "file cannot be listed as directory");
    auto machine = std::make_unique<Core>(ConsoleModel::Dsi);
    machine->set_save_in_memory(true); machine->set_firmware_save_in_memory(true);
    std::vector<uint8_t> syn_bios9(65536, 0);
    for (size_t i = 0; i < 0x400u; ++i) syn_bios9[0x87F4u + i] = static_cast<uint8_t>((i * 37u + 11u) & 0xFFu);
    const auto bios9_path = MakeTempRoot() / "dsi" / "m3b-bios9.bin";
    WriteFile(bios9_path, syn_bios9);
    std::vector<uint8_t> syn_bios7(65536, 0);
    for (size_t i = 0x8188; i < 0xE6E4; ++i) syn_bios7[i] = static_cast<uint8_t>(i * 13 + 7);
    const auto bios7_path = MakeTempRoot() / "dsi" / "m3b-bios7.bin";
    WriteFile(bios7_path, syn_bios7);
    const bool booted = machine->Configure(bios7_path, bios9_path, {}, core::DsBootMode::Auto, false, error) && machine->LoadDsiNand(path, error) && machine->BootDsiMenuDirect(error);
    t.Expect(booted, "end-to-end encrypted TWLN title direct boot: " + error);
    if (booted) {
        auto& bus = const_cast<MemoryBus&>(machine->memory());
        bool rsa_copied = true;
        for (size_t i = 0; i < 0x400u; ++i) rsa_copied &= bus.arm9().Read8(0x01FFC400u + static_cast<uint32_t>(i)) == syn_bios9[0x87F4u + i];
        t.Expect(rsa_copied, "direct boot copies supplied ARM9 BIOS RSA key table into ITCM 01FFC400h");
        bool boot_tables = true;
        for (uint32_t i = 0; i < 16; ++i) boot_tables &= bus.arm7().Read8(0x0380F010 + i) == syn_bios7[0x8308 + i];
        for (uint32_t i = 0; i < 0x200; ++i) boot_tables &= bus.arm7().Read8(0x0380C400 + i) == syn_bios7[0x8188 + i];
        t.Expect(boot_tables, "ES and ARM7 boot tables come from supplied BIOS bytes");
        DsiCrypto::Block mod_x{}, zero{};
        std::copy_n("Nintendo", 8, mod_x.begin());
        WriteAesBlock(bus.arm7(), 0x04004460, zero);
        WriteAesBlock(bus.arm7(), 0x04004420, zero);
        bus.arm7().Write32(0x04004404, 1u << 16);
        WriteAesBlock(bus.arm7(), 0x04004408, zero, true);
        bus.arm7().Write32(0x04004400, 0xA1000000);
        t.Expect(ReadAesBlock(bus.arm7()) == DsiCrypto::EncryptBlock(DsiCrypto::Reverse(DsiCrypto::ScrambleKey(mod_x, zero)), zero),
            "boot handoff leaves the documented public modcrypt prefix in hardware KeyX0");
        const std::string want_app = "nand:" + expected;
        std::string got_app;
        for (uint32_t i = 0; i < 0x40u; ++i) {
            const uint8_t ch = bus.arm7().Read8(0x03808000u + 0x3C0u + i);
            if (ch == 0) break;
            got_app.push_back(static_cast<char>(ch));
        }
        t.Expect(got_app == want_app, "direct boot populates ARM7 Device List AppFileName at +3C0h");
        t.Expect(machine->nand_title_path() == expected && machine->arm9().r[15] == 0x02010000 && machine->arm7().r[15] == 0x02020000,
            "NAND executable starts at both header entrypoints");
        t.Expect(!machine->active_nand_title_id(), "the DSi Home Menu has no per-title cheat ID");
        t.Expect(bus.arm7().Read8(0x02FFD7BC) == id.cid[0] && bus.arm7().Read8(0x02000600) == normal[0x88] &&
            bus.arm7().Read8(0x02FFFD68) == serial[0x88] && bus.arm7().Read16(0x02FFFC40) == 3 &&
            bus.arm7().Read16(0x04004000) == 0x101, "documented CID, HWINFO, NAND boot indicator and BIOS locks");
        bus.arm7().Write16(0x04004800, 9);
        bool csd_matches = true;
        for (unsigned j = 0; j < 16; ++j) csd_matches &= bus.arm7().Read8(0x02FFD7CC + j) == bus.arm7().Read8(0x0400480C + j);
        t.Expect(csd_matches && (bus.arm7().Read8(0x02FFD7D5) & 15) == 9 &&
            bus.arm7().Read32(0x02FFD7DC) == 0x80FF8080 && bus.arm7().Read32(0x02FFD7E0) == 0x400,
            "eMMC boot handle matches controller CSD with 512-byte read blocks, ready OCR and four-bit SCR");
        t.Expect(bus.arm9().Read32(0x02010100) == 0 && bus.arm7().Read32(0x02020100) == 0xEAFFFFFD,
            "NAND executable loads TWL extensions, including a legitimate four-byte zero data region");
        bus.arm7().Write32(0x04004804, 0x10000); bus.arm7().Write16(0x04004800, 13);
        t.Expect((bus.arm7().Read16(0x04004802) & 1) && bus.arm7().Read32(0x0400480C) == 0x900,
            "direct boot leaves the eMMC controller in the documented selected transfer state");
        t.Expect(machine->RunFrame(error) && machine->arm9().r[0] == 9 && machine->arm7().r[0] == 7, "both NAND title CPU programs execute");
        WriteAesBlock(bus.arm7(), 0x04004420, {});
        bus.arm7().Write32(0x04004404, 1u << 16);
        WriteAesBlock(bus.arm7(), 0x04004408, {}, true);
        bus.arm7().Write32(0x04004400, 0xAD000000); // apply seeded slot3, CTR
        t.Expect(ReadAesBlock(bus.arm7()) == DsiCrypto::EncryptBlock(DsiCrypto::Reverse(keys.key), {}),
            "NAND direct boot seeds slot3 with the identity-derived normal NAND key");
        bus.arm7().Write32(0x040044FC, 0xE1A00005);
        bus.arm7().Write32(0x04004404, 1u << 16);
        WriteAesBlock(bus.arm7(), 0x04004408, {}, true);
        bus.arm7().Write32(0x04004400, 0xAD000000);
        t.Expect(ReadAesBlock(bus.arm7()) == DsiCrypto::EncryptBlock(DsiCrypto::Reverse(keys.key), {}),
            "rewriting boot KeyY word3 regenerates the NAND key from the preserved ConsoleID KeyX");
        t.Expect((bus.arm9().Read32(0x04004008) & 0xC000) == 0x8000 && bus.io().arm9_fast_clock() &&
            bus.arm7().Read32(0x02FFFDF0) == bus.arm7().Read32(0x04004008) &&
            bus.arm7().Read32(0x0380FFC4) == bus.arm7().Read32(0x04004008),
            "NAND boot selects 16 MiB and fast clock and copies SCFG_EXT7 boot information");
        std::vector<uint8_t> state;
        t.Expect(machine->SaveState(state, error) && machine->LoadState(state, error), "NAND title state round trip retains executable identity");
        t.Expect(bus.arm7().Read8(0x02FFD800) == 1 && (bus.arm7().Read8(0x02FFD830) & 1) &&
            bus.arm7().Read32(0x02FFD850) == 0x41424344, "firmware title list exposes installed jumpable title");
        const auto warm_write = [&](uint8_t reg, uint8_t value) {
            I2cSend(bus.arm7(), 0x4A, 0x82); I2cSend(bus.arm7(), reg, 0x80); I2cSend(bus.arm7(), value, 0x81);
        };
        auto autoload = AutoLoadBlock(0x0003000441424344ull);
        for (unsigned i = 0; i < autoload.size(); ++i) bus.arm7().Write8(0x02000300 + i, autoload[i]);
        warm_write(0x70, 1); warm_write(0x11, 1);
        t.Expect(machine->RunFrame(error) && machine->nand_title_path() == "/title/00030004/41424344/content/00000042.app" &&
            machine->RunFrame(error) && machine->arm9().r[0] == 19, "BPTWL reset boots TLNC-selected second NAND executable: " + error);
        t.Expect(machine->active_nand_title_id() == 0x0003000441424344ull, "warmboot reports the installed NAND title ID");
        t.Expect(bus.arm7().Read32(0x02000300) == 0x434E4C54 && bus.arm7().Read8(0x02FFFDFA) == 0x81 && BptwlRead(bus.arm7(), 0x70) == 1,
            "warmboot retains TLNC and reports warm boot to guest");
        // Invalid autoload data returns to Launcher, rather than selecting the unchecked ID.
        bus.arm7().Write8(0x02000310, 0x55); warm_write(0x11, 1);
        t.Expect(machine->RunFrame(error) && machine->nand_title_path() == expected && machine->RunFrame(error) && machine->arm9().r[0] == 9,
            "bad TLNC CRC falls back to Launcher on BPTWL reset: " + error);
        t.Expect(!machine->active_nand_title_id(), "returning to the Launcher clears the per-title cheat ID");

        // Exercise Milestone 4 BootPolicy + RuntimeKernel + InHouseDsCoreAdapter DSi menu direct boot.
        t.Expect(boot::CheckSystemFile(path, boot::SystemFile::DsiNand).error.empty(),
            "BootPolicy accepts a valid encrypted synthetic DSi NAND read-only");
        runtime::BootConfig cfg;
        cfg.mode_hint = core::ModeHint::DS;
        cfg.dsi_mode = true;
        cfg.dsi_menu = true;
        cfg.dsi_nand_path = path;
        runtime::RuntimeKernel kernel(
            std::make_unique<cores::InHouseDsCoreAdapter>(),
            std::make_unique<cores::InHouseGbaCoreAdapter>(),
            std::make_unique<cores::InHouseGbCoreAdapter>());
        runtime::TickResult tick{};
        t.Expect(kernel.Boot(cfg, error) && kernel.Tick(tick, error) && kernel.Tick(tick, error) &&
            tick.output.video.has_value() && tick.output.video->width == 256u && tick.output.video->height == 384u,
            "RuntimeKernel boots DSi menu directly via InHouseDsCoreAdapter and outputs dual-screen frames");
        kernel.Shutdown();

        // The same through a session, with an SD card that may be written.
        using frontend::Session;
        const auto read = [](const std::filesystem::path& file) {
            std::ifstream in(file, std::ios::binary);
            return std::vector<uint8_t>{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        };
        const auto card = path.parent_path() / "session-card.img";
        std::vector<uint8_t> image(1024 * 1024);
        image[510] = 0x55; image[511] = 0xAA;
        WriteFile(card, image);
        const auto write = [&](Session& session) {
            const DsiSdCard::Sector bytes{0x5A};
            return const_cast<MemoryBus&>(session.ds().core().memory()).dsi_sd()->WriteSectors(20, 1, bytes.data()) && session.ds().FlushDsiSd(error);
        };
        cfg.dsi_sd_image = card.u8string();
        auto session = Session::Start(cfg, error);
        t.Expect(session && !session->config().dsi_sd_write_back && write(*session) && read(card) == image, "a session leaves the SD image alone by default");
        session.reset();
        cfg.dsi_sd_write_back = true;
        session = Session::Start(cfg, error);
        t.Expect(session && session->config().dsi_sd_write_back && write(*session) && read(card)[20 * 512] == 0x5A, "and writes it when asked to: " + error);
#ifdef _WIN32
        const auto second = Session::Start(cfg, error);
        t.Expect(second && !second->config().dsi_sd_write_back, "one window at a time");
#endif
        session.reset();
        // A NAND dump picked as the SD card, and a copy of one, stay read-only.
        const auto nand_before = read(path);
        const auto copy = path.parent_path() / "session-nand-copy.bin";
        std::filesystem::copy_file(path, copy, std::filesystem::copy_options::overwrite_existing);
        for (const auto& dump : {path, copy}) {
            cfg.dsi_sd_image = dump.u8string();
            session = Session::Start(cfg, error); // may refuse the odd size of a dump altogether
            t.Expect(!session || !session->config().dsi_sd_write_back, "a NAND dump is never opened for writing");
            session.reset();
            t.Expect(read(dump) == nand_before, "and keeps every byte");
        }
    }
    // Corrupt encrypted sectors only in the disposable image's in-memory overlay.
    const auto overlay = [&](uint32_t sector) {
        DsiNand::Sector b{}; std::copy_n(plain.begin() + size_t(sector) * 512, 512, b.begin());
        auto ctr = DsiCrypto::Reverse(keys.iv); DsiCrypto::AddCounter(ctr, uint64_t(sector) * 32);
        DsiCrypto::CryptCtrDsi(keys.key, DsiCrypto::Reverse(ctr), b.data(), b.data(), b.size());
        return nand.WriteSectors(sector, 1, b.data());
    };
    WriteLe16(plain, fat * 512 + 12 * 2, 10);
    t.Expect(overlay(fat) && fs.Mount(error) && !fs.ReadFile(expected, bytes, error) && bytes.empty(), "cyclic file chain fails without returning partial data");
    WriteLe16(plain, fat * 512 + 12 * 2, 0xFFF7);
    t.Expect(overlay(fat) && fs.Mount(error) && !fs.ReadFile(expected, bytes, error), "bad cluster fails");
    WriteLe16(plain, fat * 512 + 12 * 2, 0xFFFF);
    t.Expect(overlay(fat) && fs.Mount(error) && !fs.ReadFile(expected, bytes, error), "short file chain fails");
    // Missing TMD has a deterministic fallback; an invalid present TMD does not.
    plain[cluster_pos(5)] = 0xE5;
    t.Expect(overlay(data + 3) && fs.Mount(error) && fs.FindLauncherContent(launcher, error) &&
        launcher == "/title/00030017/484e4145/content/00000001.app", "absent TMD uses sorted content fallback");
    plain[cluster_pos(5)] = 'T';
    plain[cluster_pos(7) + 0x1DE] = 0xFF;
    t.Expect(overlay(data + 3) && overlay(data + 5) && fs.Mount(error) && !fs.FindLauncherContent(launcher, error),
        "truncated TMD record table is rejected without silently selecting stale content");
    WriteLe16(plain, bpb + 11, 1024);
    t.Expect(overlay(partition) && !fs.Mount(error) && !fs.ListDirectory("/", entries, error), "unsupported BPB cannot leave mounted stale filesystem");
    nand.Close();
    std::ifstream original(path, std::ios::binary);
    const std::vector<uint8_t> after{std::istreambuf_iterator<char>(original), std::istreambuf_iterator<char>()};
    t.Expect(after == encrypted, "filesystem, direct boot and corrupt-chain tests never modify backing NAND");
}

void TestDsiTouchscreen(TestContext& t) {
    MemoryBus bus(ConsoleModel::Dsi);
    auto& cpu = bus.arm7();
    const auto spi_tx = [&](uint8_t out, bool hold) -> uint8_t {
        cpu.Write16(0x040001C0u, static_cast<uint16_t>(0x8200u | (hold ? 0x0800u : 0u))); // enable + TSC device 2
        cpu.Write8(0x040001C2u, out);
        return cpu.Read8(0x040001C2u);
    };
    const auto tsc_write = [&](uint8_t reg, uint8_t val) {
        spi_tx(static_cast<uint8_t>(reg << 1u), true);
        spi_tx(val, false);
    };
    const auto tsc_read = [&](uint8_t reg) -> uint8_t {
        spi_tx(static_cast<uint8_t>((reg << 1u) | 1u), true);
        return spi_tx(0u, false);
    };
    tsc_write(0x00u, 0x03u); // Page 3
    t.Expect((tsc_read(0x09u) & 0x40u) != 0u && (tsc_read(0x0Eu) & 0x03u) != 0u,
        "DSi TSC Page 3 reports pen up before touch");
    bus.io().SetTouch(true, 0x0ABCu, 0x0456u);
    t.Expect((tsc_read(0x09u) & 0xC0u) == 0x80u && (tsc_read(0x0Eu) & 0x03u) == 0u,
        "DSi TSC Page 3 reports pen down when pressed");
    tsc_write(0x00u, 0xFCu); // Page FCh buffer
    spi_tx(0x03u, true);     // Read index 01h
    std::array<uint16_t, 10> words{};
    for (size_t i = 0; i < 10; ++i) {
        const uint8_t hi = spi_tx(0u, true);
        const uint8_t lo = spi_tx(0u, i + 1 < 10);
        words[i] = static_cast<uint16_t>((uint16_t{hi} << 8u) | lo);
    }
    bool xy_ok = true;
    for (size_t i = 0; i < 5; ++i) xy_ok &= words[i] == 0x0ABCu;
    for (size_t i = 5; i < 10; ++i) xy_ok &= words[i] == 0x0456u;
    t.Expect(xy_ok, "DSi TSC Page FCh buffer returns 5 X samples followed by 5 Y samples in 12-bit big-endian form");
    tsc_write(0x00u, 0xFFu);
    tsc_write(0x05u, 0x00u); // Switch to DS compatibility mode
    spi_tx(0xD0u, true);     // Legacy TSC2046 X conversion
    const uint8_t ds_hi = spi_tx(0u, true);
    const uint8_t ds_lo = spi_tx(0u, false);
    const uint16_t ds_x = static_cast<uint16_t>(((uint16_t{ds_hi} << 8u) | ds_lo) >> 3u) & 0x0FFFu;
    t.Expect(ds_x == 0x0ABCu, "DSi TSC Page FFh reg 5 switches back to legacy DS touchscreen protocol");
}

void TestDsiCameraCapture(TestContext& t) {
    constexpr uint32_t kLinesPerPicture = 526u, kBlankLines = 32u;
    inds::MemoryBus bus(inds::ConsoleModel::Dsi);
    auto& arm9 = bus.arm9(); auto& arm7 = bus.arm7();
    const auto lines = [&](uint32_t count) { while (count--) bus.io().AdvanceDsiCameraLine(); };
    const auto sensor = [&](uint16_t reg, uint16_t value) {
        I2cSend(arm7, 0x7A, 0x82); I2cSend(arm7, static_cast<uint8_t>(reg >> 8), 0x80); I2cSend(arm7, static_cast<uint8_t>(reg), 0x80);
        I2cSend(arm7, static_cast<uint8_t>(value >> 8), 0x80); I2cSend(arm7, static_cast<uint8_t>(value), 0x81);
    };
    const auto variable = [&](uint16_t address, uint16_t value) { sensor(0x098C, address); sensor(0x0990, value); };
    const auto camera_irq = [&] {
        const bool raised = (arm9.Read32(0x04000214u) & (1u << 25u)) != 0u;
        arm9.Write32(0x04000214u, 1u << 25u);
        return raised;
    };
    arm9.Write16(0x04004202u, 0x0E00u); // V-sync, error and master IRQ enable
    lines(kLinesPerPicture);
    t.Expect(!camera_irq(), "a camera in standby gives no V-sync");
    variable(0x2703, 256); variable(0x2705, 192); variable(0x2707, 640); variable(0x2709, 480);
    sensor(0x0018, 0x4028); sensor(0x001A, 0x0200); // wake up, parallel data on
    lines(1);
    t.Expect(camera_irq(), "camera V-sync raises ARM9 IRQ 25 before any transfer");
    lines(kLinesPerPicture - 1);
    t.Expect(!camera_irq() && arm9.Read32(0x04004204u) == 0u, "one IRQ per picture, and no pixels without a transfer");

    // The layout DSi Camera uses: RGB555, blocks of four lines, NDMA armed inside the V-sync handler.
    const uint32_t channel = 0x04004120u;
    const auto arm = [&](uint32_t total, uint32_t block, uint16_t control) {
        arm9.Write32(channel, 0x04004204u); arm9.Write32(channel + 4, 0x02010000u);
        arm9.Write32(channel + 8, total); arm9.Write32(channel + 12, block); arm9.Write32(channel + 24, 0x8B044000u);
        arm9.Write16(0x04004202u, control);
    };
    lines(1);
    t.Expect(camera_irq(), "the next picture starts with its V-sync");
    arm(0x6000u, 0x200u, 0xAE03u);
    lines(kBlankLines + 2u);
    t.Expect(arm9.Read32(0x02010000u) == 0u, "no DMA before a block of CAM_CNT's line count is complete");
    lines(1);
    t.Expect((arm9.Read32(0x02010000u) & 0x80008000u) == 0x80008000u && arm9.Read32(0x020107FCu) != 0u &&
        arm9.Read32(0x02010800u) == 0u, "the first NDMA block holds four complete lines");
    lines(188);
    t.Expect((arm9.Read32(channel + 24) >> 31) == 0u && (arm9.Read32(0x02010000u + 0x6000u * 4u - 4u) & 0x80008000u) == 0x80008000u &&
        arm9.Read16(0x04004202u) == 0xAE03u, "192 lines complete the transfer without an overrun");
    arm9.Write16(0x04004202u, 0xC000u); arm9.Write32(0x04004210u, 0x00100010u);
    t.Expect(arm9.Read16(0x04004202u) == 0xA003u && arm9.Read32(0x04004210u) == 0u, "the picture layout is locked while transferring");

    // External pure red picture, YUV422: nobody fetches it, so the FIFO overruns after one block.
    const std::vector<uint32_t> red(256u * 192u, 0xFF0000FFu);
    bus.io().dsi_camera()->SetExternalFrame(red.data());
    arm9.Write16(0x04004202u, 0x0E23u); // stop, flush
    arm9.Write16(0x04004202u, 0x8E03u);
    lines(kLinesPerPicture);
    t.Expect((arm9.Read16(0x04004202u) & 0x10u) != 0u && camera_irq(), "an unread FIFO sets the overrun flag and raises the error IRQ");
    const uint32_t yuv = arm9.Read32(0x04004204u);
    t.Expect((yuv & 0xFFu) == ((yuv >> 16u) & 0xFFu) && (yuv & 0xFFu) > 50u && (yuv & 0xFFu) < 100u && (yuv >> 24u) > 200u,
        "DSi camera encodes an external red frame as YUV422");
    arm9.Write16(0x04004202u, 0x0E23u);
    t.Expect(arm9.Read16(0x04004202u) == 0x0E03u && arm9.Read32(0x04004204u) == 0u, "flush empties the FIFO and clears the overrun flag");

    // Trimming: 16 pixels from the left and right, 8 lines from the top and bottom. Both corners are included.
    arm9.Write32(0x04004210u, 0x00080010u); arm9.Write32(0x04004214u, 0x00B700EEu);
    arm(224u / 2u * 176u, 224u / 2u * 4u, 0xEE03u);
    lines(kLinesPerPicture);
    t.Expect((arm9.Read32(channel + 24) >> 31) == 0u && arm9.Read32(0x02010000u) == 0x801F801Fu && !(arm9.Read16(0x04004202u) & 0x10u),
        "a trimmed RGB555 picture fills exactly its own size");

    // The NDMA comes late, with one and a half blocks waiting: it takes the whole one and leaves the rest until that is complete.
    arm9.Write16(0x04004202u, 0x0E20u);
    arm9.Write16(0x04004202u, 0xEE01u);
    camera_irq();
    for (unsigned i = 0; i < kLinesPerPicture && !camera_irq(); ++i) lines(1);
    lines(kBlankLines + 8u + 2u);
    for (uint32_t i = 0; i < 112u * 176u; ++i) arm9.Write32(0x02010000u + i * 4u, 0u);
    arm(112u * 176u, 112u * 2u, 0xEE01u);
    lines(kLinesPerPicture);
    uint32_t red_pairs = 0u;
    for (uint32_t i = 0; i < 112u * 176u; ++i) red_pairs += arm9.Read32(0x02010000u + i * 4u) == 0x801F801Fu;
    t.Expect((arm9.Read32(channel + 24) >> 31) == 0u && red_pairs == 112u * 176u, "a late NDMA still gets a picture without gaps");

    // Photos: the sequencer's capture context switches to 640 x 480, one line per block. A save state in the middle goes on.
    arm9.Write16(0x04004202u, 0x0E20u);
    variable(0xA103, 2);
    camera_irq();
    for (unsigned i = 0; i < kLinesPerPicture && !camera_irq(); ++i) lines(1);
    arm(0x25800u, 0x140u, 0xAE00u);
    lines(200);
    auto writer = core::StateStream::Writer(); bus.SyncState(writer);
    bus.ResetMemory();
    auto reader = core::StateStream::Reader(writer.data()); bus.SyncState(reader);
    bus.io().dsi_camera()->SetExternalFrame(red.data());
    lines(kLinesPerPicture - 201u);
    t.Expect(reader.ok() && reader.at_end() && (arm9.Read32(channel + 24) >> 31) == 0u && !(arm9.Read16(0x04004202u) & 0x10u) &&
        arm9.Read32(0x02010000u + 0x25800u * 4u - 4u) == 0x801F801Fu, "a 640x480 photo arrives complete, across a save state");
    sensor(0x001A, 0);
    camera_irq();
    lines(kLinesPerPicture * 2u);
    t.Expect(!camera_irq(), "switching the sensor's data output off stops its V-sync");
}

} // namespace

std::vector<NamedTest> DsiTests() {
    return {{"DSi virtual SDHC protocol, FAT32, isolation and state", TestVirtualSd},
        {"DSi camera V-sync, FIFO blocks, trimming, overrun and photo size", TestDsiCameraCapture},
        {"DSi external SD version17 state compatibility", TestOldSdState},
        {"DSi custom SD image safety and state identity", TestSdImage},
        {"DSi SD image write-back", TestSdWriteBack},
        {"DSi AES known answers and byte ordering", TestAes},
        {"DSi AES hardware FIFO, CCM, keyslots and NDMA", TestAesHardware},
        {"DSi I2C BPTWL and camera probes", TestI2c},
        {"DSi Atheros SDIO BMI HTC WMI and interrupt routing", TestWifiSdio},
        {"DSi BPTWL warmboot and TLNC parameters", TestWarmbootParameters},
        {"DSi TSC2117 paged touchscreen and buffer mode", TestDsiTouchscreen},
        {"DSi peripheral partial-transfer state", TestPeripheralState},
        {"DSi Core real reset vectors and conditional state", TestCoreDsiBoot},
        {"DSi TMIO eMMC, ConsoleID and overlay state", TestSdMmc},
        {"DSi SD/NDMA/AES streaming and late channel enable", TestSdAesStreaming},
        {"DSi SHA-1 and key scrambler known answers", TestSha1AndScrambler},
        {"DSi NAND footer, decryption and read-only overlay", TestNand},
        {"DSi main RAM, BIOS and SCFG locks", TestDsiRamAndBios},
        {"DSi main RAM priority during NTR transition", TestMainRamPriority},
        {"NTR progressive BIOS copies and nested interrupts", TestNtrProgressiveFastSet},
        {"DSi MBK windows, slot ownership and protection", TestMbk},
        {"DSi extended interrupts and ARM9 clock", TestDsiInterruptsAndClock},
        {"DSi NDMA immediate and peripheral transfers", TestNdma},
        {"DSi conditional memory and I/O save state", TestDsiState},
        {"DSi HLE Stage-1 plaintext boot and encrypted input diagnostic", TestHleStage1},
        {"DSi GPIO, sound, microphone, camera, DSP and SDIO probes", TestDsiBringupPorts},
        {"DSi TWL header, modcrypt and dual-CPU direct boot", TestTwlDirectBoot},
        {"DSi stripped TWL fallback and DSi-only rejection", TestStrippedTwl},
        {"DSi encrypted FAT16 TWLN and direct title boot", TestNandFat16Title}};
}

} // namespace emugbds::tests
