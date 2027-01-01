#include "emugbds/boot/BootPolicy.h"
#include "emugbds/core/HostPerformance.h"
#include "emugbds/core/StateStream.h"
#include "emugbds/frontend/InputScript.h"
#include "emugbds/frontend/SaveSlots.h"
#include "emugbds/frontend/Session.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

#if EMUGBDS_HAS_SDL2
#include "frontend/App.h"
#endif

namespace {

struct CliOptions {
    enum class GbaBackend {
        Auto,
        InHouse,
    };

    emugbds::runtime::BootConfig boot{};
    uint64_t frames = 1;
    std::optional<std::filesystem::path> load_state;
    std::filesystem::path frame_stats;
    std::filesystem::path script;
    std::filesystem::path script_out = ".";
    uint64_t script_from = 1;
    bool frames_explicit = false;
    GbaBackend gba_backend = GbaBackend::Auto;
    bool interactive = false;
    bool uncapped = false;
    bool show_console = false;
    bool debug_stats = false;
    bool no_gba_bios = false;
    bool no_gb_bios = false;
    std::optional<std::filesystem::path> save_state;
    std::optional<std::filesystem::path> dump_frame;
};

void PrintUsage() {
    std::cout
        << "emuGBDS " EMUGBDS_VERSION " - unified DS/GBA host prototype\n"
        << "Usage:\n"
        << "  emugbds [--mode auto|ds|gba|gb] [--gba-core auto|internal] [--gb <rom.gb|rom.gbc>] [--gb-boot <boot.bin>] [--gbc-boot <boot.bin>] [--no-bios-gb] [--save-state <file>] [--dump-frame <file.ppm>] [--nds <rom.nds>] [--gba <rom.gba>] [--slot2 <rom.gba>] [--bios-gba <bios.bin>] [--no-bios-gba] [--bios-nds7 <biosnds7.bin>] [--bios-nds9 <biosnds9.bin>] [--firmware-nds <firmware.bin>] [--dsi] [--dsi-menu] [--bios-dsi7 <biosdsi7.bin>] [--bios-dsi9 <biosdsi9.bin>] [--firmware-dsi <dsifirmware.bin>] [--nand-dsi <dsinand.bin>] [--sd-dsi <card.img>] [--no-sd-dsi] [--boot-mode auto|ds-firmware|direct] [--ds-menu] [--trace-transition] [--frames N] [--load-state <file>] [--script <input.txt>] [--script-out <folder>] [--script-from N] [--interactive] [--uncapped] [--debug-stats] [--frame-stats <out.json>] [--version] [rom.gb|rom.gbc|rom.gba|rom.nds]\n"
        << "Without --frames the window opens (with --frames N it runs N frames headless, unless --interactive; --load-state starts from a state; --script plays recorded input headless, see docs/TESTING.md; --frame-stats writes window pacing statistics, or per-frame emulation times with --script).\n";
}

bool ParseMode(const std::string& text, emugbds::core::ModeHint& out_mode) {
    if (text == "auto") {
        out_mode = emugbds::core::ModeHint::Auto;
        return true;
    }
    if (text == "ds") {
        out_mode = emugbds::core::ModeHint::DS;
        return true;
    }
    if (text == "gb") {
        out_mode = emugbds::core::ModeHint::GB;
        return true;
    }
    if (text == "gba") {
        out_mode = emugbds::core::ModeHint::GBA;
        return true;
    }
    return false;
}

bool ParseDsBootMode(const std::string& text, emugbds::core::DsBootMode& out_mode) {
    if (text == "auto") {
        out_mode = emugbds::core::DsBootMode::Auto;
        return true;
    }
    if (text == "ds-firmware") {
        out_mode = emugbds::core::DsBootMode::DsFirmware;
        return true;
    }
    if (text == "direct") {
        out_mode = emugbds::core::DsBootMode::Direct;
        return true;
    }
    return false;
}

bool ParseGbaBackend(const std::string& text, CliOptions::GbaBackend& out_backend) {
    if (text == "auto") {
        out_backend = CliOptions::GbaBackend::Auto;
        return true;
    }
    if (text == "internal") {
        out_backend = CliOptions::GbaBackend::InHouse;
        return true;
    }
    return false;
}

bool ParseArgs(const std::vector<std::string>& argv, CliOptions& options, std::string& error) {
    const int argc = static_cast<int>(argv.size());
    bool positional_rom_consumed = false;
    for (int i = 1; i < argc; ++i) {
        const std::string& arg = argv[static_cast<size_t>(i)];
        if (arg == "--help" || arg == "-h") {
            PrintUsage();
            return false;
        }
        if (arg == "--version") {
            std::cout << "emuGBDS " EMUGBDS_VERSION "\n";
            return false;
        }
        if (arg == "--mode") {
            if (i + 1 >= argc) {
                error = "Missing value for --mode";
                return false;
            }
            if (!ParseMode(argv[static_cast<size_t>(++i)], options.boot.mode_hint)) {
                error = "Invalid --mode value";
                return false;
            }
            continue;
        }
        if (arg == "--gba-core") {
            if (i + 1 >= argc) {
                error = "Missing value for --gba-core";
                return false;
            }
            if (!ParseGbaBackend(argv[static_cast<size_t>(++i)], options.gba_backend)) {
                error = "Invalid --gba-core value";
                return false;
            }
            continue;
        }
        if (arg == "--no-bios-gb") {
            options.no_gb_bios = true;
            continue;
        }
        if (arg == "--gb" || arg == "--gb-boot" || arg == "--gbc-boot" || arg == "--save-state" || arg == "--dump-frame") {
            if (i + 1 >= argc) { error = "Missing value for " + arg; return false; }
            const auto path = std::filesystem::u8path(argv[static_cast<size_t>(++i)]);
            if (arg == "--gb") options.boot.gb_rom_path = path;
            else if (arg == "--gb-boot") options.boot.gb_boot_rom_path = path;
            else if (arg == "--gbc-boot") options.boot.gbc_boot_rom_path = path;
            else if (arg == "--save-state") options.save_state = path;
            else options.dump_frame = path;
            continue;
        }
        if (arg == "--nds") {
            if (i + 1 >= argc) {
                error = "Missing value for --nds";
                return false;
            }
            options.boot.nds_rom_path = std::filesystem::u8path(argv[static_cast<size_t>(++i)]);
            continue;
        }
        if (arg == "--gba") {
            if (i + 1 >= argc) {
                error = "Missing value for --gba";
                return false;
            }
            options.boot.gba_rom_path = std::filesystem::u8path(argv[static_cast<size_t>(++i)]);
            continue;
        }
        if (arg == "--slot2") {
            if (i + 1 >= argc) {
                error = "Missing value for --slot2";
                return false;
            }
            options.boot.slot2_rom_path = std::filesystem::u8path(argv[static_cast<size_t>(++i)]);
            continue;
        }
        if (arg == "--bios-gba") {
            if (i + 1 >= argc) {
                error = "Missing value for --bios-gba";
                return false;
            }
            options.boot.gba_bios_path = std::filesystem::u8path(argv[static_cast<size_t>(++i)]);
            continue;
        }
        if (arg == "--no-bios-gba") {
            options.no_gba_bios = true;
            options.boot.gba_bios_path.reset();
            continue;
        }
        if (arg == "--bios-nds7") {
            if (i + 1 >= argc) {
                error = "Missing value for --bios-nds7";
                return false;
            }
            options.boot.nds_bios7_path = std::filesystem::u8path(argv[static_cast<size_t>(++i)]);
            continue;
        }
        if (arg == "--bios-nds9") {
            if (i + 1 >= argc) {
                error = "Missing value for --bios-nds9";
                return false;
            }
            options.boot.nds_bios9_path = std::filesystem::u8path(argv[static_cast<size_t>(++i)]);
            continue;
        }
        if (arg == "--firmware-nds") {
            if (i + 1 >= argc) {
                error = "Missing value for --firmware-nds";
                return false;
            }
            options.boot.nds_firmware_path = std::filesystem::u8path(argv[static_cast<size_t>(++i)]);
            continue;
        }
        if (arg == "--dsi") {
            options.boot.dsi_mode = true;
            continue;
        }
        if (arg == "--dsi-menu") {
            options.boot.dsi_mode = true;
            options.boot.dsi_menu = true;
            if (options.boot.mode_hint == emugbds::core::ModeHint::Auto) {
                options.boot.mode_hint = emugbds::core::ModeHint::DS;
            }
            continue;
        }
        if (arg == "--no-sd-dsi") {
            options.boot.dsi_sd_card = false;
            continue;
        }
        if (arg == "--sd-dsi") {
            if (i + 1 >= argc) { error = "Missing value for --sd-dsi"; return false; }
            options.boot.dsi_sd_image = argv[static_cast<size_t>(++i)];
            options.boot.dsi_sd_card = true;
            continue;
        }
        if (arg == "--bios-dsi7" || arg == "--bios-dsi9" || arg == "--firmware-dsi" || arg == "--nand-dsi") {
            if (i + 1 >= argc) {
                error = "Missing value for " + arg;
                return false;
            }
            const auto path = std::filesystem::u8path(argv[static_cast<size_t>(++i)]);
            if (arg == "--bios-dsi7") options.boot.dsi_bios7_path = path;
            else if (arg == "--bios-dsi9") options.boot.dsi_bios9_path = path;
            else if (arg == "--firmware-dsi") options.boot.dsi_firmware_path = path;
            else options.boot.dsi_nand_path = path;
            continue;
        }
        if (arg == "--boot-mode") {
            if (i + 1 >= argc) {
                error = "Missing value for --boot-mode";
                return false;
            }
            if (!ParseDsBootMode(argv[static_cast<size_t>(++i)], options.boot.ds_boot_mode)) {
                error = "Invalid --boot-mode value";
                return false;
            }
            continue;
        }
        if (arg == "--ds-menu") {
            // Boot the DS menu with the --nds card in Slot-1 (and --slot2 in Slot-2) instead of starting it.
            options.boot.ds_menu = true;
            options.boot.ds_boot_mode = emugbds::core::DsBootMode::DsFirmware;
            if (options.boot.mode_hint == emugbds::core::ModeHint::Auto) {
                options.boot.mode_hint = emugbds::core::ModeHint::DS;
            }
            continue;
        }
        if (arg == "--trace-transition") {
            options.boot.trace_transition = true;
            continue;
        }
        if (arg == "--interactive") {
            options.interactive = true;
            continue;
        }
        if (arg == "--uncapped") {
            options.uncapped = true;
            continue;
        }
        if (arg == "--console") {
            options.show_console = true;
            continue;
        }
        if (arg == "--debug-stats") {
            options.debug_stats = true;
            continue;
        }
        if (arg == "--load-state") {
            if (i + 1 >= argc) {
                error = "Missing value for --load-state";
                return false;
            }
            options.load_state = std::filesystem::u8path(argv[static_cast<size_t>(++i)]);
            continue;
        }
        if (arg == "--script" || arg == "--script-out") {
            if (i + 1 >= argc) {
                error = "Missing value for " + arg;
                return false;
            }
            (arg == "--script" ? options.script : options.script_out) = std::filesystem::u8path(argv[static_cast<size_t>(++i)]);
            continue;
        }
        if (arg == "--frame-stats") {
            if (i + 1 >= argc) {
                error = "Missing value for --frame-stats";
                return false;
            }
            options.frame_stats = std::filesystem::u8path(argv[static_cast<size_t>(++i)]);
            continue;
        }
        if (arg == "--frames" || arg == "--script-from") {
            if (i + 1 >= argc) {
                error = "Missing value for " + arg;
                return false;
            }
            uint64_t& value = arg == "--frames" ? options.frames : options.script_from;
            const std::string& number = argv[static_cast<size_t>(++i)];
            const auto [end, result] = std::from_chars(number.data(), number.data() + number.size(), value);
            if (result != std::errc{} || end != number.data() + number.size()) {
                error = "Invalid " + arg + " value";
                return false;
            }
            options.frames_explicit = options.frames_explicit || arg == "--frames";
            continue;
        }
        if (!arg.empty() && arg[0] != '-') {
            if (positional_rom_consumed) {
                error = "Multiple positional ROM paths were provided; use --gba/--nds/--slot2 for additional files";
                return false;
            }
            const std::filesystem::path rom_path = std::filesystem::u8path(arg);
            const std::string ext = rom_path.extension().u8string();
            if (ext == ".gb" || ext == ".GB" || ext == ".gbc" || ext == ".GBC") {
                options.boot.gb_rom_path = rom_path;
            } else if (ext == ".gba" || ext == ".GBA") {
                options.boot.gba_rom_path = rom_path;
            } else if (ext == ".nds" || ext == ".NDS") {
                options.boot.nds_rom_path = rom_path;
            } else {
                error = "Unsupported positional ROM extension: " + ext;
                return false;
            }
            positional_rom_consumed = true;
            continue;
        }

        error = "Unknown argument: " + arg;
        return false;
    }

    return true;
}

// Per-CPU state plus the most-hit unemulated I/O ports and memory blocks: what the DS game needs next.
void PrintDsBringUpReport(const emugbds::inds::Core& core) {
    const auto print_top = [](const char* kind, const std::map<uint32_t, uint64_t>& counts) {
        std::vector<std::pair<uint64_t, uint32_t>> ranked;
        for (const auto& [address, count] : counts) {
            ranked.emplace_back(count, address);
        }
        std::sort(ranked.rbegin(), ranked.rend());
        std::cout << "  unmapped " << kind << " (" << counts.size() << " addresses):";
        for (size_t i = 0; i < std::min<size_t>(10u, ranked.size()); ++i) {
            std::cout << " 0x" << std::hex << std::setw(8) << std::setfill('0') << ranked[i].second
                      << std::dec << " x" << ranked[i].first;
        }
        std::cout << "\n";
    };
    const auto print_cpu = [&](const char* name, const emugbds::arm::ArmCpu& cpu, const emugbds::inds::AccessLog& log, int index) {
        const auto& state = cpu.state();
        const auto& stats = cpu.unsupported_arm_stats();
        std::cout << "DS " << name << ": PC=0x" << std::hex << std::setw(8) << std::setfill('0') << state.r[15]
                  << " CPSR=0x" << std::setw(8) << state.cpsr << std::dec
                  << " unsupported total=" << cpu.unknown_arm_instruction_count()
                  << " (generic=" << stats.generic << " thumb=" << stats.thumb << " multiply=" << stats.multiply
                  << " block=" << stats.block_transfer << " swi=" << stats.software_interrupt << ")\n";
        print_top("reads", log.reads);
        print_top("writes", log.writes);
        const auto& io = core.memory().io();
        std::cout << "  IME=" << io.ime(index) << " IE=0x" << std::hex << std::setw(8) << io.ie(index)
                  << " IF=0x" << std::setw(8) << io.iflags(index) << std::dec << "\n";
    };
    print_cpu("ARM9", core.arm9_cpu(), core.memory().arm9_unmapped(), 0);
    std::cout << "  ARM9 halted (CP15 wait for interrupt): " << (core.arm9_halted() ? "yes" : "no") << "\n";
    print_cpu("ARM7", core.arm7_cpu(), core.memory().arm7_unmapped(), 1);
    std::cout << "  ARM7 halted (HALTCNT): " << (core.arm7_halted() ? "yes" : "no") << "\n";
}

} // namespace

static int Main(const std::vector<std::string>& argv) {
    emugbds::core::PreferPerformanceCores(); // emulation runs on this thread
    CliOptions options;
    std::string error;
    if (!ParseArgs(argv, options, error)) {
        if (!error.empty()) {
            std::cerr << "Argument error: " << error << '\n';
            PrintUsage();
            return 1;
        }
        return 0;
    }

    const bool has_rom = options.boot.gb_rom_path.has_value() || options.boot.nds_rom_path.has_value() || options.boot.gba_rom_path.has_value() ||
        options.boot.slot2_rom_path.has_value() || options.boot.ds_menu || options.boot.dsi_menu;
#if EMUGBDS_HAS_SDL2
    if (!options.frames_explicit && options.script.empty()) {
        options.interactive = true; // double-clicked or "Open with": headless runs always give --frames
    }
#endif

    emugbds::frontend::InputScript script;
    if (!options.script.empty()) {
        std::ifstream file(options.script);
        if (options.interactive || !script.Parse(file, error)) {
            std::cerr << "Input script: " << (options.interactive ? "cannot be combined with --interactive" : error) << '\n';
            return 1;
        }
    }

    std::unique_ptr<emugbds::frontend::Session> session;
    uint64_t executed_frames = 0;
    if (options.interactive) {
#if EMUGBDS_HAS_SDL2
        emugbds::frontend::AppOptions app;
        app.boot = options.boot;
        app.has_rom = has_rom;
        app.no_gba_bios = options.no_gba_bios;
        app.no_gb_bios = options.no_gb_bios;
        app.frame_limit = options.frames_explicit ? options.frames : 0u;
        app.load_state = options.load_state.value_or(std::filesystem::path());
        app.uncapped = options.uncapped;
        app.show_console = options.show_console;
        app.frame_stats = options.frame_stats;
        if (!emugbds::frontend::RunApp(app, session, executed_frames, error)) {
            std::cerr << "Interactive execution failed: " << error << '\n';
            return 1;
        }
        if (!session) {
            return 0; // closed without a game running
        }
#else
        std::cerr << "Interactive execution failed: Interactive mode requested but SDL2 support is not enabled in this build\n";
        return 1;
#endif
    } else {
        emugbds::boot::ResolveDefaultBootPaths(options.boot);
        if (options.no_gba_bios) {
            options.boot.gba_bios_path.reset();
        }
        if (options.no_gb_bios) { options.boot.gb_boot_rom_path.reset(); options.boot.gbc_boot_rom_path.reset(); }
        session = emugbds::frontend::Session::Start(options.boot, error);
        if (!session) {
            std::cerr << "Boot failed: " << error << '\n';
            return 1;
        }
        const auto& started = session->config();
        if (started.save_in_memory || started.slot2_save_in_memory || (started.firmware_save_in_memory && !started.dsi_mode)) {
            std::cerr << "A save is shared with another game or open in another window. Changes to it will stay in memory only.\n";
        }
        if (options.load_state.has_value()) {
            std::vector<uint8_t> state;
            emugbds::core::IEmuCore* core = session->kernel().active_core();
            if (core == nullptr || !emugbds::frontend::ReadSlotState(*options.load_state, state, error) || !core->LoadState(state, error)) {
                std::cerr << "Could not load the state: " << error << '\n';
                return 1;
            }
            if (!emugbds::core::StateStream::HasSaves(state)) {
                std::cerr << "Warning: this state comes from an older version, without the in-game save that goes with it. The game goes on with the one in its .sav file, which may "
                             "not fit. If the game saves, the file from before is kept in the .sav.vault folder.\n";
            }
        }
        if (!options.script.empty() &&
            !emugbds::frontend::RunScript(session, script, options.script_from, options.frames_explicit ? options.frames : 0u,
                                          options.script_out, executed_frames, error, options.frame_stats)) {
            std::cerr << "Input script stopped: " << error << '\n';
            return 1;
        }
        emugbds::runtime::TickResult tick_result{};
        for (uint64_t frame = 0; options.script.empty() && frame < options.frames; ++frame) {
            if (!session->kernel().Tick(tick_result, error)) {
                std::cerr << "Execution stopped on frame " << frame << ": " << error << '\n';
                return 1;
            }
            ++executed_frames;
            if (tick_result.status == emugbds::runtime::TickStatus::Stopped) {
                break;
            }
        }
    }

    emugbds::runtime::RuntimeKernel& kernel = session->kernel();
    const emugbds::cores::InHouseGbaCoreAdapter* gba_inhouse_raw = &session->gba();
    if (options.save_state) {
        std::vector<uint8_t> state;
        if (!kernel.active_core()->SaveState(state, error) || !emugbds::core::WriteFileReplacing(*options.save_state, state, error)) {
            std::cerr << "Could not save the state: " << error << '\n'; return 1;
        }
    }
    if (options.dump_frame) {
        emugbds::runtime::OutputBundle output;
        kernel.PollOutputs(output);
        if (!output.video || !emugbds::frontend::WritePicture(*options.dump_frame, *output.video, error)) {
            std::cerr << "Could not dump the frame: " << error << '\n'; return 1;
        }
    }
    const auto& transition = kernel.last_transition();
    if (transition.has_value()) {
        std::cout << "Transition: " << transition->reason << '\n';
    }

    std::cout << "Completed " << executed_frames << " frame(s) in mode "
              << (kernel.active_mode() == emugbds::core::EmuMode::GB ? "GB" : kernel.active_mode() == emugbds::core::EmuMode::DS ? "DS" : "GBA") << ".\n";
    if (options.debug_stats && kernel.active_mode() == emugbds::core::EmuMode::DS) {
        PrintDsBringUpReport(session->ds().core());
    }
    if (options.debug_stats && kernel.active_mode() == emugbds::core::EmuMode::GBA) {
        const auto& stats = gba_inhouse_raw->unsupported_arm_stats();
        std::cout << "GBA unsupported stats: total=" << gba_inhouse_raw->unknown_arm_instruction_count()
                  << " generic=" << stats.generic
                  << " thumb=" << stats.thumb
                  << " multiply=" << stats.multiply
                  << " block_transfer=" << stats.block_transfer
                  << " swi=" << stats.software_interrupt
                  << " last_swi=0x" << std::hex << std::setw(2) << std::setfill('0')
                  << static_cast<unsigned>(gba_inhouse_raw->last_unsupported_swi()) << std::dec << "\n";
        std::cout << std::hex << std::setfill('0')
                  << "GBA regs: DISPCNT=0x" << std::setw(4) << gba_inhouse_raw->dispcnt()
                  << " DISPSTAT=0x" << std::setw(4) << gba_inhouse_raw->dispstat()
                  << " VCOUNT=0x" << std::setw(4) << gba_inhouse_raw->vcount()
                  << " BG0CNT=0x" << std::setw(4) << gba_inhouse_raw->bgcnt(0)
                  << " BG1CNT=0x" << std::setw(4) << gba_inhouse_raw->bgcnt(1)
                  << " BG2CNT=0x" << std::setw(4) << gba_inhouse_raw->bgcnt(2)
                  << " BG3CNT=0x" << std::setw(4) << gba_inhouse_raw->bgcnt(3)
                  << " IE=0x" << std::setw(4) << gba_inhouse_raw->ie()
                  << " IME=0x" << std::setw(4) << gba_inhouse_raw->ime()
                  << " IF=0x" << std::setw(4) << gba_inhouse_raw->iflags()
                  << " PC=0x" << std::setw(8) << gba_inhouse_raw->pc()
                  << " SP=0x" << std::setw(8) << gba_inhouse_raw->sp()
                  << " LR=0x" << std::setw(8) << gba_inhouse_raw->lr()
                  << " CPSR=0x" << std::setw(8) << gba_inhouse_raw->cpsr()
                  << " DISPCNT_WRITES=" << std::dec << gba_inhouse_raw->dispcnt_write_count()
                  << std::hex
                  << " LAST_DISPCNT=0x" << std::setw(4) << gba_inhouse_raw->last_dispcnt_written()
                  << std::dec << "\n";
    }
    return 0;
}

#ifdef _WIN32
namespace {
// A GUI-subsystem exe has no console when double-clicked, so attach to a parent terminal only for CLI invocations
// whose stdout/stderr are not already redirected to a pipe or file.
void AttachParentConsoleIfCli(int argc) {
    if (argc <= 1) {
        return;
    }
    const auto needs_stream = [](DWORD id) {
        const HANDLE h = GetStdHandle(id);
        return h == nullptr || h == INVALID_HANDLE_VALUE || GetFileType(h) == FILE_TYPE_UNKNOWN;
    };
    const bool need_out = needs_stream(STD_OUTPUT_HANDLE);
    const bool need_err = needs_stream(STD_ERROR_HANDLE);
    if ((!need_out && !need_err) || AttachConsole(ATTACH_PARENT_PROCESS) == FALSE) {
        return;
    }
    if (need_out) {
        std::freopen("CONOUT$", "w", stdout);
        std::cout.clear();
    }
    if (need_err) {
        std::freopen("CONOUT$", "w", stderr);
        std::cerr.clear();
    }
}
} // namespace

// The plain main() gets names in the PC's old code page, which loses the letters it does not have.
int wmain(int argc, wchar_t** argv) {
    SetDllDirectoryW(L""); // SDL and drivers load DLLs by name: never from the folder of a ROM the program was opened with
    AttachParentConsoleIfCli(argc);
    std::vector<std::string> arguments;
    for (int i = 0; i < argc; ++i) {
        arguments.push_back(std::filesystem::path(argv[i]).u8string());
    }
    return Main(arguments);
}
#else
int main(int argc, char** argv) {
    return Main({argv, argv + argc});
}
#endif
