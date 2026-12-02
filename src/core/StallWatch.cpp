#include "core/StallWatch.h"

#include "core/Log.h"

#include <windows.h>
#include <dbghelp.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "dbghelp.lib")

namespace StallWatch {

namespace {

constexpr ULONGLONG kStallMs = 400;   // no turn of the loop for this long = a stall
constexpr DWORD kSampleMs = 100;
constexpr int kFrames = 48;

std::atomic<ULONGLONG> g_beat{ 0 };
HANDLE g_thread = nullptr;            // the loop's thread
DWORD64 g_exeBase = 0, g_exeEnd = 0;
DWORD64 g_userBase = 0, g_userEnd = 0;   // win32u.dll: a thread in there is waiting for a message

using Stack = std::vector<DWORD64>;

void ModuleRange(const wchar_t* name, DWORD64& base, DWORD64& end) {
    const HMODULE module = ::GetModuleHandleW(name);
    if (!module) return;
    const auto* dos = (const IMAGE_DOS_HEADER*)module;
    const auto* nt = (const IMAGE_NT_HEADERS*)((const BYTE*)module + dos->e_lfanew);
    base = (DWORD64)module;
    end = base + nt->OptionalHeader.SizeOfImage;
}

// The loop thread's return addresses, innermost first. Nothing here may take
// a lock the stopped thread could be holding (the heap's above all), so the
// frames are only unwound; their names are looked up after it runs again.
Stack Sample() {
    // A vector growing here would wait for ever on the heap's lock when the stopped
    // thread holds it (the editor hung that way in a bake, 2 Dec 2026).
    DWORD64 frames[kFrames];
    int count = 0;
    if (::SuspendThread(g_thread) == (DWORD)-1) return {};
    CONTEXT context{};
    context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (::GetThreadContext(g_thread, &context)) {
        for (int i = 0; i < kFrames && context.Rip; ++i) {
            frames[count++] = context.Rip;
            DWORD64 image = 0;
            const PRUNTIME_FUNCTION function = ::RtlLookupFunctionEntry(context.Rip, &image, nullptr);
            if (!function) {
                // A leaf: the return address is on top of the stack.
                if (::IsBadReadPtr((const void*)context.Rsp, 8)) break;
                context.Rip = *(const DWORD64*)context.Rsp;
                context.Rsp += 8;
                continue;
            }
            void* handlerData = nullptr;
            DWORD64 establisher = 0;
            ::RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip, function, &context, &handlerData, &establisher,
                               nullptr);
        }
    }
    ::ResumeThread(g_thread);
    return Stack(frames, frames + count);
}

std::string Name(DWORD64 address) {
    char buffer[sizeof(SYMBOL_INFO) + 256] = {};
    auto* symbol = (SYMBOL_INFO*)buffer;
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = 255;
    DWORD64 displacement = 0;
    if (!::SymFromAddr(::GetCurrentProcess(), address, &displacement, symbol)) {
        char raw[32];
        sprintf_s(raw, "+0x%llX", address - g_exeBase);
        return raw;
    }
    std::string name = symbol->Name;
    IMAGEHLP_LINE64 line{};
    line.SizeOfStruct = sizeof(line);
    DWORD column = 0;
    if (::SymGetLineFromAddr64(::GetCurrentProcess(), address, &column, &line)) name += ":" + std::to_string(line.LineNumber);
    return name;
}

// The stack as the editor's own functions, innermost first, at most `depth`.
std::string Describe(const Stack& stack, size_t depth) {
    std::string text;
    size_t shown = 0;
    for (const DWORD64 address : stack) {
        if (address < g_exeBase || address >= g_exeEnd) continue;
        const std::string name = Name(address);
        // The run-time library's own frames say nothing about the editor.
        if (name.rfind("std::", 0) == 0 || name.rfind("mem", 0) == 0 || name.rfind("_", 0) == 0 ||
            name.rfind("operator ", 0) == 0)
            continue;
        if (!text.empty()) text += " < ";
        text += name;
        if (++shown == depth) break;
    }
    return text.empty() ? "(outside the editor's code)" : text;
}

void Watch() {
    bool symbols = false;
    ULONGLONG stalledSince = 0;
    std::map<Stack, int> seen;          // keyed by the editor's own frames
    int samples = 0;
    for (;;) {
        ::Sleep(kSampleMs);
        const ULONGLONG now = ::GetTickCount64();
        const ULONGLONG beat = g_beat.load(std::memory_order_relaxed);
        if (now - beat < kStallMs) {
            if (stalledSince && samples) {
                if (!symbols) {
                    ::SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
                    ::SymInitialize(::GetCurrentProcess(), nullptr, TRUE);
                    symbols = true;
                }
                // By the editor's function the thread was in (whatever the line), with its commonest way there.
                struct Spot { int count = 0, most = 0; const Stack* example = nullptr; };
                std::map<std::string, Spot> spots;
                for (const auto& [stack, count] : seen) {
                    std::string leaf = Describe(stack, 1);
                    leaf = leaf.substr(0, leaf.rfind(':'));
                    Spot& spot = spots[leaf];
                    spot.count += count;
                    if (count > spot.most) { spot.most = count; spot.example = &stack; }
                }
                std::vector<const Spot*> order;
                for (const auto& [leaf, spot] : spots) order.push_back(&spot);
                std::sort(order.begin(), order.end(), [](const Spot* a, const Spot* b) { return a->count > b->count; });
                LOG_WARN("stall: the window did not answer for %.1f s (%d samples)", (beat - stalledSince) / 1000.0, samples);
                for (size_t i = 0; i < order.size() && i < 8 && order[i]->count * 100 >= samples * 2; ++i)
                    LOG_WARN("stall:   %3d%%  %s", order[i]->count * 100 / samples, Describe(*order[i]->example, 6).c_str());
            }
            stalledSince = 0;
            seen.clear();
            samples = 0;
            continue;
        }
        if (!stalledSince) stalledSince = beat;
        Stack stack = Sample();
        if (stack.empty()) continue;
        // Waiting for a message (a menu, a dialog, a box asking something): not a stall.
        if (stack.front() >= g_userBase && stack.front() < g_userEnd) continue;
        Stack own;
        for (const DWORD64 address : stack)
            if (address >= g_exeBase && address < g_exeEnd && own.size() < 10) own.push_back(address);
        ++seen[own];
        ++samples;
    }
}

} // namespace

void Start() {
    if (g_thread) return;
    ::DuplicateHandle(::GetCurrentProcess(), ::GetCurrentThread(), ::GetCurrentProcess(), &g_thread, 0, FALSE,
                      DUPLICATE_SAME_ACCESS);
    ModuleRange(nullptr, g_exeBase, g_exeEnd);
    ModuleRange(L"win32u.dll", g_userBase, g_userEnd);
    Beat();
    std::thread(Watch).detach();
}

void Beat() { g_beat.store(::GetTickCount64(), std::memory_order_relaxed); }

} // namespace StallWatch
