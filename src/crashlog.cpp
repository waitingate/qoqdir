#include "crashlog.h"

#include "folder.h"

#include <string>
#include "version.h"

#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iterator>

#define PSAPI_VERSION 2   // K32GetMappedFileNameW from kernel32, not psapi.dll
#include <psapi.h>

// Spec 4.10: an internal bug stops the program and %TEMP%\qoqdir-crash.log says why. Hooks: CPU faults
// (onCrash), failed _GLIBCXX_ASSERTIONS checks and the standard library's errors (at the bottom: the program is built
// without exceptions) and abort() (onAbort). Lines are built in stack buffers and written with Win32 calls: the heap
// may be what broke. Addresses are exe offsets (ASLR);
// to name one, use the debug copy release.ps1 keeps: addr2line -e qoqdir-<version>-debug.exe 0x140000000+offset

namespace {

// Room for a %TEMP% longer than MAX_PATH (the manifest allows long paths), but not the full 32 K: with
// -fdata-sections a zeroed array lands in .data here, so every element of it is a byte in the exe.
wchar_t logPath[2048];
const char* exeBase = nullptr;
SIZE_T exeSize = 0;
bool logged = false;

// The C runtime's own printf (Windows' UCRT), by its name: the C++ headers point snprintf at MinGW's copy of one, which
// with its number conversions was 25 KB of the exe for these few lines alone.
int vformatTo(char* out, size_t size, const char* pattern, va_list args) {
    return __stdio_common_vsprintf(_CRT_INTERNAL_PRINTF_STANDARD_SNPRINTF_BEHAVIOR, out, size, pattern, nullptr, args);
}
[[gnu::format(gnu_printf, 3, 4)]] int formatTo(char* out, size_t size, const char* pattern, ...) {
    va_list args;
    va_start(args, pattern);
    int n = vformatTo(out, size, pattern, args);
    va_end(args);
    return n;
}

// "exe+0x1234" for an address in the exe; "0x... (outside the exe)" for one in a system DLL or a shell extension.
const char* describe(const void* p, char* out, size_t size) {
    auto a = static_cast<const char*>(p);
    if (a >= exeBase && a < exeBase + exeSize)
        formatTo(out, size, "exe+0x%llx", static_cast<unsigned long long>(a - exeBase));
    else
        formatTo(out, size, "0x%llx (outside the exe)", reinterpret_cast<unsigned long long>(p));
    return out;
}

void writeLine(const char* what) {
    // Share writes too, so two processes appending at once (two windows hung on the same server) don't lose a line
    // to a sharing violation; open the link itself, not a target it was pointed at, so an appended line can't be
    // redirected into another file.
    HANDLE f = CreateFileW(logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    char line[1200];
    int n = formatTo(line, sizeof line, "%04u-%02u-%02u %02u:%02u:%02u  v" QOQDIR_VERSION "  %s\r\n", t.wYear,
                     t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, what);
    DWORD written = 0;
    if (n > 0) WriteFile(f, line, DWORD(n < int(sizeof line) ? n : int(sizeof line) - 1), &written, nullptr);
    CloseHandle(f);
}

void logCrash(const char* what) {
    if (logged) return;   // a failed assertion is logged with its text; the abort() it leads to adds nothing
    logged = true;
    writeLine(what);
}

LONG WINAPI onCrash(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD* r = e->ExceptionRecord;
    char at[64], what[128];
    formatTo(what, sizeof what, "Exception 0x%08lX  [%s]", static_cast<unsigned long>(r->ExceptionCode),
             describe(r->ExceptionAddress, at, sizeof at));
    logCrash(what);
    return EXCEPTION_EXECUTE_HANDLER;   // ends the process without Windows' own error window
}

void onAbort(int) {
    logCrash("abort() was called");
    // Exit 3, as msvcrt's abort() does; the UCRT's would __fastfail with a false "stack buffer overrun" report.
    TerminateProcess(GetCurrentProcess(), 3);
}

#ifdef __GLIBCXX__
// What an exception nothing caught would have been: its type and message, then abort() as the library would.
[[noreturn]] void uncaught(const char* type, const char* message) {
    char what[1024];
    formatTo(what, sizeof what, "Uncaught %s: %s", type, message);
    logCrash(what);
    abort();
}
#endif

// ---------------------------------------------------------------- hangs

HWND g_watched = nullptr;
DWORD g_windowThread = 0;

// The image (the exe or a DLL) an address lies in: its base, or null outside any. From the memory manager, since
// the loader's lock may be held by the very thread that is stopped (a shell extension stuck in a DLL load).
char* imageBase(DWORD64 pc) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<void*>(pc), &mbi, sizeof mbi) || mbi.Type != MEM_IMAGE) return nullptr;
    return static_cast<char*>(mbi.AllocationBase);
}

// One frame as "exe+0x1234" or "name.dll+0x1234" (the bare address when it is in no module). GetModuleHandleEx
// would name the module but takes the loader lock, and then no line would ever be written.
const char* frameText(DWORD64 pc, char* out, size_t size) {
    char* base = imageBase(pc);
    if (!base) {
        formatTo(out, size, "0x%llx", static_cast<unsigned long long>(pc));
        return out;
    }
    auto offset = static_cast<unsigned long long>(pc - reinterpret_cast<DWORD64>(base));
    if (base == exeBase) {
        formatTo(out, size, "exe+0x%llx", offset);
        return out;
    }
    wchar_t path[MAX_PATH] = {};   // "\Device\HarddiskVolume2\Windows\System32\shell32.dll"
    K32GetMappedFileNameW(GetCurrentProcess(), base, path, MAX_PATH);
    return moduleFrameText(path, offset, out, size);
}

// The unwind entry for pc, from its module's own exception table. RtlLookupFunctionEntry would do this, but it takes
// the loader's table lock: a thread stopped while the loader holds it (a DLL being mapped) would never be resumed.
RUNTIME_FUNCTION* functionEntry(DWORD64 pc, DWORD64* base) {
    char* image = imageBase(pc);
    if (!image) return nullptr;
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(image + reinterpret_cast<const IMAGE_DOS_HEADER*>(image)->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    auto table = reinterpret_cast<RUNTIME_FUNCTION*>(image + dir.VirtualAddress);
    DWORD rva = DWORD(pc - reinterpret_cast<DWORD64>(image));
    for (size_t lo = 0, hi = dir.Size / sizeof(RUNTIME_FUNCTION); lo < hi;) {
        size_t mid = (lo + hi) / 2;
        if (rva < table[mid].BeginAddress) hi = mid;
        else if (rva >= table[mid].EndAddress) lo = mid + 1;
        else {
            *base = reinterpret_cast<DWORD64>(image);
            RUNTIME_FUNCTION* f = &table[mid];
            return f->UnwindData & 1 ? reinterpret_cast<RUNTIME_FUNCTION*>(image + (f->UnwindData & ~1u)) : f;   // indirect
        }
    }
    return nullptr;
}

// The return addresses on a thread's stack, innermost first, while it is stopped: its registers are read and the
// frames walked from the modules' own unwind tables (nothing that takes a lock runs meanwhile). The one rule that
// keeps the walk safe: every pointer it reads through lies in the committed stack around Rsp, which is readable in
// this process. One outside it means a wrong unwind entry (an address that landed in a stranger's code), and a fault
// here would end a program whose window was merely slow (4.10). The other two stops only spare the log a tail of noise.
int walkStack(DWORD thread, DWORD64 (&frames)[24]) {
    int count = 0;
    HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, thread);
    if (!t) return 0;
    if (SuspendThread(t) != DWORD(-1)) {
        CONTEXT c{};
        c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        MEMORY_BASIC_INFORMATION stack{};
        DWORD64 lo = 0, hi = 0;
        if (GetThreadContext(t, &c) && VirtualQuery(reinterpret_cast<void*>(c.Rsp), &stack, sizeof stack) &&
            stack.State == MEM_COMMIT && !(stack.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
            lo = reinterpret_cast<DWORD64>(stack.BaseAddress);
            hi = lo + stack.RegionSize;
        }
        // Not p + 8 <= hi: a register can hold anything (-1, say), and the sum would wrap round.
        auto onStack = [&](DWORD64 p) { return p >= lo && p < hi && hi - p >= 8; };
        while (count < 24 && c.Rip && onStack(c.Rsp)) {
            frames[count++] = c.Rip;
            DWORD64 base = 0, rsp = c.Rsp;
            RUNTIME_FUNCTION* fn = functionEntry(c.Rip, &base);
            if (!fn) {
                // Only the innermost frame can be a leaf, and only inside an image: code in no module (a shell
                // extension's JIT) has no unwind table, so taking [Rsp] as a return address could read off the
                // stack and fault the watch thread, ending a program whose window was merely slow (4.10).
                if (count > 1 || !imageBase(c.Rip)) break;
                c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
                c.Rsp += 8;
                continue;
            }
            // UNWIND_INFO's 4th byte: the frame register (0: none) and its offset; the unwinder reads through it.
            int frameReg = reinterpret_cast<const BYTE*>(base + fn->UnwindData)[3] & 0xF;
            if (frameReg && !onStack((&c.Rax)[frameReg])) break;   // Rax, Rcx, Rdx, Rbx, Rsp, Rbp, ... in order
            void* handler = nullptr;
            DWORD64 frameBase = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fn, &c, &handler, &frameBase, nullptr);
            if (c.Rsp <= rsp) break;   // not moving up: lost too
        }
        ResumeThread(t);
    }
    CloseHandle(t);
    return count;
}

// Every second: once the window is hung, where its thread is, once per hang. The frames are named after the thread
// runs again. The first look comes a second after the window is made, with its message loop running: Windows counts
// the time since the thread last asked for a message, which at the window's making holds all it did before (clearing
// a stopped self-test's 20,000 files, a settings file on a stick that has to spin up), and called it not responding.
DWORD WINAPI hangWatch(void*) {
    ULONG guard = 64 * 1024;   // room for onCrash's line should this thread overflow its stack (as the main one has)
    SetThreadStackGuarantee(&guard);
    bool said = false;
    for (Sleep(1000);; Sleep(1000)) {
        if (!IsWindow(g_watched)) return 0;
        if (!IsHungAppWindow(g_watched)) {
            said = false;
            continue;
        }
        if (said) continue;
        said = true;
        DWORD64 frames[24];
        int count = walkStack(g_windowThread, frames);
        char line[1200];
        int n = formatTo(line, sizeof line, "Not responding for 5 s; the window thread is at");
        for (int i = 0; i < count && n < int(sizeof line) - 100; ++i) {
            char frame[300];
            n += formatTo(line + n, sizeof line - size_t(n), "%s %s", i ? " <" : "", frameText(frames[i], frame, sizeof frame));
        }
        writeLine(line);
    }
}

}  // namespace

void crashLogIn(const std::wstring& dir) {
    lstrcpynW(logPath, joinPath(dir, toLower(kAppName) + L"-crash.log").c_str(), int(std::size(logPath)));
}

const char* moduleFrameText(const wchar_t* path, unsigned long long offset, char* out, size_t size) {
    const wchar_t* name = wcsrchr(path, L'\\');
    // In UTF-8, as the log's other text, into a buffer on the stack: the heap may be what broke.
    char utf8[MAX_PATH * 3] = {};
    WideCharToMultiByte(CP_UTF8, 0, name ? name + 1 : path, -1, utf8, int(sizeof utf8), nullptr, nullptr);
    formatTo(out, size, "%s+0x%llx", utf8, offset);
    return out;
}

void watchForHangs(HWND window) {
    g_watched = window;
    g_windowThread = GetCurrentThreadId();
    if (HANDLE t = CreateThread(nullptr, 0, hangWatch, nullptr, 0, nullptr)) CloseHandle(t);
}

void installCrashLog() {
    GetTempPathW(DWORD(std::size(logPath)), logPath);   // the folder first, then the file in it
    crashLogIn(logPath);
    exeBase = reinterpret_cast<const char*>(GetModuleHandleW(nullptr));
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exeBase);
    exeSize = reinterpret_cast<const IMAGE_NT_HEADERS*>(exeBase + dos->e_lfanew)->OptionalHeader.SizeOfImage;
    ULONG guard = 64 * 1024;   // after a stack overflow the filter runs on what is left of the stack: keep room
    SetThreadStackGuarantee(&guard);
    SetUnhandledExceptionFilter(onCrash);
    signal(SIGABRT, onAbort);
    _set_error_mode(_OUT_TO_STDERR);   // or msvcrt's abort() first shows a "Microsoft Visual C++ Runtime Library" box
}

// libstdc++ calls this when a _GLIBCXX_ASSERTIONS check fails. Its own writes to a stderr a windowed program
// lacks; this one logs the check, then stops. (Defined here, it replaces the library's in the static link.) Clang's
// libc++, which the AddressSanitizer build uses, has no such call.
#ifdef __GLIBCXX__
void std::__glibcxx_assert_fail(const char* file, int line, const char* function, const char* condition) noexcept {
    char at[64], what[1024];
    formatTo(what, sizeof what, "%s:%d: %s: Assertion '%s' failed  [%s]", file, line, function, condition,
             describe(__builtin_return_address(0), at, sizeof at));
    logCrash(what);
    abort();
}

// Without exceptions, libstdc++ calls these where it would throw. Its own throw anyway, which links in the whole
// exception runtime (~150 KB of the exe: the type-name demangler, a second string type, emulated thread-local
// storage and winpthreads with it). These log what would have been thrown, as an uncaught exception, and stop.
void std::__throw_bad_alloc() { uncaught("std::bad_alloc", "std::bad_alloc"); }
void std::__throw_bad_array_new_length() { uncaught("std::bad_array_new_length", "std::bad_array_new_length"); }
void std::__throw_bad_function_call() { uncaught("std::bad_function_call", "bad_function_call"); }
void std::__throw_length_error(const char* s) { uncaught("std::length_error", s); }
void std::__throw_logic_error(const char* s) { uncaught("std::logic_error", s); }
void std::__throw_invalid_argument(const char* s) { uncaught("std::invalid_argument", s); }
void std::__throw_out_of_range(const char* s) { uncaught("std::out_of_range", s); }
void std::__throw_system_error(int error) {   // std::thread's, which the self-test uses
    char message[32];
    formatTo(message, sizeof message, "error %d", error);
    uncaught("std::system_error", message);
}
void std::__throw_out_of_range_fmt(const char* format, ...) {
    char message[512];
    va_list args;
    va_start(args, format);
    vformatTo(message, sizeof message, format, args);
    va_end(args);
    uncaught("std::out_of_range", message);
}
void __gnu_cxx::__verbose_terminate_handler() {   // the library's would name a type with its demangler
    logCrash("terminate() was called");
    abort();
}

// The library's operator new throws std::bad_alloc itself, and its nothrow one (std::stable_sort's buffer) catches
// it: either would bring the exception runtime back.
void* operator new(std::size_t size) {
    if (void* p = malloc(size ? size : 1)) return p;
    std::__throw_bad_alloc();
}
void* operator new[](std::size_t size) { return operator new(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept { return malloc(size ? size : 1); }
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept { return malloc(size ? size : 1); }
void operator delete(void* p) noexcept { free(p); }
void operator delete[](void* p) noexcept { free(p); }
void operator delete(void* p, std::size_t) noexcept { free(p); }
void operator delete[](void* p, std::size_t) noexcept { free(p); }
#endif

// Clang's library, which the AddressSanitizer build uses, calls this where it would throw: logged the same way, on
// one line.
#ifdef _LIBCPP_VERSION
void std::__libcpp_verbose_abort(const char* format, ...) noexcept {
    char what[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(what, sizeof what, format, args);
    va_end(args);
    for (char* c = what; *c; ++c)
        if (*c == '\n' || *c == '\r') *c = ' ';
    logCrash(what);
    abort();
}
#endif
