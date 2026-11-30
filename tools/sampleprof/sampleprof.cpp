#include <windows.h>
#include <dbghelp.h>
#include <mmsystem.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

struct ModuleInfo {
    uint64_t base = 0;
    uint64_t size = 0;
    std::string name;
};

std::string QuoteArg(const std::string& arg) {
    if (!arg.empty() && arg.find_first_of(" \t\n\v\"") == std::string::npos) {
        return arg;
    }
    std::string out = "\"";
    size_t backslashes = 0;
    for (char c : arg) {
        if (c == '\\') {
            ++backslashes;
        } else if (c == '"') {
            out.append(backslashes * 2 + 1, '\\');
            out.push_back('"');
            backslashes = 0;
        } else {
            out.append(backslashes, '\\');
            out.push_back(c);
            backslashes = 0;
        }
    }
    out.append(backslashes * 2, '\\');
    out.push_back('"');
    return out;
}

void RefreshModules(HANDLE process, std::unordered_set<uint64_t>& loaded_bases, std::vector<ModuleInfo>& modules) {
    HMODULE mods[512];
    DWORD needed = 0;
    if (!EnumProcessModules(process, mods, sizeof(mods), &needed)) {
        return;
    }
    const size_t count = std::min<size_t>(needed / sizeof(HMODULE), std::size(mods));
    for (size_t i = 0; i < count; ++i) {
        MODULEINFO mi{};
        if (!GetModuleInformation(process, mods[i], &mi, sizeof(mi))) {
            continue;
        }
        const uint64_t base = reinterpret_cast<uint64_t>(mi.lpBaseOfDll);
        if (!loaded_bases.insert(base).second) {
            continue;
        }
        char path[MAX_PATH] = {};
        if (GetModuleFileNameExA(process, mods[i], path, MAX_PATH) == 0) {
            continue;
        }
        SymLoadModuleEx(process, nullptr, path, nullptr, base, mi.SizeOfImage, nullptr, 0);
        ModuleInfo info;
        info.base = base;
        info.size = mi.SizeOfImage;
        info.name = std::filesystem::path(path).filename().string();
        modules.push_back(std::move(info));
    }
}

void RefreshThreads(DWORD pid, std::unordered_map<DWORD, HANDLE>& threads) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return;
    }
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID == pid && threads.find(te.th32ThreadID) == threads.end()) {
                HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
                if (h != nullptr) {
                    threads.emplace(te.th32ThreadID, h);
                }
            }
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
}

std::string Symbolize(HANDLE process, uint64_t addr, const std::vector<ModuleInfo>& modules) {
    alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + MAX_SYM_NAME];
    auto* sym = reinterpret_cast<SYMBOL_INFO*>(buffer);
    std::memset(sym, 0, sizeof(SYMBOL_INFO));
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = MAX_SYM_NAME;

    std::string mod_name;
    uint64_t mod_offset = 0;
    for (const auto& m : modules) {
        if (addr >= m.base && addr < m.base + m.size) {
            mod_name = m.name;
            mod_offset = addr - m.base;
            break;
        }
    }

    DWORD64 displacement = 0;
    if (SymFromAddr(process, addr, &displacement, sym)) {
        if (!mod_name.empty()) {
            return mod_name + "!" + sym->Name;
        }
        return sym->Name;
    }

    std::ostringstream oss;
    if (!mod_name.empty()) {
        oss << mod_name << "+0x" << std::hex << mod_offset;
    } else {
        oss << "0x" << std::hex << addr;
    }
    return oss.str();
}

void WriteRankedTable(
    std::ostream& out,
    const std::unordered_map<std::string, uint64_t>& counts,
    uint64_t total,
    size_t max_rows) {
    std::vector<std::pair<uint64_t, std::string>> ranked;
    ranked.reserve(counts.size());
    for (const auto& [name, count] : counts) {
        ranked.emplace_back(count, name);
    }
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        if (a.first != b.first) {
            return a.first > b.first;
        }
        return a.second < b.second;
    });
    const size_t limit = std::min(max_rows, ranked.size());
    for (size_t i = 0; i < limit; ++i) {
        const double pct = total > 0 ? (100.0 * static_cast<double>(ranked[i].first) / static_cast<double>(total)) : 0.0;
        out << std::setw(7) << ranked[i].first << "  "
            << std::fixed << std::setprecision(2) << std::setw(6) << pct << "%  "
            << ranked[i].second << "\n";
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4 || std::string(argv[2]) != "--") {
        std::cerr << "Usage: sampleprof.exe <out.txt> -- <exe> <args...>\n";
        return 2;
    }

    const std::string out_path = argv[1];
    const std::filesystem::path exe_path = std::filesystem::absolute(argv[3]);
    std::string cmdline;
    for (int i = 3; i < argc; ++i) {
        if (i > 3) {
            cmdline.push_back(' ');
        }
        cmdline += QuoteArg(argv[i]);
    }

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<char> cmd_buf(cmdline.begin(), cmdline.end());
    cmd_buf.push_back('\0');

    if (!CreateProcessA(nullptr, cmd_buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        std::cerr << "CreateProcess failed (error " << GetLastError() << ")\n";
        return 1;
    }

    timeBeginPeriod(1);
    const auto start_time = std::chrono::steady_clock::now();

    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_NO_PROMPTS);
    const std::string sym_search = exe_path.parent_path().string();
    SymInitialize(pi.hProcess, sym_search.c_str(), FALSE);

    std::unordered_set<uint64_t> loaded_bases;
    std::vector<ModuleInfo> modules;
    std::unordered_map<DWORD, HANDLE> threads;
    std::unordered_map<DWORD, std::unordered_map<uint64_t, uint64_t>> thread_rip_counts;
    std::vector<DWORD> thread_order;

    threads.emplace(pi.dwThreadId, pi.hThread);
    thread_order.push_back(pi.dwThreadId);

    uint64_t ticks = 0;
    while (WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT) {
        if (ticks % 10 == 0) {
            RefreshThreads(pi.dwProcessId, threads);
            for (const auto& [tid, _] : threads) {
                if (std::find(thread_order.begin(), thread_order.end(), tid) == thread_order.end()) {
                    thread_order.push_back(tid);
                }
            }
        }
        if (ticks % 50 == 0) {
            RefreshModules(pi.hProcess, loaded_bases, modules);
        }

        std::vector<DWORD> dead_threads;
        for (auto& [tid, hThread] : threads) {
            if (SuspendThread(hThread) == static_cast<DWORD>(-1)) {
                dead_threads.push_back(tid);
                continue;
            }
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(hThread, &ctx)) {
                ++thread_rip_counts[tid][ctx.Rip];
            }
            ResumeThread(hThread);
        }
        for (DWORD tid : dead_threads) {
            if (tid != pi.dwThreadId) {
                CloseHandle(threads[tid]);
            }
            threads.erase(tid);
        }

        ++ticks;
        Sleep(1);
    }

    const auto end_time = std::chrono::steady_clock::now();
    const double elapsed_s = std::chrono::duration<double>(end_time - start_time).count();
    timeEndPeriod(1);

    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);

    // Symbolize all sampled addresses using the modules loaded while the process was alive.
    std::unordered_map<uint64_t, std::string> sym_cache;
    std::unordered_map<std::string, uint64_t> overall_counts;
    uint64_t total_samples = 0;

    std::unordered_map<DWORD, std::unordered_map<std::string, uint64_t>> per_thread_syms;
    std::unordered_map<DWORD, uint64_t> per_thread_totals;

    for (const auto& [tid, rip_map] : thread_rip_counts) {
        for (const auto& [rip, count] : rip_map) {
            auto it = sym_cache.find(rip);
            if (it == sym_cache.end()) {
                it = sym_cache.emplace(rip, Symbolize(pi.hProcess, rip, modules)).first;
            }
            per_thread_syms[tid][it->second] += count;
            per_thread_totals[tid] += count;
            overall_counts[it->second] += count;
            total_samples += count;
        }
    }

    SymCleanup(pi.hProcess);
    for (auto& [tid, hThread] : threads) {
        if (tid != pi.dwThreadId) {
            CloseHandle(hThread);
        }
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    std::ofstream out(out_path);
    if (!out) {
        std::cerr << "Failed to open output file: " << out_path << "\n";
        return 1;
    }

    out << "Command: " << cmdline << "\n";
    out << "Exit code: " << exit_code << "\n";
    out << "Elapsed: " << std::fixed << std::setprecision(3) << elapsed_s << " s\n";
    out << "Sample ticks: " << ticks << ", Total thread samples: " << total_samples << "\n\n";

    out << "=== OVERALL (top 40 of " << overall_counts.size() << " symbols, " << total_samples << " samples) ===\n";
    WriteRankedTable(out, overall_counts, total_samples, 40);

    for (DWORD tid : thread_order) {
        const uint64_t t_total = per_thread_totals[tid];
        if (t_total == 0) {
            continue;
        }
        out << "\n=== THREAD " << tid << (tid == pi.dwThreadId ? " (main)" : "")
            << " (" << t_total << " samples) ===\n";
        WriteRankedTable(out, per_thread_syms[tid], t_total, 40);
    }

    return static_cast<int>(exit_code);
}
