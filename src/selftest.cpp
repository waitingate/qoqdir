// "qoqdir-test.exe --selftest": a scripted run of the real app. Keys go straight to App::onKey, never to
// other windows. Only qoqdir-test.exe links this file in; users get qoqdir.exe without it.

#include "app.h"
#include "parts.h"

#include "crashlog.h"

#include <dbt.h>
#include <initguid.h>
#include <oleacc.h>
#include <psapi.h>
#include <richedit.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <set>
#include <thread>

struct App::SelfTest {
    struct Step {
        std::wstring name;
        std::function<void()> act;
        std::function<bool()> done;
        ULONGLONG timeoutMs = 5000;
        bool whileLoading = false;   // start without waiting for the current folder load to finish
        bool copies = false;         // puts files on the clipboard: done again while they aren't there (selfTestTick)
    };
    std::vector<Step> steps;
    size_t index = 0;
    bool started = false, busy = false;
    bool minimizedHere = false;   // the window minimized by a step, not by someone at the PC (selfTestTick)
    ULONGLONG startTick = 0;
    ULONGLONG heldTick = 0;   // since when only a folder load still out has held the next step back
    std::wstring dir, logPath, note;
    int failures = 0;
    std::set<std::wstring> subBefore;   // what `sub` held before the paste step, so anything else can be named
    // When each step began (local time, as the crash log has it, in 100 ns units): a hang line names its step.
    std::vector<std::pair<ULONGLONG, std::wstring>> began;
};

namespace {

constexpr wchar_t kProbe[] = L"qoqdir-probe.exe";   // this exe under another name is what a step starts (launchProbe)

std::wstring testRoot() {
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    GetLongPathNameW(temp, temp, MAX_PATH);   // paths Windows hands back (shortcut targets) are long: never RUNNER~1
    return joinPath(temp, toLower(kAppName) + L"-selftest");
}

// There while the paste step hasn't seen that its paste brought the test's own file and nothing else. It may have
// brought someone's files instead (7.2), so the test folder is not deleted, by this run or the next.
std::wstring pasteMark(const std::wstring& root) { return root + L".pasting"; }

// The probe's window procedure when it faults as a shell extension may: inside a DLL, called from here.
LRESULT CALLBACK faultingProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg != WM_APP) return DefWindowProcW(window, msg, wp, lp);
    auto strlenIn = reinterpret_cast<size_t (*)(const char*)>(
        reinterpret_cast<void (*)()>(GetProcAddress(LoadLibraryW(L"msvcrt.dll"), "strlen")));
    return LRESULT(strlenIn(nullptr));   // the fault, inside msvcrt.dll
}

void writeFile(const std::wstring& p, const std::string& text = "x") {
    HANDLE f = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(f, text.data(), DWORD(text.size()), &written, nullptr);
    CloseHandle(f);
}

// A bitmap as big as a window's client area (rc), to draw the window into (print) and read it back (at): freed as it
// goes, also on a step's early return.
struct Canvas {
    HWND of;
    RECT rc{};
    HDC screen = nullptr, dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ old = nullptr;
    explicit Canvas(HWND h) : of(h), screen(GetDC(h)), dc(CreateCompatibleDC(screen)) {
        GetClientRect(h, &rc);
        bitmap = CreateCompatibleBitmap(screen, rc.right, rc.bottom);
        old = SelectObject(dc, bitmap);
    }
    ~Canvas() {
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
        ReleaseDC(of, screen);
    }
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;
    void print(UINT what = PRF_CLIENT | PRF_ERASEBKGND) const {
        SendMessageW(of, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), what);
    }
    COLORREF at(int x, int y) const { return GetPixel(dc, x, y); }
};

// A colour as "r,g,b", as a step's note says it.
std::wstring rgbText(COLORREF c) {
    return std::to_wstring(GetRValue(c)) + L"," + std::to_wstring(GetGValue(c)) + L"," + std::to_wstring(GetBValue(c));
}

std::string fileText(const std::wstring& p) {
    std::string text;
    if (FILE* f = _wfopen(p.c_str(), L"rb")) {
        char part[4096];
        while (size_t n = fread(part, 1, sizeof part, f)) text.append(part, n);
        fclose(f);
    }
    return text;
}

// A text's UTF-16 units, four hex digits each: so a lone surrogate, which UTF-8 can't hold, shows as it is.
std::string unitsInHex(const std::wstring& text) {
    std::string hex;
    for (wchar_t c : text)
        for (int shift = 12; shift >= 0; shift -= 4) hex += "0123456789ABCDEF"[(c >> shift) & 15];
    return hex;
}

// Through "\\?\", where each name is itself: one that ends in a period or a blank, or a device's (CON), which a run
// that stopped halfway can leave, goes too (5.4).
void deleteTree(const std::wstring& dir) {
    const std::wstring named = dir.starts_with(L"\\\\") ? dir : L"\\\\?\\" + dir;
    Listing l = listFolder(named, true);
    for (const Item& it : l.items) {
        std::wstring p = joinPath(named, it.name);
        // Read-only is the one attribute that stops DeleteFileW and RemoveDirectoryW.
        if (it.attrs & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!it.isDir()) DeleteFileW(p.c_str());
        else if (it.attrs & FILE_ATTRIBUTE_REPARSE_POINT) RemoveDirectoryW(p.c_str());   // a junction: never followed
        else if (!RemoveDirectoryW(p.c_str())) deleteTree(p);   // an empty folder goes without being listed
    }
    RemoveDirectoryW(named.c_str());
}

std::vector<std::wstring> clipboardFiles() {
    std::vector<std::wstring> files;
    if (!OpenClipboard(nullptr)) return files;
    if (HANDLE data = GetClipboardData(CF_HDROP)) {
        // The names one after another, read straight: DragQueryFileW(i) starts from the first name each time, which
        // took 9 s for 10,000 (and the window showed "not responding").
        auto* drop = static_cast<const DROPFILES*>(GlobalLock(data));
        if (drop && drop->fWide)
            for (auto* p = reinterpret_cast<const wchar_t*>(reinterpret_cast<const char*>(drop) + drop->pFiles); *p;
                 p += wcslen(p) + 1)
                files.emplace_back(p);
        GlobalUnlock(data);
    }
    CloseClipboard();
    return files;
}

std::wstring clipboardText() {   // empty when the clipboard holds no text
    std::wstring text;
    if (!OpenClipboard(nullptr)) return text;
    if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
        if (auto* p = static_cast<const wchar_t*>(GlobalLock(data))) {
            text = p;
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    return text;
}

// A shortcut's fields besides its target, as its Properties show them; flags: SLDF_RUNAS_USER and such.
struct LinkFields {
    const wchar_t* args = nullptr;
    const wchar_t* in = nullptr;   // Start in
    int show = 0;
    WORD hotkey = 0;
    DWORD flags = 0;
};

void makeShortcut(const std::wstring& lnk, const std::wstring& target, const LinkFields& more = {}) {
    Com<IShellLinkW> link;   // target "": This PC, which has no path
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.put()))))
        return;
    if (!target.empty()) link->SetPath(target.c_str());
    else if (Pidl pc = pidlFromPath(target)) link->SetIDList(pc.get());
    if (more.args) link->SetArguments(more.args);
    if (more.in) link->SetWorkingDirectory(more.in);
    if (more.show) link->SetShowCmd(more.show);
    if (more.hotkey) link->SetHotkey(more.hotkey);
    DWORD had = 0;
    Com<IShellLinkDataList> data = link.as<IShellLinkDataList>();
    if (data && more.flags && SUCCEEDED(data->GetFlags(&had))) data->SetFlags(had | more.flags);
    if (Com<IPersistFile> file = link.as<IPersistFile>()) file->Save(lnk.c_str(), TRUE);
}

// A shortcut to a folder on a server, written byte by byte: saved through Windows, it would ask that server first (11 s
// for one that is off). A header that says folder, then the target's item IDs, made without asking (MS-SHLLINK).
void writeServerShortcut(const std::wstring& lnk, const std::wstring& folder) {
    Pidl target(SHSimpleIDListFromPath(folder.c_str()));
    if (!target) return;
    std::string bytes(0x4C, '\0');
    auto put = [&](size_t at, DWORD value) { memcpy(&bytes[at], &value, 4); };
    put(0, 0x4C);
    memcpy(&bytes[4], &CLSID_ShellLink, 16);
    put(0x14, 0x81);   // item IDs follow; Unicode
    put(0x18, FILE_ATTRIBUTE_DIRECTORY);
    put(0x3C, SW_SHOWNORMAL);
    WORD size = WORD(ILGetSize(target.get()));
    bytes.append(reinterpret_cast<const char*>(&size), 2).append(reinterpret_cast<const char*>(target.get()), size);
    writeFile(lnk, bytes.append(4, '\0'));   // and no more
}

// The self-test's tick: one step of Windows' clock (15.6 ms). Each step costs a tick at least, and a step that waits is
// looked at once a tick; Windows rounds a longer interval up to whole steps of its clock.
constexpr UINT kTickMs = 16;

// How long a step waits on Windows to tell of a change (a folder watch's notice): a busy PC made one come after
// 5 s. Such a step passes as soon as it comes, so on a quiet PC this costs nothing.
constexpr ULONGLONG kNoticeMs = 20000;

double nowMs() {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) * 1000.0 / double(f.QuadPart);
}

// The longest a thread that wakes every few ms went without running since the last call, beyond its own sleep: time
// the whole process waited for the CPU on a busy PC, which a step that times the window must not count as the
// window's. On a quiet PC it is nothing. The first call starts that thread (the window's thread calls it).
double starvedMs() {
    static std::atomic<long long> longestUs{0};
    static bool started = false;
    if (!started) {
        started = true;
        std::thread([] {
            for (double last = nowMs();;) {
                Sleep(5);
                double now = nowMs();
                long long gap = static_cast<long long>((now - last) * 1000), seen = longestUs.load();
                while (gap > seen && !longestUs.compare_exchange_weak(seen, gap)) {}
                last = now;
            }
        }).detach();
    }
    return std::max(0.0, double(longestUs.exchange(0)) / 1000 - 20);   // its sleep, which the clock rounds up to 16 ms
}

// A file with these bytes, last written at that time: a copy or a move must keep both.
void writeDated(const std::wstring& p, const std::string& bytes, FILETIME written) {
    writeFile(p, bytes);
    HANDLE f = CreateFileW(p.c_str(), FILE_WRITE_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    SetFileTime(f, nullptr, nullptr, &written);
    CloseHandle(f);
}

// Whether the file at p is there with exactly these bytes and that time of its last write.
bool sameOnDisk(const std::wstring& p, const std::string& bytes, FILETIME written) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    return GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a) &&
           CompareFileTime(&a.ftLastWriteTime, &written) == 0 && fileText(p) == bytes;
}

// A junction at 'link' (made here) to the folder 'target', as mklink /J makes one. Its reparse data: the tag, the data's
// length and a reserved word, then the two names' offsets and lengths in bytes, then the names, each with a zero after
// it: the target as Windows' own path ("\??\C:\...") and as shown.
bool makeJunction(const std::wstring& link, const std::wstring& target) {
    if (!CreateDirectoryW(link.c_str(), nullptr)) return false;
    HANDLE h = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const std::wstring nt = L"\\??\\" + target, names = nt + L'\0' + target + L'\0';
    const DWORD tag = IO_REPARSE_TAG_MOUNT_POINT;
    const WORD fields[6] = {WORD(8 + names.size() * 2), 0, 0, WORD(nt.size() * 2), WORD((nt.size() + 1) * 2),
                            WORD(target.size() * 2)};
    std::vector<char> data(16 + names.size() * 2);
    memcpy(data.data(), &tag, 4);
    memcpy(data.data() + 4, fields, sizeof fields);
    memcpy(data.data() + 16, names.data(), names.size() * 2);
    DWORD done = 0;
    bool made = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, data.data(), DWORD(data.size()), nullptr, 0, &done, nullptr);
    CloseHandle(h);
    return made;
}

// The size Windows wrote down for a file it put in its drive's Recycle Bin at 'since' or later, or -1 if the bin holds
// no such file of that path. Each deleted item has a record there ($I...): a version, the size, the time of the
// delete, then the path it had. The bin of the user running this is the one folder in $Recycle.Bin that can be read.
long long binnedSize(const std::wstring& path, FILETIME since) {
    if (path.size() < 3 || path[1] != L':') return -1;
    const std::wstring bins = path.substr(0, 3) + L"$Recycle.Bin";
    for (const Item& user : listFolder(bins, true).items) {
        std::wstring bin = joinPath(bins, user.name);
        for (const Item& it : listFolder(bin, true).items) {
            if (!it.name.starts_with(L"$I")) continue;
            std::string rec = fileText(joinPath(bin, it.name));
            if (rec.size() < 28) continue;
            long long version = 0, size = 0;
            FILETIME when{};
            memcpy(&version, rec.data(), 8);
            memcpy(&size, rec.data() + 8, 8);
            memcpy(&when, rec.data() + 16, 8);
            std::wstring was;
            if (version == 2) {   // Windows 10 and later: the path's length, then the path
                uint32_t chars = 0;
                memcpy(&chars, rec.data() + 24, 4);
                if (chars > 0 && rec.size() >= 28 + size_t(chars) * 2) {
                    was.resize(chars - 1);
                    memcpy(was.data(), rec.data() + 28, was.size() * 2);
                }
            }
            if (!was.empty() && samePath(was, path) && CompareFileTime(&when, &since) >= 0) return size;
        }
    }
    return -1;
}

}  // namespace

std::wstring App::prepareSelfTest() {
    const ULONGLONG began = GetTickCount64();
    std::wstring root = testRoot(), mark = pasteMark(root);
    if (exists(mark)) {
        // The last run's paste may have brought in someone's files: its folder moves aside, whole. While that fails
        // (a copy may still be writing there) it stays, and this run doesn't start.
        bool moved = !exists(root);
        for (int n = 1; n <= 99 && !moved; ++n)
            moved = MoveFileW(root.c_str(), (root + L" kept" + (n == 1 ? L"" : L" " + std::to_wstring(n))).c_str());
        if (!moved) {
            writeFile(root + L".log", "the last run's paste may have brought in files that aren't the test's, and its "
                                      "folder can't be moved aside yet: this run doesn't start\n");
            ExitProcess(1);
        }
        DeleteFileW(mark.c_str());
    }
    deleteTree(root);
    // What a run that stopped left beside it.
    for (const wchar_t* beside : {L"-many", L"-race", L"-icons", L"-stale", L"-named", L"-linked", L"-ends", L"-gone", L"-late",
                                  L"-big", L"-inner"})
        deleteTree(root + beside);
    // And a drive letter it made for a folder of the test, as subst does: Windows keeps it until the user signs out.
    for (wchar_t d = L'A'; d <= L'Z'; ++d) {
        const wchar_t letter[] = {d, L':', 0};
        wchar_t target[1024] = {};
        if (QueryDosDeviceW(letter, target, 1024) && std::wstring(target).find(root) != std::wstring::npos)
            DefineDosDeviceW(DDD_REMOVE_DEFINITION | DDD_NO_BROADCAST_SYSTEM, letter, nullptr);
    }
    DeleteFileW((root + L"-notes.txt").c_str());   // the notes start empty (5.12)
    CreateDirectoryW(root.c_str(), nullptr);
    CreateDirectoryW(joinPath(root, L"sub").c_str(), nullptr);
    for (const wchar_t* name : {L"file1.txt", L"file2.txt", L"file10.txt", L"\u5831\u544A.pdf"})
        writeFile(joinPath(root, name));
    crashLogIn(root);   // a crash or hang from here on is logged in the test's folder
    // The test's 10,000 files and 10,000 subfolders are made in this wait, beside the test folder, and moved in when
    // their steps come: made then, they took 6 to 7 s of the run.
    std::thread files([big = root + L"-big"] {
        CreateDirectoryW(big.c_str(), nullptr);
        for (int i = 0; i < 10000; ++i) writeFile(big + L"\\item " + std::to_wstring(i) + L".dat");
    });
    std::thread folders([inner = root + L"-inner"] {
        CreateDirectoryW(inner.c_str(), nullptr);
        for (int i = 0; i < 10000; ++i) CreateDirectoryW((inner + L"\\" + std::to_wstring(i)).c_str(), nullptr);
    });
    // A start that takes over 5 s before its window, as clearing a stopped run's 20,000 files and folders can, or a
    // settings file on a stick that has to spin up: every run takes 6 s here, so that its first steps show the window
    // is judged from its message loop on, not called "not responding" for the time before it was made (4.10).
    while (GetTickCount64() - began < 6000) Sleep(50);
    files.join();
    folders.join();
    return root;
}

// What a step starts through Windows, in place of a program with a window: this exe under another name. It says how it
// was started, in a file beside it, and ends: its folder, its command line's units in hex (a name can hold a lone
// surrogate) and the command line. Told "fault-in-a-dll", it faults instead, in its window procedure inside a DLL,
// with its crash log in the folder it was started in (4.10).
bool App::launchProbe() {
    std::wstring exe = exePath();
    if (leafName(exe) != kProbe) return false;
    wchar_t folder[MAX_PATH] = {};
    GetCurrentDirectoryW(MAX_PATH, folder);
    std::wstring line = GetCommandLineW();
    if (line.ends_with(L" fault-in-a-dll")) {
        installCrashLog();
        crashLogIn(folder);
        SetErrorMode(SEM_NOGPFAULTERRORBOX);   // never Windows' own error window, whatever is logged
        WNDCLASSW c{};
        c.lpfnWndProc = faultingProc;
        c.lpszClassName = L"QoqdirProbe";
        RegisterClassW(&c);
        PostMessageW(CreateWindowExW(0, c.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr),
                     WM_APP, 0, 0);
        for (MSG msg; GetMessageW(&msg, nullptr, 0, 0) > 0;) DispatchMessageW(&msg);
        return true;
    }
    // Third, how it was asked to show and on which monitor, its hotkey, the error mode and environment it was given
    // (FNV-1a of the block), and the shortcut it was started from (STARTF_TITLEISLINKNAME).
    STARTUPINFOW si{};
    GetStartupInfoW(&si);
    uint64_t env = 14695981039346656037ull;
    wchar_t* block = GetEnvironmentStringsW();
    for (const wchar_t* c = block; c && (c[0] || c[1]); ++c) env = (env ^ *c) * 1099511628211ull;
    FreeEnvironmentStringsW(block);
    std::string start = std::to_string(si.dwFlags) + " " + std::to_string(si.wShowWindow) + " " +
                        std::to_string(si.dwFlags & STARTF_USEHOTKEY ? UINT_PTR(si.hStdInput) : 0) + " " +
                        std::to_string(si.dwFlags & 0x400 ? UINT_PTR(si.hStdOutput) : 0) + " " +
                        std::to_string(GetErrorMode()) + " " + std::to_string(env) + " " +
                        toUtf8(si.lpTitle ? si.lpTitle : L"");
    writeFile(exe + L".said", toUtf8(folder) + "\n" + unitsInHex(line) + "\n" + start + "\n" + toUtf8(line));
    // And its command line as a row of a file there only while a step wants it: a line with a code can start it several
    // times at once (5.12), and each start's file would take the place of the last.
    HANDLE runs = CreateFileW((exe + L".runs").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (runs != INVALID_HANDLE_VALUE) {
        std::string row = toUtf8(line) + "\n";
        DWORD n = 0;
        WriteFile(runs, row.data(), DWORD(row.size()), &n, nullptr);
        CloseHandle(runs);
    }
    return true;
}

void App::selfTestKey(WPARAM vk, bool ctrl, bool shift, bool alt) {
    if (onKey({alt ? UINT(WM_SYSKEYDOWN) : UINT(WM_KEYDOWN), vk, GetFocus(), ctrl, shift, alt})) return;
    HWND focus = GetFocus();   // not ours: let the control handle it, as a real key press would
    SendMessageW(focus, WM_KEYDOWN, vk, 0);
    // A real Enter, Esc or Backspace also sends a character (Ctrl+Backspace: 127), if the control is still there.
    if (GetFocus() == focus && (vk == VK_RETURN || vk == VK_ESCAPE || vk == VK_BACK))
        SendMessageW(focus, WM_CHAR, vk == VK_BACK && ctrl ? 127 : vk, 0);
}

void App::selfTestType(const std::wstring& text) {
    for (wchar_t c : text)
        if (!onKey({WM_CHAR, WPARAM(c), GetFocus(), false, false, false})) SendMessageW(GetFocus(), WM_CHAR, c, 0);
}

void App::startSelfTest(const std::wstring& dir, const std::wstring& logPath) {
    selfTest_ = std::make_shared<SelfTest>();
    SelfTest& t = *selfTest_;
    t.dir = dir;
    t.logPath = logPath;
    if (HANDLE f = CreateFileW(logPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        f != INVALID_HANDLE_VALUE)
        CloseHandle(f);   // the log starts empty; every step then appends its line (selfTestLog)
    auto path = [dir](const std::wstring& name) { return joinPath(dir, name); };
    auto idle = [this] { return !loading(); };
    auto at = [this, idle](const std::wstring& p) { return idle() && samePath(tab().path, p); };
    auto statusMessage = [this] { return message(); };
    auto statusHas = [statusMessage](const wchar_t* text) { return statusMessage().find(text) != std::wstring::npos; };
    auto listed = [this](const std::wstring& name) {
        for (int i = 0; i < list_.count(); ++i)
            if (list_.at(i).name == name) return true;
        return false;
    };
    auto focusRow = [this](const std::wstring& name) {   // the list given the focus, with that row selected
        SetFocus(list_.hwnd());
        return list_.select({name}, name);
    };
    // A name typed in the rename box, and Enter there, only while it is open: with none, Enter would open the file
    // selected, in a window of its own on the desktop.
    auto renameTo = [this](const std::wstring& typed) {
        if (HWND box = ListView_GetEditControl(list_.hwnd())) {
            SetWindowTextW(box, typed.c_str());
            selfTestKey(VK_RETURN);
        }
    };
    auto editText = [this] {
        HWND edit = ListView_GetEditControl(list_.hwnd());
        return edit ? windowText(edit) : std::wstring();
    };
    // Esc, as a person cancels a rename: LVM_CANCELEDITLABEL keeps the typed name, as Enter does.
    auto cancelRename = [this] {
        if (list_.renaming()) selfTestKey(VK_ESCAPE);
    };
    auto tabRect = [this](int index) {   // a tab's rectangle in the bar
        RECT r{};
        TabCtrl_GetItemRect(tabBar_, index, &r);
        return r;
    };
    auto tabPoint = [this, tabRect](int index) {   // the middle of a tab, in screen coordinates, where a drag is aimed
        RECT r = tabRect(index);
        POINT pt{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        ClientToScreen(tabBar_, &pt);
        return POINTL{pt.x, pt.y};
    };
    auto rowPoint = [this](const std::wstring& name) {   // the middle of a row's name, in screen coordinates
        POINT pt{-1, -1};
        for (int row = 0; row < list_.count(); ++row) {
            if (list_.at(row).name != name) continue;
            RECT r{};
            ListView_GetItemRect(list_.hwnd(), row, &r, LVIR_LABEL);
            pt = {(r.left + r.right) / 2, (r.top + r.bottom) / 2};
            ClientToScreen(list_.hwnd(), &pt);
        }
        return POINTL{pt.x, pt.y};
    };
    auto rowLit = [this](const std::wstring& name) {   // a row lit up as a drop's target (5.8)
        for (int row = 0; row < list_.count(); ++row)
            if (list_.at(row).name == name) return ListView_GetItemState(list_.hwnd(), row, LVIS_DROPHILITED) != 0;
        return false;
    };
    // The tip a drag's data carries for its image, "" for none (5.8). An icon beside it shows as the number Windows
    // gives it, "(1) Copy to %1 [sub]"; a tip with no icon has none.
    auto dragTip = [](IDataObject* data) {
        FORMATETC fmt{CLIPFORMAT(RegisterClipboardFormatW(CFSTR_DROPDESCRIPTION)), nullptr, DVASPECT_CONTENT, -1,
                      TYMED_HGLOBAL};
        STGMEDIUM med{};
        std::wstring tip;
        if (FAILED(data->GetData(&fmt, &med))) return tip;
        if (auto* d = static_cast<DROPDESCRIPTION*>(GlobalLock(med.hGlobal))) {
            if (d->type != DROPIMAGE_INVALID && d->type != DROPIMAGE_NOIMAGE)
                tip = L"(" + std::to_wstring(d->type) + L") ";
            if (d->type != DROPIMAGE_INVALID) tip += std::wstring(d->szMessage) + L" [" + d->szInsert + L"]";
            GlobalUnlock(med.hGlobal);
        }
        ReleaseStgMedium(&med);
        return tip;
    };
    // A drag step whose file an earlier failure took away says so and stops, rather than hand the drop target
    // nothing: the run hung there.
    auto noData = [this] { selfTest_->note = L"no data object"; };
    // What an older program's drag carries: its file list in ANSI (DROPFILES.fWide false), in the code page.
    auto ansiDrag = [](const std::wstring& p) {
        int n = WideCharToMultiByte(CP_ACP, 0, p.c_str(), -1, nullptr, 0, nullptr, nullptr);   // with its zero
        std::string files(sizeof(DROPFILES) + size_t(n) + 1, '\0');                             // and the list's
        DROPFILES head{};
        head.pFiles = sizeof head;   // where the list starts
        memcpy(files.data(), &head, sizeof head);
        WideCharToMultiByte(CP_ACP, 0, p.c_str(), -1, files.data() + sizeof head, n, nullptr, nullptr);
        Com<IDataObject> data;
        if (SUCCEEDED(SHCreateDataObject(nullptr, 0, nullptr, nullptr, IID_PPV_ARGS(data.put()))) &&
            !setData(data.get(), CF_HDROP, files.data(), files.size()))
            data.reset();
        return data;
    };
    auto caption = [this](int index) {   // a tab's name as the tab bar shows it
        wchar_t text[128] = {};
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = text;
        item.cchTextMax = 128;
        TabCtrl_GetItem(tabBar_, index, &item);
        return std::wstring(text);
    };
    auto tabWidth = [this, tabRect] {   // the width every tab has (0: they differ)
        int width = 0;
        for (int i = 0; i < TabCtrl_GetItemCount(tabBar_); ++i) {
            RECT r = tabRect(i);
            if (i > 0 && r.right - r.left != width) return 0;
            width = r.right - r.left;
        }
        return width;
    };
    auto goTo = [this](const std::wstring& text) {   // types into the address bar and presses Enter
        SetWindowTextW(address_, text.c_str());
        SetFocus(address_);
        selfTestKey(VK_RETURN);
    };
    auto volumeChange = [this](WPARAM event) {   // a drive came (DBT_DEVICEARRIVAL) or went, as Windows tells it
        DEV_BROADCAST_VOLUME vol{};
        vol.dbcv_size = sizeof vol;
        vol.dbcv_devicetype = DBT_DEVTYP_VOLUME;
        SendMessageW(wnd_, WM_DEVICECHANGE, event, reinterpret_cast<LPARAM>(&vol));
    };
    auto treeItem = [this](HTREEITEM node, UINT mask) {   // a node's own fields (not its text: that needs a buffer)
        TVITEMW item{};
        item.mask = mask;
        item.hItem = node;
        TreeView_GetItem(tree_.hwnd(), &item);
        return item;
    };
    auto nodeText = [this](HTREEITEM node) {
        wchar_t text[64] = {};
        TVITEMW item{};
        item.mask = TVIF_TEXT;
        item.hItem = node;
        item.pszText = text;
        item.cchTextMax = 64;
        TreeView_GetItem(tree_.hwnd(), &item);
        return std::wstring(text);
    };
    auto expanded = [this](HTREEITEM node) {
        return (TreeView_GetItemState(tree_.hwnd(), node, TVIS_EXPANDED) & TVIS_EXPANDED) != 0;
    };
    auto reopenHome = [=, this] { tab().path = dir; open(dir, Nav::Refresh); };   // after a tab was made unavailable
    // The refresh has landed with exactly `names` selected.
    auto selectedExactly = [=, this](const std::vector<std::wstring>& names) {
        std::vector<std::wstring> sel = list_.selectedNames();
        return idle() && sel.size() == names.size() &&
               std::all_of(names.begin(), names.end(),
                           [&](const std::wstring& n) { return std::find(sel.begin(), sel.end(), n) != sel.end(); });
    };
    // A done check that presses Enter on the list once the refresh has selected exactly `names`.
    auto enterWhen = [=, this](std::vector<std::wstring> names) {
        return [=, this] {
            if (!selectedExactly(names)) return false;
            SetFocus(list_.hwnd());
            selfTestKey(VK_RETURN);
            return true;
        };
    };
    // The same for one of an item menu's own verbs, picked as the menu would pick it (no menu is shown).
    auto verbWhen = [=, this](std::wstring verb, std::vector<std::wstring> names) {
        return [=, this] {
            if (!selectedExactly(names)) return false;
            itemVerb(verb, menuItems());
            return true;
        };
    };
    auto add = [&t](std::wstring name, std::function<void()> act, std::function<bool()> done,
                    ULONGLONG timeout = 5000) -> SelfTest::Step& {
        t.steps.push_back({std::move(name), std::move(act), std::move(done), timeout});
        return t.steps.back();
    };
    auto backHome = [&](const wchar_t* name) {   // a step that opens the test folder again
        add(name, [=, this] { open(dir, Nav::New); }, [=, this] { return at(dir); });
    };
    auto firstTab = [&] {   // a step back to the first tab, on the test folder
        add(L"(back to the first tab)", [=, this] { switchTab(0); }, [=, this] { return at(dir) && active_ == 0; });
    };
    auto escBack = [&] {   // a step that leaves the address bar with Esc
        add(L"(Esc puts the path back and returns to the list)", [=, this] { selfTestKey(VK_ESCAPE); },
            [=, this] { return windowText(address_) == locationText(tab().path) && GetFocus() == list_.hwnd(); });
    };
    // Before a step that waits on a watch, after one that sent shell notices (a shortcut save sends one): while a
    // program sends them, Windows reports no other change, to any program, and those changes are lost. A new file in
    // the test folder each second until the list hears one, then they go.
    auto heardAgain = [&](const wchar_t* name) {
        auto made = std::make_shared<int>(0);
        auto file = [](int i) { return L"heard " + std::to_wstring(i) + L".txt"; };
        add(name, [=] { *made = 0; },
            [=, this] {
                for (int i = 0; i < *made; ++i)
                    if (listed(file(i))) return true;
                if (ULONGLONG(*made) * 1000 <= GetTickCount64() - selfTest_->startTick)
                    writeFile(path(file((*made)++)));
                return false;
            },
            60000);
        add(L"(remove them)",
            [=, this] {
                for (int i = 0; i < *made; ++i) DeleteFileW(path(file(i)).c_str());
                refresh(ViewState{});
            },
            [=, this] {
                for (int i = 0; i < *made; ++i)
                    if (listed(file(i))) return false;
                return idle();
            });
    };
    // A file just made can be open in another program for a moment (the shell reading a new shortcut, a virus
    // scanner), and then deleting it fails: true once it is gone, else the error goes in the step's note.
    auto removeFile = [this](const std::wstring& p) {
        if (DeleteFileW(p.c_str())) return true;
        DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return true;
        selfTest_->note = L"the delete failed at first (error " + std::to_wstring(error) + L")";
        return false;
    };
    // A step that deletes a file of the test folder and reads the folder again once it is gone, trying again while
    // the delete fails.
    auto removeListed = [&](const wchar_t* name, std::wstring file) {
        add(name, [=, this] { if (removeFile(path(file))) refresh(ViewState{}); },
            [=, this] {
                if (exists(path(file))) {
                    if (removeFile(path(file))) refresh(ViewState{});
                    return false;
                }
                return !listed(file) && idle();
            });
    };
    auto oneTabHome = [=, this] { return tabs_.size() == 1 && at(dir); };   // back to the test folder's own tab
    static double t0 = 0, keyMs = 0;   // keyMs: how long a key press kept the window busy
    static double lastTick = 0, longestWait = 0;   // the longest the window went without a timer tick
    static double starvedMost = 0;                 // ...and the most of a wait the whole process waited for the CPU
    // The window's longest wait since waitsFrom: the longest it went between two of the self-test's ticks, less the
    // tick's own (kTickMs; SPEC 4.1: well under 100 ms), and less what the whole process waited for the CPU meanwhile.
    auto waitsFrom = [] {
        lastTick = nowMs();
        longestWait = starvedMost = 0;
        starvedMs();
    };
    auto waitedMs = [] {
        double now = nowMs(), starved = starvedMs();
        starvedMost = std::max(starvedMost, starved);
        longestWait = std::max(longestWait, now - lastTick - starved);
        lastTick = now;
        return int(longestWait) - int(kTickMs);
    };
    auto waitedNote = [](int stall) {   // with the CPU's share when there was one, for a run on a busy PC
        std::wstring note = L"the window waited up to " + std::to_wstring(stall) + L" ms";
        if (starvedMost >= 1) note += L" (the process waited " + std::to_wstring(int(starvedMost)) + L" ms for the CPU)";
        return note;
    };
    auto noteWaited = [=, this](const std::wstring& more = L"") {   // waitedMs, said in the step's note
        int stall = waitedMs();
        selfTest_->note = waitedNote(stall) + more;
        return stall;
    };
    static int rows = 0;               // list rows before a refresh that must wait
    static DWORD dragEffect = 0;       // what a simulated drag was allowed to do
    static std::wstring next;          // the item after the one Delete removes
    static int top = 0;                // a scroll position to come back to

    // 6 items: the 5 test files and folders, plus the self-test's own Bookmarks folder.
    add(L"opens the start folder with all 6 items", nullptr, [=, this] { return at(dir) && list_.count() == 6; });
    add(L"at start, the status bar says F1 shows the keys (5.10)", nullptr,
        [=, this] { return message() == L"F1 shows the keys"; });
    add(L"shows a Chinese file name", nullptr, [=, this] { return listed(L"\u5831\u544A.pdf"); });
    // The start took 6 s before the window was made (prepareSelfTest): its hang watch writes no line for that time.
    add(L"a start that took 6 s before its window leaves no line in the crash log: the window is judged from its "
        L"message loop on (4.10)",
        nullptr, [=, this] {
            return GetTickCount64() - selfTest_->startTick >= 2500 && !exists(path(L"qoqdir-crash.log"));
        });
    add(L"the folder Qoqdir was started from is not kept open (its working folder is the system folder)", nullptr,
        [=, this] {
            wchar_t cwd[MAX_PATH] = {}, sys[MAX_PATH] = {};
            GetCurrentDirectoryW(MAX_PATH, cwd);
            GetSystemDirectoryW(sys, MAX_PATH);
            selfTest_->note = L"working folder " + std::wstring(cwd);
            return samePath(cwd, sys);
        });
    add(L"a drive without a disk fails quietly, without Windows' \"No Disk\" box", nullptr,
        [] { return (GetErrorMode() & SEM_FAILCRITICALERRORS) != 0; });
    // The tree and the list draw Windows' icons from its one list for the process (the list's rows in drawRow). Asked
    // for by the window while the first folder's worker asked Windows for its icons too, the tree once got none (5.4, 5.5).
    add(L"the tree and the list show Windows' icons (5.4, 5.5)", nullptr,
        [this] { return systemImageList() && TreeView_GetImageList(tree_.hwnd(), TVSIL_NORMAL) == systemImageList(); });
    // Screen readers read a button's accessible name, and the filter box's; a tooltip shows it to everyone else (5.1).
    add(L"the toolbar buttons and the filter box say what they do and their keys, to screen readers and in tooltips",
        nullptr, [this] {
            const std::pair<HWND, const wchar_t*> named[] = {
                {back_, L"Back (Alt+Left)"}, {forward_, L"Forward (Alt+Right)"}, {up_, L"Up (Backspace)"},
                {refresh_, L"Refresh (F5)"}, {home_, L"Home (Alt+Home)"}, {filter_, L"Filter (Ctrl+F)"},
                {view_, L"Icons or details (Ctrl+Shift+3, Ctrl+Shift+6)"}, {more_, L"More"}};
            for (auto [h, text] : named) {
                Com<IAccessible> acc;
                if (FAILED(AccessibleObjectFromWindow(h, OBJID_CLIENT, IID_PPV_ARGS(acc.put())))) return false;
                VARIANT self{};
                self.vt = VT_I4;
                self.lVal = CHILDID_SELF;
                BSTR name = nullptr;
                bool ok = SUCCEEDED(acc->get_accName(self, &name)) && name && std::wstring(name) == text;
                SysFreeString(name);
                if (!ok) return false;
            }
            return SendMessageW(tips_, TTM_GETTOOLCOUNT, 0, 0) == 8;
        });
    // Drawn into a bitmap, a flat button's corner is the window's gray, where a framed one has its frame or face. The
    // mouse over one frames it, so that one is left out (5.1).
    add(L"the toolbar buttons and the tab bar's \"+\" are flat: the gray behind them round their icon (5.1)", nullptr, [this] {
        const std::pair<HWND, const wchar_t*> buttons[] = {
            {back_, L"Back"}, {forward_, L"Forward"}, {up_, L"Up"}, {refresh_, L"Refresh"}, {home_, L"Home"},
            {view_, L"View"}, {more_, L"More"}, {plus_, L"+"}};
        for (auto [h, name] : buttons) {
            Canvas c(h);
            FillRect(c.dc, &c.rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            c.print();
            COLORREF corner = c.at(2, 2);
            bool hot = SendMessageW(h, BM_GETSTATE, 0, 0) & BST_HOT;
            selfTest_->note = name + std::wstring(L" corner ") + rgbText(corner);
            COLORREF behind = h == plus_ ? RGB(230, 234, 239) : RGB(246, 248, 250);   // the tab bar's, the window's
            if (!hot && corner != behind) return false;
        }
        return true;
    });
    // Under the mouse, as Windows says when it has a button drawn, Back is drawn by the window into a bitmap: GitHub's
    // hover gray framed in its border gray, and pressed all the border gray; not under the mouse, the button draws
    // itself (5.1).
    add(L"a toolbar button under the mouse is a light gray in a darker gray frame, and pressed all the darker gray (5.1)",
        nullptr, [this] {
            Canvas c(back_);
            auto draw = [&](UINT state) {   // what the window answers, and the colours at a corner and just inside
                NMCUSTOMDRAW cd{{back_, UINT_PTR(GetDlgCtrlID(back_)), UINT(NM_CUSTOMDRAW)}, CDDS_PREPAINT, c.dc, c.rc,
                                0, state, 0};
                LRESULT r = onNotify(&cd.hdr);
                return (r == CDRF_SKIPDEFAULT ? L"drawn " : L"left ") + rgbText(c.at(0, 0)) + L" " +
                       rgbText(c.at(2, 2));
            };
            selfTest_->note = L"hot: " + draw(CDIS_HOT) + L"; pressed: " + draw(CDIS_HOT | CDIS_SELECTED) +
                              L"; neither: " + draw(0).substr(0, 4);
            return selfTest_->note ==
                   L"hot: drawn 209,217,224 239,242,245; pressed: drawn 209,217,224 209,217,224; neither: left";
        });
    // The empty filter box draws a pale funnel at its right end instead of a word, and text in it hides the funnel
    // (5.1). Drawn into a bitmap here, so a window over this one on screen makes no difference.
    auto funnelShown = [this] {
        Canvas c(filter_);
        FillRect(c.dc, &c.rc, GetSysColorBrush(COLOR_WINDOW));
        c.print(PRF_CLIENT);
        COLORREF paper = GetSysColor(COLOR_WINDOW);
        int marks = 0;   // pixels in the right third that are not the box's own paper
        for (int x = c.rc.right * 2 / 3; x < c.rc.right; ++x)
            for (int y = 0; y < c.rc.bottom; ++y) marks += c.at(x, y) != paper;
        return marks > 0;
    };
    add(L"the empty filter box shows a small funnel at its right end, not a word (5.1)", nullptr, [=, this] {
        wchar_t cue[8] = L"";
        bool word = SendMessageW(filter_, EM_GETCUEBANNER, reinterpret_cast<WPARAM>(cue), 8) && cue[0];
        return !word && funnelShown();
    });
    add(L"(text in it hides the funnel)", [=, this] { SetWindowTextW(filter_, L"zzz"); },
        [=, this] { return list_.count() == 0 && !funnelShown(); });
    add(L"(empty again, it shows the funnel)", [=, this] { SetWindowTextW(filter_, L""); },
        [=, this] {
            selfTest_->note.clear();
            for (int row = 0; list_.count() != 6 && row < list_.count(); ++row)   // what came in, if anything did
                selfTest_->note += (row ? L", " : L"rows: ") + list_.at(row).name;
            return list_.count() == 6 && funnelShown();
        });
    // The list drawn into a bitmap, as the filter box is: which rows have a line under them, and whether one shows
    // below the last row, where the next would be (5.2).
    auto rowLines = [this](std::vector<bool>& lined, bool& below) {
        HWND lv = list_.hwnd();
        COLORREF line = list_.colors().line;
        Canvas c(lv);
        const RECT& rc = c.rc;
        c.print();
        auto share = [&](int y, int from, int to) {   // how much of a pixel row has the line's colour
            int n = 0;
            for (int x = from; x < to; ++x) n += c.at(x, y) == line;
            return to > from ? double(n) / (to - from) : 0.0;
        };
        lined.clear();
        RECT last{};
        for (int row = 0; row < list_.count(); ++row) {
            RECT r{};
            if (!ListView_GetItemRect(lv, row, &r, LVIR_BOUNDS) || r.bottom > rc.bottom) break;
            lined.push_back(share(r.bottom - 1, std::max(LONG(0), r.left), std::min(r.right, rc.right)) > 0.9);
            last = r;
        }
        int under = last.bottom + (last.bottom - last.top) - 1;   // where a line under one more row would be
        below = under < rc.bottom && share(under, 0, rc.right) > 0;
    };
    auto subRow = std::make_shared<int>(-1);
    add(L"a pale line runs under each row of the list, not under a selected one, and none below the last row (5.2)",
        [=, this] { *subRow = list_.select({L"sub"}, L"sub"); },
        [=, this] {
            std::vector<bool> lined;
            bool below = true;
            rowLines(lined, below);
            int others = 0;   // lined rows besides "sub": one may lack it while the mouse is over it (hot)
            for (size_t i = 0; i < lined.size(); ++i) others += int(i) != *subRow && lined[i];
            selfTest_->note = std::to_wstring(others) + L" other row(s) lined";
            return lined.size() == 6 && *subRow >= 0 && !lined[size_t(*subRow)] && others >= 4 && !below;
        });
    // The column header drawn into a bitmap, as the rows are: none of Windows' white left, GitHub's gray behind most of
    // it (a column under the mouse is light blue), and the rows' line as its bottom pixel row, under its columns (5.2).
    add(L"the list's column header is light gray, with the rows' line under it as far as its columns go (5.2)", nullptr,
        [this] {
            HWND header = ListView_GetHeader(list_.hwnd());
            RECT last{};
            Header_GetItemRect(header, Header_GetItemCount(header) - 1, &last);
            Canvas c(header);
            c.print();
            const FileList::Colors& color = list_.colors();
            int to = int(std::min(last.right, c.rc.right)), lined = 0, gray = 0, white = 0;
            int all = c.rc.right * (c.rc.bottom - 1);
            for (int x = 0; x < to; ++x) lined += c.at(x, c.rc.bottom - 1) == color.line;
            for (int y = 0; y < c.rc.bottom - 1; ++y)
                for (int x = 0; x < c.rc.right; ++x) {
                    gray += c.at(x, y) == color.header;
                    white += c.at(x, y) == RGB(255, 255, 255);
                }
            selfTest_->note = std::to_wstring(lined) + L" of " + std::to_wstring(to) + L" px lined, " +
                              std::to_wstring(gray * 100 / std::max(all, 1)) + L"% gray, " + std::to_wstring(white) + L" white";
            return to > 0 && lined > to * 9 / 10 && gray > all / 2 && white == 0;
        });
    // Date, Type and Size in GitHub's gray, the names in the list's black (5.2): however the font's smoothing blends
    // them, no pixel of a date is darker than that gray (summed), while a name's darkest is near black. Read in the
    // first row, inside a focus frame's dots.
    add(L"Date, Type and Size are written in gray, the names in the list's colour (5.2)", nullptr, [this] {
        HWND lv = list_.hwnd();
        Canvas c(lv);
        c.print();
        auto darkest = [&](int col) {   // the least R+G+B in the first row's cell
            RECT r{};
            ListView_GetSubItemRect(lv, 0, col, LVIR_LABEL, &r);
            int least = 765;
            for (int y = r.top + 2; y < r.bottom - 2; ++y)
                for (int x = r.left; x < r.right; ++x) {
                    COLORREF p = c.at(x, y);
                    least = std::min(least, GetRValue(p) + GetGValue(p) + GetBValue(p));
                }
            return least;
        };
        COLORREF muted = list_.colors().muted;
        int name = darkest(0), date = darkest(1), gray = GetRValue(muted) + GetGValue(muted) + GetBValue(muted);
        selfTest_->note = L"darkest name " + std::to_wstring(name) + L", date " + std::to_wstring(date);
        return list_.count() > 0 && name < 150 && date >= gray && date < gray + 150;
    });
    // The heights Windows gives the rows, for the font and the icons: the list's with Windows' icons for a moment (its own
    // small icons are an empty list that only makes the rows taller), the tree's with no height of its own set.
    auto heights = std::make_shared<std::array<int, 4>>();   // list row, Windows' row, tree node, Windows' node
    add(L"the list's rows and the tree's nodes are 5 pixels (at 100% scaling) taller than Windows makes them (5.2)",
        [=, this] {
            HWND lv = list_.hwnd(), tv = tree_.hwnd();
            RECT row{};
            ListView_GetItemRect(lv, 0, &row, LVIR_BOUNDS);
            HIMAGELIST own = ListView_SetImageList(lv, systemImageList(), LVSIL_SMALL);
            int windowsRow = HIWORD(ListView_GetItemSpacing(lv, TRUE));
            ListView_SetImageList(lv, own, LVSIL_SMALL);
            int node = TreeView_GetItemHeight(tv);
            TreeView_SetItemHeight(tv, -1);
            int windowsNode = TreeView_GetItemHeight(tv);
            TreeView_SetItemHeight(tv, node);
            *heights = {int(row.bottom - row.top), windowsRow, node, windowsNode};
        },
        [=, this] {
            auto [row, windowsRow, node, windowsNode] = *heights;
            int air = scale(5, dpi_);
            selfTest_->note = L"row " + std::to_wstring(row) + L" (Windows " + std::to_wstring(windowsRow) + L"), node " +
                              std::to_wstring(node) + L" (Windows " + std::to_wstring(windowsNode) + L")";
            return list_.count() > 0 && row == windowsRow + air && node == (windowsNode + air) / 2 * 2;   // the tree's even
        });
    // The rows are drawn here, not by Windows (drawRow), and must look as Windows draws them: each state drawn into a
    // bitmap both ways, and compared pixel for pixel. Also at 100% scaling, in a second list in a window of its own made
    // as one that knows no scaling. The lines under the rows are drawRow's alone, and checked apart (below).
    auto rowsAsWindows = std::make_shared<bool>(false);
    add(L"the rows drawn here are pixel for pixel what Windows draws: plain, selected, with the list unfocused, hot, "
        L"hot and selected, framed, lit by a drag, and cut with \"…\" in narrow columns; also at 100% scaling (5.2)",
        [=, this] {
            FileList* shown = &list_;
            std::wstring report;
            bool same = true;
            auto drawn = [&](bool windows) {   // the list drawn into a bitmap, Windows drawing its rows or not
                shown->windowsDraws = windows;
                Canvas c(shown->hwnd());
                c.print();
                shown->windowsDraws = false;
                BITMAPINFO bi{};
                bi.bmiHeader = {sizeof bi.bmiHeader, c.rc.right, -c.rc.bottom, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
                std::vector<DWORD> px(size_t(c.rc.right) * size_t(c.rc.bottom));
                GetDIBits(c.dc, c.bitmap, 0, UINT(c.rc.bottom), px.data(), &bi, DIB_RGB_COLORS);
                return px;
            };
            auto compare = [&](const std::wstring& state) {
                std::vector<DWORD> own = drawn(false), windows = drawn(true);
                size_t differ = 0;
                for (size_t i = 0; i < own.size() && i < windows.size(); ++i) differ += own[i] != windows[i];
                if (differ || own.size() != windows.size()) {
                    same = false;
                    report += L" " + state + L" " + std::to_wstring(differ) + L" px";
                }
            };
            HWND lv = list_.hwnd();
            // Windows draws a row's icon from the list's own small icons, an empty list that only makes the rows taller
            // (spaceRows): Windows' are given back for this, and the rows compared at the height Windows gives them.
            HIMAGELIST spacer = ListView_SetImageList(lv, systemImageList(), LVSIL_SMALL);
            FileList::Colors colors = list_.colors();   // Windows has no lines under the rows, nor gray columns
            list_.setColors({});
            LRESULT cuesWere = SendMessageW(lv, WM_QUERYUISTATE, 0, 0);
            SetFocus(lv);
            SendMessageW(lv, WM_UPDATEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0);
            list_.select({}, L"");
            compare(L"plain");
            list_.select({L"sub"}, L"sub");
            compare(L"selected");
            SetFocus(address_);
            compare(L"unfocused");
            SetFocus(lv);
            ListView_SetHotItem(lv, 1);
            compare(L"hot");
            ListView_SetHotItem(lv, 0);
            compare(L"hot-selected");
            ListView_SetHotItem(lv, -1);
            SendMessageW(lv, WM_UPDATEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS), 0);
            int sub = list_.select({}, L"sub");
            compare(L"framed");
            RECT r{};
            ListView_GetItemRect(lv, sub, &r, LVIR_LABEL);
            POINT over{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
            ClientToScreen(lv, &over);
            list_.dropFolder(&over, {});   // as a drag over "sub" lights it up
            compare(L"lit");
            list_.dropFolder(nullptr, {});
            std::vector<int> widths = list_.columnWidths();
            for (int narrow : {40, 55, 70, 85}) {
                list_.setColumnWidths({narrow, narrow, narrow, narrow / 2});
                compare(L"narrow " + std::to_wstring(narrow));
            }
            list_.setColumnWidths(widths);
            SendMessageW(lv, WM_UPDATEUISTATE, MAKEWPARAM((cuesWere & UISF_HIDEFOCUS) ? UIS_SET : UIS_CLEAR, UISF_HIDEFOCUS),
                         0);
            list_.setColors(colors);
            ListView_SetImageList(lv, spacer, LVSIL_SMALL);
            // At 100%: the second list's notices go to its own onNotify, as the window's go to list_'s.
            DPI_AWARENESS_CONTEXT was = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE);
            HWND host = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 900, 400, nullptr, nullptr,
                                        GetModuleHandleW(nullptr), nullptr);
            static FileList* notified = nullptr;
            FileList other;
            notified = &other;
            SetWindowSubclass(
                host,
                [](HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) -> LRESULT {
                    LRESULT result = 0;
                    if (msg == WM_NOTIFY && notified && notified->onNotify(reinterpret_cast<NMHDR*>(lp), &result))
                        return result;
                    return DefSubclassProc(h, msg, wp, lp);
                },
                1, 0);
            other.create(host, 1, 0, 0);
            SetThreadDpiAwarenessContext(was);
            MoveWindow(other.hwnd(), 0, 0, 900, 400, FALSE);
            Listing copy;
            copy.path = list_.dir();
            for (int i = 0; i < list_.count(); ++i) copy.items.push_back(list_.at(i));
            other.setListing(std::move(copy));
            other.setColumnWidths({200, 140, 120, 80});
            shown = &other;
            UINT dpi = GetDpiForWindow(other.hwnd());
            std::wstring at100 = L"at " + std::to_wstring(dpi) + L" dpi";
            compare(at100);
            other.select({L"sub"}, L"sub");
            compare(at100 + L", selected");
            for (int narrow : {30, 40, 50, 60}) {
                other.setColumnWidths({narrow, narrow, narrow, narrow / 2});
                compare(at100 + L", narrow " + std::to_wstring(narrow));
            }
            notified = nullptr;
            DestroyWindow(host);
            *rowsAsWindows = same && dpi == 96;
            selfTest_->note = same ? L"all the same" : L"differ:" + report;
        },
        [=] { return *rowsAsWindows; });
    // Windows hides the focus frame until a key is pressed (the window's UI state says so): the focused row then has
    // no frame, so it keeps its line (5.2).
    auto cues = std::make_shared<LRESULT>(0);
    add(L"with focus frames hidden, as before a key is pressed, the focused row keeps its line (5.2)",
        [=, this] {
            SetFocus(list_.hwnd());
            *subRow = list_.select({}, L"sub");   // focused, not selected
            *cues = SendMessageW(list_.hwnd(), WM_QUERYUISTATE, 0, 0);
            SendMessageW(list_.hwnd(), WM_UPDATEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0);
        },
        [=, this] {
            std::vector<bool> lined;
            bool below = true;
            rowLines(lined, below);
            return *subRow >= 0 && size_t(*subRow) < lined.size() && lined[size_t(*subRow)];
        });
    add(L"(and the focus frames as they were)",
        [=, this] {
            int action = (*cues & UISF_HIDEFOCUS) ? UIS_SET : UIS_CLEAR;
            SendMessageW(list_.hwnd(), WM_UPDATEUISTATE, MAKEWPARAM(action, UISF_HIDEFOCUS), 0);
        },
        [] { return true; });
    add(L"typing in the list filters it, and the status bar says so the first time",
        [=, this] { SetFocus(list_.hwnd()); selfTestType(L"file"); },
        [=, this] {
            return list_.count() == 3 && GetFocus() == filter_ &&
                   statusMessage() == L"Typing filters the list; Esc shows all again";
        });
    add(L"Esc clears the filter and returns to the list", [=, this] { selfTestKey(VK_ESCAPE); },
        [=, this] { return list_.count() == 6 && GetFocus() == list_.hwnd(); });
    // An input method hands over a whole word at once: its letters wait in the queue for the list together.
    add(L"a word an input method types at once goes into the filter box whole, not just its first letter",
        [=, this] {
            SetFocus(list_.hwnd());
            for (wchar_t c : std::wstring(L"\u5831\u544A")) PostMessageW(list_.hwnd(), WM_CHAR, c, 1);
        },
        [=, this] {
            selfTest_->note = L"filter \"" + windowText(filter_) + L"\"";
            return windowText(filter_) == L"\u5831\u544A" && list_.count() == 1;
        });
    add(L"(Esc clears it)", [=, this] { selfTestKey(VK_ESCAPE); },
        [=, this] { return list_.count() == 6 && GetFocus() == list_.hwnd(); });
    // AltGr arrives as Ctrl + Alt: the key must type its character, not fire the Ctrl shortcut.
    add(L"AltGr+L types into the filter instead of focusing the address bar",
        [=, this] {
            selfTestKey('L', true, false, true);                                  // the key down
            onKey({WM_CHAR, WPARAM(L'\u0142'), GetFocus(), true, false, true});   // then the character it makes (l-stroke)
        },
        [=, this] { return GetFocus() == filter_ && GetWindowTextLengthW(filter_) == 1 && list_.count() == 0; });
    add(L"Ctrl+Backspace in the filter box deletes the last word, as in Explorer (not a box character)",
        [=, this] {
            SetWindowTextW(filter_, L"");
            SetFocus(list_.hwnd());
            selfTestType(L"file 1");
            selfTestKey(VK_BACK, true);
        },
        [=, this] {
            selfTest_->note = L"filter \"" + windowText(filter_) + L"\"";
            return windowText(filter_) == L"file ";
        });
    add(L"Ctrl+Backspace in the address bar deletes the last word too",
        [=, this] {
            SetFocus(address_);
            SetWindowTextW(address_, L"D:\\my files");
            SendMessageW(address_, EM_SETSEL, 11, 11);   // the caret at the end
            selfTestKey(VK_BACK, true);
        },
        [=, this] {
            selfTest_->note = L"address \"" + windowText(address_) + L"\"";
            return windowText(address_) == L"D:\\my ";
        });
    escBack();
    // The tree's width (96-DPI units) before a drag, and what a drag far past the window's edge left it at.
    auto drag = std::make_shared<std::pair<int, int>>();
    add(L"dragging the splitter past the window's edge keeps the width shown (what is saved), not one past the edge",
        [=, this] {
            RECT rc{};
            GetClientRect(wnd_, &rc);
            int y = rc.bottom / 2, before = treeWidth_;
            // Just right of the tree, where the line above the notes (lines_[1]) ends.
            SendMessageW(wnd_, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(lines_[1].right + 1, y));
            SendMessageW(wnd_, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(rc.right + 1000, y));
            *drag = {before, treeWidth_};
            SendMessageW(wnd_, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(scale(before, dpi_), y));   // and back
            SendMessageW(wnd_, WM_LBUTTONUP, 0, MAKELPARAM(scale(before, dpi_), y));
        },
        [=, this] {
            RECT rc{};
            GetClientRect(wnd_, &rc);
            int limit = unscale(std::max(scale(80, dpi_), int(rc.right) - scale(200, dpi_)), dpi_);
            selfTest_->note = L"far " + std::to_wstring(drag->second) + L", limit " + std::to_wstring(limit) +
                              L", back to " + std::to_wstring(treeWidth_);
            return drag->second <= limit + 1 && std::abs(treeWidth_ - drag->first) <= 1 && !dragging_;
        });
    auto rectOf = [](HWND h) {
        RECT r{};
        GetWindowRect(h, &r);
        return r;
    };
    auto treeW = std::make_shared<LONG>(0);   // the tree's width in pixels before it was hidden
    add(L"Ctrl+B hides the folder tree: the list takes the window's width, and the focus goes from the tree to the list",
        [=, this] {
            *treeW = rectOf(tree_.hwnd()).right - rectOf(tree_.hwnd()).left;
            SetFocus(tree_.hwnd());
            selfTestKey('B', true);
        },
        [=, this] {
            RECT rc{}, list = rectOf(list_.hwnd());
            GetClientRect(wnd_, &rc);
            selfTest_->note = L"list " + std::to_wstring(list.right - list.left) + L" of " + std::to_wstring(rc.right);
            return !IsWindowVisible(tree_.hwnd()) && list.right - list.left == rc.right && GetFocus() == list_.hwnd() &&
                   message() == L"Folder tree hidden; Ctrl+B shows it";
        });
    auto between = std::make_shared<HWND>();   // where Shift+Tab from the list went
    add(L"(Tab and Shift+Tab pass over the hidden tree: between the filter box and the list)",
        [=, this] {
            selfTestKey(VK_TAB, false, true);
            *between = GetFocus();
            selfTestKey(VK_TAB);
        },
        [=, this] { return *between == filter_ && GetFocus() == list_.hwnd(); });
    add(L"Ctrl+B shows the tree again, as wide as it was", [=, this] { selfTestKey('B', true); },
        [=, this] {
            RECT tree = rectOf(tree_.hwnd());
            selfTest_->note = L"tree " + std::to_wstring(tree.right - tree.left) + L", was " + std::to_wstring(*treeW);
            return IsWindowVisible(tree_.hwnd()) && tree.right - tree.left == *treeW &&
                   rectOf(list_.hwnd()).left > tree.right && message() == L"Showing the folder tree";
        });
    // The notes under the tree (5.12).
    auto notesFile = [=] { return fileText(dir + L"-notes.txt"); };
    auto emptyNotes = [&](const wchar_t* name) {   // a step that empties the notes and saves them so
        add(name,
            [=, this] {
                SetWindowTextW(notes_, L"");
                SendMessageW(notes_, EM_SETMODIFY, TRUE, 0);
                saveNotes();
            },
            [=] { return notesFile().empty(); });
    };
    add(L"the notes lie under the folder tree, 190 pixels high at 100% scaling with the strip over them, and start "
        L"empty, the strip reading 1 and + (5.12)",
        nullptr,
        [=, this] {
            RECT tree = rectOf(tree_.hwnd()), bar = rectOf(notesBar_), notes = rectOf(notes_), list = rectOf(list_.hwnd());
            LONG body = list.bottom - list.top;
            selfTest_->note = L"tree " + std::to_wstring(tree.bottom - tree.top) + L", notes " +
                              std::to_wstring(notes.bottom - notes.top) + L" of " + std::to_wstring(body);
            return IsWindowVisible(notes_) && IsWindowVisible(notesBar_) && notes.bottom - tree.bottom == scale(190, dpi_) &&
                   notes.bottom == list.bottom && bar.top == tree.bottom + scale(kSplitterWidth, dpi_) &&
                   notes.top == bar.bottom && bar.left == tree.left && notes.left == tree.left &&
                   bar.right == tree.right && notes.right == tree.right && windowText(notes_).empty() &&
                   TabCtrl_GetItemCount(notesBar_) == 2 && TabCtrl_GetCurSel(notesBar_) == 0;
        });
    add(L"the notes have the tree's colour, and a pale line runs between the two and between them and the list (5.2)",
        nullptr,
        [=, this] {
            COLORREF gray = TreeView_GetBkColor(tree_.hwnd()), line = list_.colors().line;
            bool same = COLORREF(SendMessageW(notes_, EM_SETBKGNDCOLOR, 0, LPARAM(gray))) == gray;   // it says what it had
            POINT origin{};
            ClientToScreen(wnd_, &origin);
            auto placeOf = [&](HWND h) {   // in the window, as the lines are
                RECT r = rectOf(h);
                OffsetRect(&r, -origin.x, -origin.y);
                return r;
            };
            RECT tree = placeOf(tree_.hwnd()), notes = placeOf(notes_), list = placeOf(list_.hwnd());
            const RECT &down = lines_[0], &across = lines_[1];
            Canvas c(wnd_);   // drawn into a bitmap, on black
            FillRect(c.dc, &c.rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            drawLines(c.dc);
            int midY = (down.top + down.bottom) / 2, midX = across.right / 2;
            bool drawn = c.at(down.left, midY) == line && c.at(down.left + 1, midY) == 0 &&
                         c.at(midX, across.top) == line && c.at(midX, across.top + 1) == 0;
            return same && drawn && down.left >= tree.right && down.right <= list.left && across.top >= tree.bottom &&
                   across.bottom <= notes.top;
        });
    // The panels' own moves bare only a strip of the gap a line lies in: the line itself has to ask.
    auto redrawn = std::make_shared<bool>(false);
    add(L"a line between the panels that moves is drawn again, and wiped where it was (5.2)",
        [=, this] {
            UpdateWindow(wnd_);   // nothing left to draw from the steps before
            RECT was = lines_[0];
            int y = (was.top + was.bottom) / 2, x = scale(treeWidth_, dpi_);
            SendMessageW(wnd_, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(lines_[1].right + 1, y));
            SendMessageW(wnd_, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x + scale(2, dpi_), y));   // one step of a slow drag
            HRGN todo = CreateRectRgn(0, 0, 0, 0);
            GetUpdateRgn(wnd_, todo, FALSE);
            *redrawn = !EqualRect(&was, &lines_[0]) && RectInRegion(todo, &was) && RectInRegion(todo, &lines_[0]);
            DeleteObject(todo);
            SendMessageW(wnd_, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x, y));   // and back
            SendMessageW(wnd_, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
        },
        [=] { return *redrawn; });
    // The notes' height (96-DPI units) before a drag of the line above them, and what a drag to the window's top left
    // it at.
    auto lift = std::make_shared<std::pair<int, int>>();
    add(L"dragging the line above the notes changes their height, the tree keeping its least, and back (5.12)",
        [=, this] {
            int x = lines_[1].right / 2, before = notesHeight_, back = lines_[0].bottom - scale(before, dpi_);
            SendMessageW(wnd_, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, lines_[1].top));
            SendMessageW(wnd_, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x, 0));
            *lift = {before, notesHeight_};
            SendMessageW(wnd_, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x, back));   // and back
            SendMessageW(wnd_, WM_LBUTTONUP, 0, MAKELPARAM(x, back));
        },
        [=, this] {
            RECT list = rectOf(list_.hwnd());
            int limit = unscale(int(list.bottom - list.top) - scale(100, dpi_), dpi_);
            selfTest_->note = L"far " + std::to_wstring(lift->second) + L", limit " + std::to_wstring(limit) +
                              L", back to " + std::to_wstring(notesHeight_);
            return std::abs(lift->second - limit) <= 1 && std::abs(notesHeight_ - lift->first) <= 1 && !dragging_;
        });
    auto early = std::make_shared<bool>(false);   // the file was written while the typing had not rested yet
    add(L"text typed in the notes is saved to their file by itself, two seconds after the last key (5.12)",
        [=, this] {
            *early = false;
            SetFocus(notes_);
            selfTestType(L"milk \u5831\u544A");
        },
        [=, this] {
            ULONGLONG ms = GetTickCount64() - selfTest_->startTick;
            selfTest_->note = L"after " + std::to_wstring(ms) + L" ms";
            if (ms < 1500) *early = *early || !notesFile().empty();
            return ms >= 1500 && !*early && notesFile() == toUtf8(L"milk \u5831\u544A");
        });
    auto viaNotes = std::make_shared<bool>(false);
    add(L"Esc in the notes goes to the list, and Tab from the tree to the notes and on to the list (5.12)",
        [=, this] {
            selfTestKey(VK_ESCAPE);
            bool toList = GetFocus() == list_.hwnd();
            SetFocus(tree_.hwnd());
            selfTestKey(VK_TAB);
            *viaNotes = toList && GetFocus() == notes_;
            selfTestKey(VK_TAB);
        },
        [=, this] { return *viaNotes && GetFocus() == list_.hwnd(); });
    // A drag onto the notes and a drop at their first character, as OLE calls the box's own drop target, which it
    // keeps in this property of the window: what each call was answered, of copy, move and link.
    using Answers = std::array<DWORD, 3>;
    auto dropOnNotes = [this](Com<IDataObject> data, DWORD keys) {
        auto* target = static_cast<IDropTarget*>(GetPropW(notes_, L"OleDropTargetInterface"));
        POINTL first{};
        SendMessageW(notes_, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&first), 0);
        POINT pt{first.x + 1, first.y + 2};
        ClientToScreen(notes_, &pt);
        const DWORD all = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
        Answers effect{all, all, all};
        if (!target || !data) return Answers{};
        target->DragEnter(data.get(), keys, {pt.x, pt.y}, &effect[0]);
        target->DragOver(keys, {pt.x, pt.y}, &effect[1]);
        target->Drop(data.get(), keys & ~DWORD(MK_LBUTTON), {pt.x, pt.y}, &effect[2]);
        return effect;
    };
    auto textDrag = [](const std::wstring& text) {   // what a drag of text carries
        Com<IDataObject> data;
        if (SUCCEEDED(SHCreateDataObject(nullptr, 0, nullptr, nullptr, IID_PPV_ARGS(data.put()))) &&
            !setData(data.get(), CF_UNICODETEXT, text.c_str(), (text.size() + 1) * sizeof(wchar_t)))
            data.reset();
        return data;
    };
    const Answers copied{DROPEFFECT_COPY, DROPEFFECT_COPY, DROPEFFECT_COPY};
    static Answers answers;
    add(L"a file dragged onto the notes leaves its path there as a line, and is only copied from, also with Shift held "
        L"(5.12)",
        [=, this] { answers = dropOnNotes(dataObject(wnd_, path(L"file1.txt")), MK_LBUTTON | MK_SHIFT); },
        [=, this] {
            return answers == copied && windowText(notes_) == path(L"file1.txt") + L"\r\nmilk \u5831\u544A" &&
                   exists(path(L"file1.txt"));
        });
    add(L"text dragged onto the notes is copied there: where it comes from, it stays (5.12)",
        [=, this] { answers = dropOnNotes(textDrag(L"tea "), MK_LBUTTON); },
        [=, this] { return answers == copied && windowText(notes_) == L"tea " + path(L"file1.txt") + L"\r\nmilk \u5831\u544A"; });
    add(L"a file dropped on the notes with the right button leaves its path as well: no menu opens in its place (5.12)",
        [=, this] { answers = dropOnNotes(dataObject(wnd_, path(L"file2.txt")), MK_RBUTTON); },
        [=, this] {
            std::wstring rest = L"\r\ntea " + path(L"file1.txt") + L"\r\nmilk \u5831\u544A";
            return answers == copied && windowText(notes_) == path(L"file2.txt") + rest;
        });
    add(L"what was dropped is saved too, and another program can read the notes' file but not write it (5.12)", nullptr,
        [=, this] {
            HANDLE write = CreateFileW((dir + L"-notes.txt").c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       nullptr, OPEN_EXISTING, 0, nullptr);
            DWORD error = GetLastError();
            if (write != INVALID_HANDLE_VALUE) CloseHandle(write);
            return write == INVALID_HANDLE_VALUE && error == ERROR_SHARING_VIOLATION &&
                   notesFile() == toUtf8(windowText(notes_));
        });
    add(L"Ctrl+M hides the notes: the tree takes their place, and the focus goes from the notes to the list (5.12)",
        [=, this] {
            SetFocus(notes_);
            selfTestKey('M', true);
        },
        [=, this] {
            return !IsWindowVisible(notes_) && !IsWindowVisible(notesBar_) &&
                   rectOf(tree_.hwnd()).bottom == rectOf(list_.hwnd()).bottom && GetFocus() == list_.hwnd() &&
                   message() == L"Notes hidden; Ctrl+M shows them";
        });
    add(L"with the tree hidden as well, Ctrl+M brings both back (5.12)",
        [=, this] {
            selfTestKey('B', true);
            selfTestKey('M', true);
        },
        [=, this] {
            return IsWindowVisible(tree_.hwnd()) && IsWindowVisible(notes_) && IsWindowVisible(notesBar_) &&
                   message() == L"Showing the notes";
        });
    add(L"(empty the notes)",
        [=, this] {
            SetWindowTextW(notes_, L"");
            SendMessageW(notes_, EM_SETMODIFY, TRUE, 0);
            saveNotes();
        },
        [=, this] { return notesFile().empty(); });
    add(L"Ctrl+S in the notes saves them at once, and leaves the saved tabs alone (5.12)",
        [=, this] {
            SetFocus(notes_);
            selfTestType(L"x");
            selfTestKey('S', true);
        },
        [=, this] { return notesFile() == "x" && message() == L"Notes saved" && !exists(path(L"Bookmarks\\Tabs")); });
    emptyNotes(L"(and empty them)");
    add(L"text dropped on the address bar is put there, its first line only, with the focus, ready for Enter (5.3)",
        [=, this] {
            Com<IDataObject> data = textDrag(L"D:\\logs\r\nmore");
            DWORD enter = DROPEFFECT_COPY | DROPEFFECT_MOVE, drop = enter;
            addressDrop_->DragEnter(data.get(), MK_LBUTTON, {}, &enter);
            addressDrop_->Drop(data.get(), 0, {}, &drop);
            answers = {enter, drop, DROPEFFECT_COPY};
        },
        [=, this] { return answers == copied && windowText(address_) == L"D:\\logs" && GetFocus() == address_; });
    escBack();
    // The notes drawn into a bitmap: whether their first lines show anything but their own gray.
    auto notesInked = [this] {
        Canvas c(notes_);
        COLORREF gray = TreeView_GetBkColor(tree_.hwnd());
        SetDCBrushColor(c.dc, gray);
        FillRect(c.dc, &c.rc, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        c.print(PRF_CLIENT);
        bool inked = false;
        int bottom = std::min(int(c.rc.bottom), scale(40, dpi_));   // their first lines
        for (int y = 0; y < bottom && !inked; ++y)
            for (int x = 0; x < c.rc.right && !inked; ++x) inked = c.at(x, y) != gray;
        return inked;
    };
    add(L"the empty notes say what they are, in pale letters, and no more once they hold text (5.12)", nullptr,
        [=, this] {
            bool named = notesInked();
            SetWindowTextW(notes_, L" ");
            bool plain = !notesInked();
            SetWindowTextW(notes_, L"");
            SendMessageW(notes_, EM_SETMODIFY, FALSE, 0);
            return named && plain;
        });
    add(L"Ctrl+Enter in the notes goes to the folder on the caret's line, as if typed in the address bar (5.12)",
        [=, this] {
            SetWindowTextW(notes_, (L"first\r\n" + path(L"sub") + L"\r\nlast").c_str());
            SetFocus(notes_);
            SendMessageW(notes_, EM_SETSEL, 8, 8);   // in the second line
            selfTestKey(VK_RETURN, true);
        },
        [=, this] { return at(path(L"sub")) && GetFocus() == list_.hwnd(); });
    add(L"Ctrl+Enter on a line that holds only a tab and quotes goes nowhere, as on an empty one (5.12)",
        [=, this] {
            SetWindowTextW(notes_, L"\t\"\"");
            SetFocus(notes_);
            SendMessageW(notes_, EM_SETSEL, 1, 1);
            selfTestKey(VK_RETURN, true);
        },
        [=, this] {
            return GetTickCount64() - selfTest_->startTick >= 300 && at(path(L"sub")) && GetFocus() == notes_;
        });
    add(L"(back to the test folder, the notes empty)",
        [=, this] {
            SetWindowTextW(notes_, L"");
            SendMessageW(notes_, EM_SETMODIFY, FALSE, 0);
            open(dir, Nav::New);
        },
        [=, this] { return at(dir); });
    // Paste only the test's own file: after a failed Ctrl+C, pasting would move files the user cut.
    auto holdsTestFile = [=] {
        auto files = clipboardFiles();
        return files.size() == 1 && samePath(files[0], path(L"file1.txt"));
    };
    auto testFileOnClipboard = [=, this] {   // put there again if another program has taken the clipboard since
        Item file;
        file.name = L"file1.txt";
        file.attrs = FILE_ATTRIBUTE_ARCHIVE;
        if (!holdsTestFile()) copyToClipboard(wnd_, dir, {file}, false);
        return holdsTestFile();
    };
    add(L"Ctrl+C puts the file on the clipboard",
        [=, this] {
            SetWindowTextW(filter_, L"");
            focusRow(L"file1.txt");
            selfTestKey('C', true);
        },
        holdsTestFile).copies = true;
    add(L"copied files pasted into the notes leave their paths (5.12)",
        [=, this] {
            SetWindowTextW(notes_, L"");
            if (testFileOnClipboard()) SendMessageW(notes_, WM_PASTE, 0, 0);
        },
        [=, this] { return windowText(notes_) == path(L"file1.txt") + L"\r\n"; }).copies = true;
    add(L"pasted after text in a line, a path starts a line of its own (5.12)",
        [=, this] {
            SetWindowTextW(notes_, L"milk");
            SendMessageW(notes_, EM_SETSEL, 4, 4);
            if (testFileOnClipboard()) SendMessageW(notes_, WM_PASTE, 0, 0);
        },
        [=, this] { return windowText(notes_) == L"milk\r\n" + path(L"file1.txt") + L"\r\n"; }).copies = true;
    // A shutdown or sign-out ends the process with no WM_CLOSE: the notes are saved before WM_ENDSESSION returns.
    auto savedAtOnce = std::make_shared<bool>(false);
    add(L"the notes are saved when Windows shuts down or signs out (5.11)",
        [=, this] {
            SetWindowTextW(notes_, L"shut down");
            SendMessageW(notes_, EM_SETMODIFY, TRUE, 0);
            SendMessageW(wnd_, WM_ENDSESSION, TRUE, 0);
            *savedAtOnce = notesFile() == "shut down";   // no timer of theirs can have saved them yet
        },
        [=] { return *savedAtOnce; });
    // Sort A to Z and Z to A on the notes' menu (5.12), sent as the menu sends them: the test opens no menus.
    auto sortNotesBy = [this](WORD item) { SendMessageW(wnd_, WM_COMMAND, item, 0); };
    auto selection = [this] {
        DWORD from = 0, to = 0;
        SendMessageW(notes_, EM_GETSEL, reinterpret_cast<WPARAM>(&from), reinterpret_cast<LPARAM>(&to));
        return std::to_wstring(from) + L"-" + std::to_wstring(to);
    };
    auto sortSeen = std::make_shared<std::wstring>();
    add(L"Sort A to Z on the notes' menu, nothing selected, sorts all their lines as file names sort, numbers by value "
        L"and blank lines last, selects them, and one Undo takes it back (5.12)",
        [=, this] {
            SetWindowTextW(notes_, L"pear\r\n10\r\n\r\nApple\r\n9");
            SendMessageW(notes_, EM_SETSEL, 3, 3);
            sortNotesBy(kSortNotes);
            *sortSeen = windowText(notes_) + L" " + selection();
            SendMessageW(notes_, EM_UNDO, 0, 0);
        },
        [=, this] {
            return *sortSeen == L"9\r\n10\r\nApple\r\npear\r\n 0-16" && windowText(notes_) == L"pear\r\n10\r\n\r\nApple\r\n9";
        });
    add(L"Sort Z to A with lines selected sorts the lines the selection touches, whole, and only them (5.12)",
        [=, this] {
            SetWindowTextW(notes_, L"a\r\nb\r\nc\r\nz");
            SendMessageW(notes_, EM_SETSEL, 3, 5);   // from the end of b's line into c's
            sortNotesBy(kSortNotesDown);
        },
        [=, this] { return windowText(notes_) == L"a\r\nc\r\nb\r\nz" && selection() == L"2-5"; });
    emptyNotes(L"(empty the notes again)");
    // Several notes (5.12): the strip over them has a tab for each and "+" last, the one shown chosen.
    auto strip = [this](int notes, int shown) {
        return TabCtrl_GetItemCount(notesBar_) == notes + 1 && TabCtrl_GetCurSel(notesBar_) == shown;
    };
    auto label = [this](int tab) {
        wchar_t text[64] = {};
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = text;
        item.cchTextMax = 64;
        TabCtrl_GetItem(notesBar_, tab, &item);
        return std::wstring(text);
    };
    auto chooseNote = [this](int tab) {   // as a click on a tab does: it is chosen, and the window told
        TabCtrl_SetCurSel(notesBar_, tab);
        NMHDR nm{notesBar_, UINT_PTR(GetDlgCtrlID(notesBar_)), UINT(TCN_SELCHANGE)};
        SendMessageW(wnd_, WM_NOTIFY, nm.idFrom, LPARAM(&nm));
    };
    auto wheelOnStrip = [=, this](int delta) {   // one step, with the cursor in the middle of the strip
        RECT bar = rectOf(notesBar_);
        SendMessageW(notesBar_, WM_MOUSEWHEEL, MAKEWPARAM(0, delta),
                     MAKELPARAM((bar.left + bar.right) / 2, (bar.top + bar.bottom) / 2));
    };
    auto noteSeen = std::make_shared<std::wstring>();   // what a note showed on the way
    add(L"a click on \"+\" over the notes shows a new one, empty and numbered 2, and the first is saved before it (5.12)",
        [=, this] {
            SetFocus(notes_);
            selfTestType(L"milk");
            chooseNote(1);
            *savedAtOnce = notesFile() == "milk\f";   // not two seconds after the typing
        },
        [=, this] {
            return *savedAtOnce && windowText(notes_).empty() && !SendMessageW(notes_, EM_CANUNDO, 0, 0) &&
                   strip(2, 1) && label(0) == L"1" && label(1) == L"2" && label(2) == L"+";
        });
    // Read on the strip itself, not drawn into a bitmap: the control asks for only the tabs again as another becomes
    // current, and the strip's foot under them kept the old current tab's white (5.2).
    add(L"a note's tab made current is white down to the strip's foot, and the one current before it gray again (5.2)",
        nullptr, [=, this] {
            RedrawWindow(notesBar_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);   // with "2" current
            TabCtrl_SetCurSel(notesBar_, 0);
            UpdateWindow(notesBar_);
            RECT bar{}, first{}, second{};
            GetClientRect(notesBar_, &bar);
            TabCtrl_GetItemRect(notesBar_, 0, &first);
            TabCtrl_GetItemRect(notesBar_, 1, &second);
            HDC dc = GetDC(notesBar_);
            auto rgb = [dc, foot = bar.bottom - 1](RECT tab) { return rgbText(GetPixel(dc, (tab.left + tab.right) / 2, foot)); };
            selfTest_->note = L"current " + rgb(first) + L", before " + rgb(second);
            ReleaseDC(notesBar_, dc);
            TabCtrl_SetCurSel(notesBar_, 1);
            return selfTest_->note == L"current 255,255,255, before 230,234,239";
        });
    add(L"the mouse wheel over the strip shows the note before and the one after, and each keeps its text (5.12)",
        [=, this] {
            selfTestType(L"tea");
            wheelOnStrip(WHEEL_DELTA);
            *noteSeen = windowText(notes_);
            wheelOnStrip(-WHEEL_DELTA);
        },
        [=, this] {
            return *noteSeen == L"milk" && windowText(notes_) == L"tea" && strip(2, 1) && label(1) == L"2" &&
                   notesFile() == "milk\ftea";
        });
    add(L"Ctrl+PgUp and Ctrl+PgDn in the notes show the note before and after, and past the last a new one (5.12)",
        [=, this] {
            SetFocus(notes_);
            selfTestKey(VK_PRIOR, true);
            *noteSeen = windowText(notes_);
            selfTestKey(VK_NEXT, true);
            selfTestKey(VK_NEXT, true);
            selfTestKey(VK_NEXT, true);   // on the new one, still empty: no other comes, and none is written
        },
        [=, this] {
            return *noteSeen == L"milk" && windowText(notes_).empty() && strip(3, 2) && label(2) == L"3" &&
                   notesFile() == "milk\ftea";
        });
    add(L"a note left empty goes when another is shown, and the notes after it move up (5.12)",
        [=, this] {
            wheelOnStrip(WHEEL_DELTA);   // from the new one
            SetFocus(notes_);
            selfTestKey(VK_PRIOR, true);
            SetWindowTextW(notes_, L"");   // the first, emptied
            SendMessageW(notes_, EM_SETMODIFY, TRUE, 0);
            selfTestKey(VK_NEXT, true);
        },
        [=, this] { return windowText(notes_) == L"tea" && strip(1, 0) && label(0) == L"1" && notesFile() == "tea"; });
    // Change note title on the notes' menu, sent as the menu sends it (5.12): the title in the box, quoted, if one came
    // over the note's tab with the focus and room for 20 characters.
    auto openTitleBox = [=, this] {
        SetFocus(notes_);
        SendMessageW(wnd_, WM_COMMAND, kNoteTitle, 0);
        RECT tab{}, box{};
        TabCtrl_GetItemRect(notesBar_, notePage_, &tab);
        GetWindowRect(titleBox_, &box);
        MapWindowPoints(nullptr, notesBar_, reinterpret_cast<POINT*>(&box), 2);
        bool there = titleBox_ && GetFocus() == titleBox_ && box.left == tab.left && box.top == tab.top &&
                     SendMessageW(titleBox_, EM_GETLIMITTEXT, 0, 0) == 20;
        return there ? L"\"" + windowText(titleBox_) + L"\"" : std::wstring(L"no box");
    };
    auto titleSeen = std::make_shared<std::wstring>();   // the boxes' titles, or the file with a second note shown
    add(L"Change note title on the notes' menu opens a box over the note's tab: Enter keeps the title typed, which the "
        L"tab shows in place of its number and the file in a first line; Esc keeps the one it had (5.12)",
        [=, this] {
            *titleSeen = openTitleBox();
            SetWindowTextW(titleBox_, L"Shopping & more");
            selfTestKey(VK_RETURN);
            *titleSeen += L" " + openTitleBox();
            SetWindowTextW(titleBox_, L"Other");
            selfTestKey(VK_ESCAPE);
        },
        [=, this] {
            selfTest_->note = L"boxes " + *titleSeen + L", tab \"" + label(0) + L"\"";
            return *titleSeen == L"\"\" \"Shopping & more\"" && !titleBox_ && GetFocus() == notes_ &&
                   label(0) == L"Shopping && more" && windowText(notes_) == L"tea" &&
                   notesFile() == "title: Shopping & more\r\ntea";
        });
    add(L"a click on another tab keeps the title typed, and the note, titled, stays though empty; blanks only take the "
        L"title away, the number back, and a note's own first line \"title: tea\" stays its text (5.12)",
        [=, this] {
            SetWindowTextW(notes_, L"");
            SendMessageW(notes_, EM_SETMODIFY, TRUE, 0);
            openTitleBox();
            SetWindowTextW(titleBox_, L"Work");
            chooseNote(1);   // a new one, as the last is titled
            *titleSeen = (strip(2, 1) && label(0) == L"Work" ? L"" : L"no second note, or no Work; ") +
                         std::wstring(L"file ") + (notesFile() == "title: Work\r\n" ? L"right" : L"wrong");
            chooseNote(0);   // the new one, empty, goes
            SetWindowTextW(notes_, L"title: tea");
            SendMessageW(notes_, EM_SETMODIFY, TRUE, 0);
            openTitleBox();
            SetWindowTextW(titleBox_, L"  ");
            selfTestKey(VK_RETURN);
        },
        [=, this] {
            selfTest_->note = *titleSeen;
            return *titleSeen == L"file right" && strip(1, 0) && label(0) == L"1" &&
                   windowText(notes_) == L"title: tea" && notesFile() == "title: \r\ntitle: tea";
        });
    auto notePlace = std::make_shared<std::pair<DWORD, LRESULT>>();   // a note's caret and first line in view, as left
    add(L"a note shown again has its caret and the lines in view where they were (5.12)",
        [=, this] {
            std::wstring lines;
            for (int i = 1; i <= 80; ++i) lines += L"line " + std::to_wstring(i) + L"\r\n";
            SetWindowTextW(notes_, lines.c_str());
            SendMessageW(notes_, EM_SETSEL, 100, 100);
            SendMessageW(notes_, EM_LINESCROLL, 0, 40);
            DWORD caret = 0;
            SendMessageW(notes_, EM_GETSEL, reinterpret_cast<WPARAM>(&caret), 0);
            *notePlace = {caret, SendMessageW(notes_, EM_GETFIRSTVISIBLELINE, 0, 0)};
            chooseNote(1);   // a new note, and back
            chooseNote(0);
        },
        [=, this] {
            DWORD caret = 0;
            SendMessageW(notes_, EM_GETSEL, reinterpret_cast<WPARAM>(&caret), 0);
            return notePlace->first == 100 && notePlace->second >= 30 && caret == notePlace->first &&
                   SendMessageW(notes_, EM_GETFIRSTVISIBLELINE, 0, 0) == notePlace->second && strip(1, 0);
        });
    add(L"Ctrl+Enter on a line of a second note goes there as well (5.12)",
        [=, this] {
            chooseNote(1);
            SetWindowTextW(notes_, L"sub");
            SetFocus(notes_);
            selfTestKey(VK_RETURN, true);
        },
        [=, this] {
            selfTest_->note = std::to_wstring(notePages_.size()) + L" notes, status: " + message();
            return at(path(L"sub"));
        });
    add(L"(back to the test folder, one note, empty)",
        [=, this] {
            SetWindowTextW(notes_, L"");
            chooseNote(0);   // the empty one goes
            SetWindowTextW(notes_, L"");
            SendMessageW(notes_, EM_SETMODIFY, TRUE, 0);
            saveNotes();
            open(dir, Nav::New);
        },
        [=, this] { return at(dir) && strip(1, 0) && notesFile().empty(); });
    // Picked items (5.13), picked as Pick on a file's menu picks: what the list's selection, or a path's, carries.
    auto pickFile = [this](const std::wstring& file) { pick(dataObject(wnd_, file).get()); };
    auto pickedSays = [this] {   // the status bar's right end, "" while it has none
        wchar_t text[64] = {};
        if (SendMessageW(status_, SB_GETPARTS, 0, 0) == 3) SendMessageW(status_, SB_GETTEXTW, 2, LPARAM(text));
        return std::wstring(text);
    };
    // Each with bytes and a time of its own, which a copy or a move must keep.
    auto pickTimes = std::make_shared<std::pair<FILETIME, FILETIME>>();
    auto pickedOnDisk = [=](const std::wstring& folder) {
        return sameOnDisk(path(folder + L"\\pick1.txt"), "first picked", pickTimes->first) &&
               sameOnDisk(path(folder + L"\\pick2.txt"), "second picked", pickTimes->second);
    };
    add(L"(files to pick, and folders to put them in)",
        [=, this] {
            SYSTEMTIME one{2019, 5, 0, 6, 7, 8, 9, 0}, two{2018, 10, 0, 11, 12, 13, 14, 0};
            SystemTimeToFileTime(&one, &pickTimes->first);
            SystemTimeToFileTime(&two, &pickTimes->second);
            writeDated(path(L"pick1.txt"), "first picked", pickTimes->first);
            writeDated(path(L"sub\\pick2.txt"), "second picked", pickTimes->second);
            CreateDirectoryW(path(L"picked").c_str(), nullptr);
            CreateDirectoryW(path(L"pickmoved").c_str(), nullptr);
        },
        [=] { return listed(L"pick1.txt") && listed(L"picked"); });
    add(L"files picked by Pick on their menu are picked once each and counted at the status bar's right end; they stay "
        L"where they are (5.13)",
        [=, this] {
            list_.select({L"pick1.txt"}, L"pick1.txt");
            pick(dataObject(wnd_, dir, list_.selectedItems()).get());   // as Pick does
            pickFile(path(L"sub\\pick2.txt"));
            pickFile(path(L"pick1.txt"));   // again
        },
        [=, this] {
            return picked_.size() == 2 && pickedSays() == L"2 items picked" && exists(path(L"pick1.txt")) &&
                   exists(path(L"sub\\pick2.txt"));
        });
    add(L"a screen reader is given the notes' tabs by name and the status bar's \"2 items picked\" (5.12, 5.13)", nullptr,
        [=, this] {
            auto read = [](HWND h) {   // the names of a control's parts as a screen reader gets them, | between
                std::wstring said;
                Com<IAccessible> acc;
                long count = 0;
                if (FAILED(AccessibleObjectFromWindow(h, OBJID_CLIENT, IID_PPV_ARGS(acc.put()))) ||
                    FAILED(acc->get_accChildCount(&count)))
                    return said;
                for (long i = 1; i <= count; ++i) {
                    VARIANT child{};
                    child.vt = VT_I4;
                    child.lVal = i;
                    BSTR name = nullptr;
                    said += L"|" + std::wstring(SUCCEEDED(acc->get_accName(child, &name)) && name ? name : L"");
                    SysFreeString(name);
                }
                return said + L"|";
            };
            std::wstring tabs = read(notesBar_), parts = read(status_);
            selfTest_->note = L"tabs " + tabs + L", status bar " + parts.substr(0, 80);
            return tabs.find(L"|1|+|") != std::wstring::npos && parts.find(L"|2 items picked|") != std::wstring::npos;
        });
    // A Move or Copy of them that Windows' copy engine gave up (Cancel or Skip in its box) leaves them picked (5.13).
    // The engine's box would wait on the desktop: its worker's reply that it gave up is the test's.
    add(L"a Move or Copy of them that Windows gave up leaves them picked (5.13)",
        [=, this] {
            std::vector<std::wstring> names;
            for (const PickedItem& item : picked_) names.push_back(item.name);
            putting_ = true;
            post(wnd_, WM_APP_PUT, 0, std::make_unique<PutDone>(PutDone{names}));
        },
        [=, this] { return !putting_ && picked_.size() == 2 && pickedSays() == L"2 items picked"; });
    add(L"(the folder picked shown)", [=, this] { open(path(L"picked"), Nav::New); },
        [=, this] { return at(path(L"picked")); });
    // Their menu takes the folder shown as it opens: one shown since (a load landed while it was up) gets nothing.
    add(L"Copy picked items here copies them into the folder shown, with Windows' copy engine on a worker; then none "
        L"are picked, and the status bar's right end goes. A folder no longer shown gets nothing (5.13)",
        [=, this] {
            pickedChoice(1002, path(L"pickmoved"));   // their menu's Copy here, opened there, another folder shown since
            putPicked(false, path(L"picked"));
        },
        [=, this] {
            return pickedOnDisk(L"picked") && exists(path(L"pick1.txt")) &&
                   !exists(path(L"pickmoved\\pick1.txt")) && picked_.empty() &&
                   SendMessageW(status_, SB_GETPARTS, 0, 0) == 2;
        });
    add(L"(the folder pickmoved shown)", [=, this] { open(path(L"pickmoved"), Nav::New); },
        [=, this] { return at(path(L"pickmoved")); });
    add(L"Move picked items here moves them there, from both their folders (5.13)",
        [=, this] {
            for (const wchar_t* file : {L"pick1.txt", L"sub\\pick2.txt"}) pickFile(path(file));
            putPicked(true, path(L"pickmoved"));
        },
        [=, this] {
            return pickedOnDisk(L"pickmoved") && !exists(path(L"pick1.txt")) && !exists(path(L"sub\\pick2.txt")) &&
                   picked_.empty();
        });
    add(L"(the picked files and their folders gone, back to the test folder)",
        [=, this] {
            for (const wchar_t* file : {L"pick1.txt", L"sub\\pick2.txt"}) DeleteFileW(path(file).c_str());
            for (const wchar_t* folder : {L"picked", L"pickmoved"}) deleteTree(path(folder));
            clearPicked();
            open(dir, Nav::New);
            SetFocus(list_.hwnd());
        },
        [=, this] { return at(dir) && !exists(path(L"picked")) && !exists(path(L"pickmoved")); });
    // In the list, as the user types there. The steps before end with Windows' copy engine, whose progress window can
    // give the focus to the window's frame as it closes, after the step that put it in the list: twice the keys went
    // nowhere then ("typed elsewhere"). The note says where the focus was, and the item the filter left focused.
    add(L"filter + Enter opens a folder, which starts unfiltered (5.4)",
        [=, this] {
            HWND was = GetFocus();
            SetFocus(list_.hwnd());
            selfTestType(L"sub");
            selfTest_->note = std::wstring(L"the focus was on ") +
                              (was == list_.hwnd() ? L"the list" : was == wnd_ ? L"the window's frame"
                               : was ? L"another window" : L"none") +
                              L", Enter on \"" + list_.focusedName() + L"\"";
            selfTestKey(VK_RETURN);
        },
        [=, this] { return at(path(L"sub")) && windowText(filter_).empty(); });
    add(L"Ctrl+V pastes with the Windows copy engine",
        [=, this] {
            for (const Item& it : listFolder(path(L"sub"), true).items) selfTest_->subBefore.insert(it.name);
            if (!testFileOnClipboard()) {
                selfTest_->note = L"the clipboard was not the test's: no paste";
                return;
            }
            writeFile(pasteMark(dir));
            if (exists(pasteMark(dir))) selfTestKey('V', true);
            else selfTest_->note = L"no mark beside the test folder: no paste";
        },
        [=, this] {
            // Only the test's file comes in. A cut made elsewhere just as the paste starts would bring someone's files
            // instead, slowly perhaps: until the test's own file is here and nothing else, the mark stays (7.2).
            bool pasted = false;
            std::wstring others;
            for (const Item& it : listFolder(path(L"sub"), true).items) {
                if (it.name == L"file1.txt") pasted = it.size == 1;   // a byte, as writeFile made it
                else if (!selfTest_->subBefore.count(it.name)) others += (others.empty() ? L"" : L", ") + it.name;
            }
            if (!others.empty()) selfTest_->note = L"not the test's: " + others;
            if (!pasted || !others.empty()) return false;
            DeleteFileW(pasteMark(dir).c_str());
            return true;
        }, 10000);
    add(L"pasted file appears in the list by itself", nullptr, [=, this] { return idle() && listed(L"file1.txt"); }, kNoticeMs);
    add(L"Paste shortcut makes a shortcut to the copied file",
        [=, this] {
            if (testFileOnClipboard()) pasteInto(wnd_, list_.dir(), true);
            else selfTest_->note = L"the clipboard was not the test's: no paste";
        },
        [=, this] {
            for (const Item& it : listFolder(path(L"sub"), false).items) {
                std::optional<ShortcutTarget> target = shortcutTarget(path(L"sub\\" + it.name));
                if (target && samePath(target->path, path(L"file1.txt"))) return true;
            }
            return false;
        }, 10000);
    // Ctrl+Shift+C: the paths as text, each quoted, one per line, as Explorer's Copy as path (5.4).
    auto quotedPaths = [=, this] {
        std::wstring text;
        for (const std::wstring& name : list_.selectedNames())
            text += (text.empty() ? L"\"" : L"\r\n\"") + joinPath(list_.dir(), name) + L"\"";
        return text;
    };
    add(L"Ctrl+Shift+C copies the selection's full paths, quoted and one per line, as Explorer's Copy as path",
        [=, this] {
            SetFocus(list_.hwnd());
            list_.selectAll();
            selfTestKey('C', true, true);
        },
        [=, this] {
            size_t n = list_.selectedNames().size();
            return n >= 2 && clipboardText() == quotedPaths() &&
                   statusMessage() == std::to_wstring(n) + L" path(s) copied";
        }).copies = true;
    add(L"with nothing selected, it copies the folder's own path",
        [=, this] {
            list_.select({}, L"");
            selfTestKey('C', true, true);
        },
        [=, this] { return clipboardText() == L"\"" + path(L"sub") + L"\"" && statusMessage() == L"1 path(s) copied"; })
        .copies = true;
    // NTFS takes any UTF-16 in a name, a lone surrogate too: such a path is copied as it is, with no U+FFFD in it.
    std::wstring lone = path(L"sub\\lone\xD800.txt");
    add(L"(a file whose name holds a lone surrogate)",
        [=, this] {
            writeFile(lone);
            refresh();
        },
        [=, this] { return idle() && listed(leafName(lone)); });
    add(L"Ctrl+Shift+C copies a path that holds a lone surrogate as it is",
        [=, this] {
            list_.select({leafName(lone)}, leafName(lone));
            selfTestKey('C', true, true);
        },
        [=, this] { return clipboardText() == L"\"" + lone + L"\""; })
        .copies = true;
    add(L"(remove that file)", [=, this] { if (removeFile(lone)) refresh(); },
        [=, this] {
            if (exists(lone)) {
                if (removeFile(lone)) refresh();
                return false;
            }
            return !listed(leafName(lone)) && idle();
        });
    add(L"Backspace goes up and selects the folder you came from, and the status bar says so the first time",
        [=, this] { selfTestKey(VK_BACK); },
        [=, this] {
            return at(dir) && list_.focusedName() == L"sub" && list_.selectedNames().size() == 1 &&
                   statusMessage() == L"Up (Alt+Left goes back)";
        });
    add(L"Alt+Left goes back", [=, this] { selfTestKey(VK_LEFT, false, false, true); }, [=, this] { return at(path(L"sub")); });
    add(L"Alt+Right goes forward", [=, this] { selfTestKey(VK_RIGHT, false, false, true); }, [=, this] { return at(dir); });
    // Home (5.1): the user folder while no other is chosen. The Home button's menu (picked as it would pick, the
    // self-test opens no menu) makes this tab's folder Home, which the button and Alt+Home then open, and the user
    // folder again. A chosen Home that can't be read as the window starts gives way to the user folder, and the status
    // bar says why (5.10): the start's read is its first tab's switch, made here by a new tab. The user folder itself
    // is never listed here: what it holds, and the shell's add-ons for it, are the user's, not the test's.
    std::wstring user = knownFolder(FOLDERID_Profile);
    add(L"Home is the user folder while no other is chosen", nullptr, [=, this] { return samePath(home(), user); });
    add(L"(sub)", [=, this] { open(path(L"sub"), Nav::New); }, [=, this] { return at(path(L"sub")); });
    add(L"\"Make this folder Home\" makes the folder shown Home, and says so", [=, this] { setHome(tab().path); },
        [=, this] {
            return samePath(home(), path(L"sub")) &&
                   statusMessage() == L"Home is now \"" + locationText(path(L"sub")) + L"\"";
        });
    add(L"(the test folder)", [=, this] { open(dir, Nav::New); }, [=, this] { return at(dir); });
    // Its menu acts on the folder shown as it opened (here `sub`): a load can land while it is up.
    add(L"\"Make this folder Home\" makes the folder Home's menu opened on Home, not one shown since (5.1)",
        [=, this] { homeChoice(1, path(L"sub")); }, [=, this] { return samePath(home(), path(L"sub")) && at(dir); });
    add(L"the Home button opens Home",
        [=, this] { SendMessageW(wnd_, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(home_), BN_CLICKED), LPARAM(home_)); },
        [=, this] { return at(path(L"sub")); });
    add(L"(the test folder again)", [=, this] { open(dir, Nav::New); }, [=, this] { return at(dir); });
    add(L"Alt+Home opens Home", [=, this] { selfTestKey(VK_HOME, false, false, true); },
        [=, this] { return at(path(L"sub")); });
    add(L"\"Reset Home to user folder\" makes the user folder Home again, and says so", [=, this] { setHome(L""); },
        [=, this] { return samePath(home(), user) && statusMessage() == L"Home is your user folder again"; });
    add(L"a chosen Home that can't be read as the window starts gives way to the user folder, which says why",
        [=, this] {
            chosenHome_ = path(L"no such home");
            homeStarting_ = true;
            newTab(path(L"no such home"), true);
        },
        [=, this] {   // the user folder taken in its place, not yet listed (the next step closes its tab first)
            std::wstring why = L"Home \"" + locationText(path(L"no such home")) + L"\" is not available";
            return samePath(tab().path, user) && statusMessage().starts_with(why);
        });
    // From here on Home is the test folder: a new tab opens Home (5.7), and the user folder is never listed here.
    add(L"(close that tab, the test folder Home, back to it)",
        [=, this] {
            chosenHome_ = dir;
            closeTab(active_);
            open(dir, Nav::New);
        },
        oneTabHome);
    add(L"Ctrl+Shift+N creates a folder and starts renaming it", [=, this] { selfTestKey('N', true, true); },
        [=, this] { return idle() && list_.renaming() && isDirectory(path(L"New folder")); });
    add(L"Enter in the rename box renames the new folder",
        [=, this] {
            renameTo(L"made");
        },
        [=, this] { return idle() && isDirectory(path(L"made")) && !exists(path(L"New folder")) && list_.focusedName() == L"made"; });
    auto removeNewFolders = [&](const wchar_t* name) {   // a step that cancels the rename, and removes the new folders
        add(name,
            [=, this] {
                cancelRename();
                RemoveDirectoryW(path(L"New folder").c_str());
                RemoveDirectoryW(path(L"New folder (2)").c_str());
                refresh();
            },
            [=, this] { return idle() && !listed(L"New folder") && !listed(L"New folder (2)"); });
    };
    add(L"Ctrl+Shift+N while a refresh is pending still selects and renames the new folder afterwards",
        [=, this] {
            SetFocus(list_.hwnd());
            refresh();   // a load is in flight, as after F5 or a change notification on a slow folder
            selfTestKey('N', true, true);
        },
        [=, this] {
            // "New folder (2)" if the folder of the earlier step is still there (its rename could not run)
            return idle() && list_.renaming() && list_.focusedName().starts_with(L"New folder");
        });
    removeNewFolders(L"(cancel that rename and remove the folder)");
    add(L"with a \"New folder\" there, Ctrl+Shift+N makes \"New folder (2)\" and starts renaming it (5.8)",
        [=, this] {
            CreateDirectoryW(path(L"New folder").c_str(), nullptr);
            SetFocus(list_.hwnd());
            selfTestKey('N', true, true);
        },
        [=, this] {
            return idle() && list_.renaming() && list_.focusedName() == L"New folder (2)" &&
                   isDirectory(path(L"New folder (2)"));
        });
    removeNewFolders(L"(cancel that rename and remove both folders)");
    // The empty space's menu is Windows': its New > Folder makes a folder but starts no rename outside Explorer. It is
    // Qoqdir's own New folder instead, called here as the menu calls it.
    add(L"New > Folder on the empty space's menu makes \"New folder\" and starts renaming it, as Ctrl+Shift+N (5.8)",
        [=, this] {
            SetFocus(list_.hwnd());
            backgroundVerb(L"NewFolder", dir);
        },
        [=, this] {
            return idle() && list_.renaming() && list_.focusedName() == L"New folder" && isDirectory(path(L"New folder"));
        });
    removeNewFolders(L"(cancel that rename and remove the folder)");
    // New folder's reply that comes in a later visit to its folder (on a slow share the user went on and came back)
    // leaves that visit as it is: no name box opens there (4.6). The late reply is the test's, posted as its worker
    // posts one, after the list went to sub and back.
    auto madeVisit = std::make_shared<std::pair<UINT, int>>();   // the visit it was asked in, and the replies before
    add(L"(a folder to name)",
        [=, this] {
            CreateDirectoryW(path(L"late").c_str(), nullptr);
            refresh();
        },
        [=, this] { return idle() && listed(L"late"); });
    add(L"(the list to sub)",
        [=, this] {
            *madeVisit = {list_.visit(), newFoldersDone_};
            open(path(L"sub"), Nav::New);
        },
        [=, this] { return at(path(L"sub")); });
    add(L"(and back: a later visit to the folder)", [=, this] { goBack(); }, [=, this] { return at(dir) && listed(L"late"); });
    add(L"New folder's reply in a later visit to its folder opens no name box there (4.6)",
        [=, this] { post(wnd_, WM_APP_NEWFOLDER, 0, std::make_unique<FolderMade>(FolderMade{madeVisit->first, L"late"})); },
        [=, this] {
            return GetTickCount64() - selfTest_->startTick >= 600 && newFoldersDone_ == madeVisit->second + 1 && idle() &&
                   !list_.renaming();
        });
    add(L"(remove that folder)",
        [=, this] {
            cancelRename();
            RemoveDirectoryW(path(L"late").c_str());
            refresh();
        },
        [=, this] { return idle() && !listed(L"late"); });
    // A click on a column header sorts by it (5.4): names and types start A to Z, dates and sizes with the newest or
    // largest, and a second click on the same column turns the order round. The list's own notice, as a click sends it.
    auto sortsSeen = std::make_shared<std::wstring>();
    add(L"a column header's click sorts by it, dates and sizes newest or largest first, and a second click turns the "
        L"order round (5.4)",
        [=, this] {
            sortsSeen->clear();
            list_.setSort(SortKey::Name, true);   // as a run starts
            for (SortKey key : {SortKey::Size, SortKey::Size, SortKey::Modified, SortKey::Name, SortKey::Name,
                                SortKey::Type, SortKey::Name}) {
                NMLISTVIEW click{};
                click.hdr = {list_.hwnd(), UINT_PTR(GetDlgCtrlID(list_.hwnd())), UINT(LVN_COLUMNCLICK)};
                click.iSubItem = int(key);
                onNotify(&click.hdr);
                *sortsSeen += std::to_wstring(int(list_.sortKey())) + (list_.sortAscending() ? L"+ " : L"- ");
            }
            selfTest_->note = *sortsSeen;
        },
        // Size, Size again, Modified, Name, Name again, Type, Name: the last leaves the list as it was, by name A to Z.
        [=] { return *sortsSeen == L"3- 3+ 1- 0+ 0- 2+ 0+ "; });
    add(L"F2 selects the name without its extension",
        [=, this] { SetFocus(list_.hwnd()); selfTestType(L"file2"); selfTestKey(VK_DOWN); selfTestKey(VK_F2); },
        [=, this] {
            DWORD from = 0, to = 0;
            HWND edit = ListView_GetEditControl(list_.hwnd());
            if (edit) SendMessageW(edit, EM_GETSEL, WPARAM(&from), LPARAM(&to));
            return edit && editText() == L"file2.txt" && from == 0 && to == 5;
        });
    add(L"typing a new name keeps the extension",
        [=, this] {
            SendMessageW(ListView_GetEditControl(list_.hwnd()), EM_REPLACESEL, TRUE, LPARAM(L"renamed"));
            if (list_.renaming()) selfTestKey(VK_RETURN);
        },
        [=, this] { return idle() && exists(path(L"renamed.txt")) && !exists(path(L"file2.txt")); });
    add(L"Rename on the item menu renames the selected item, not one the keyboard left the focus on",
        [=, this] {
            SetWindowTextW(filter_, L"");   // the F2 step typed "file2" into it
            int row = focusRow(L"file1.txt");
            list_.focusRow(row + 1);   // as Ctrl+Down leaves it: the focus moves, the selection stays
            itemVerb(L"rename", menuItems());
        },
        [=, this] { return list_.renaming() && editText() == L"file1.txt"; });
    add(L"(cancel that rename)", [=, this] { cancelRename(); },
        [=, this] { return !list_.renaming(); });
    add(L"F2 renames the selected item too, not one the keyboard left the focus on",
        [=, this] {
            int row = focusRow(L"file1.txt");
            list_.focusRow(row + 1);   // as Ctrl+Down leaves it: the focus moves, the selection stays
            selfTestKey(VK_F2);
        },
        [=, this] { return list_.renaming() && editText() == L"file1.txt"; });
    add(L"(cancel that rename)", [=, this] { cancelRename(); },
        [=, this] { return !list_.renaming(); });
    // Renamed to its own name, or to none, an item stays as it is: nothing goes to Windows (4.8), which would ask about
    // an empty name in a box. What the box's close handed on is taken back at once, so a build that hands it on shows
    // no box either.
    auto handedOn = std::make_shared<std::wstring>();
    add(L"a rename to the same name, or to an empty one, does nothing (4.8)",
        [=, this] {
            handedOn->clear();
            for (const wchar_t* typed : {L"file1.txt", L""}) {
                focusRow(L"file1.txt");
                selfTestKey(VK_F2);
                renameTo(typed);
                if (!rename_.path.empty()) *handedOn += L"\"" + std::wstring(typed) + L"\" ";
                rename_ = {};
            }
            selfTest_->note = handedOn->empty() ? L"nothing handed on" : L"handed on: " + *handedOn;
        },
        [=, this] { return handedOn->empty() && !list_.renaming() && exists(path(L"file1.txt")); });
    // The menu is modal, and a reload can land while it is open: one with a new file above the item the menu is for
    // keeps that item selected, a row further down.
    auto menu = std::make_shared<MenuItems>();
    add(L"(an item menu opened on file1.txt, and a file that sorts above it comes in while it is open)",
        [=, this] {
            list_.select({L"file1.txt"}, L"file1.txt");
            *menu = menuItems();
            writeFile(path(L"aaa above.txt"));
            refresh();
        },
        [=, this] {
            return idle() && listed(L"aaa above.txt") &&
                   list_.selectedNames() == std::vector<std::wstring>{L"file1.txt"};
        });
    add(L"Rename on that menu then renames the item it was opened on, not the one now in its row",
        [=, this] {
            SetFocus(list_.hwnd());
            itemVerb(L"rename", *menu);
        },
        [=, this] { return list_.renaming() && editText() == L"file1.txt"; });
    add(L"(cancel that rename)", [=, this] { cancelRename(); },
        [=, this] { return !list_.renaming(); });
    removeListed(L"(remove the new file)", L"aaa above.txt");
    // A delete's reply asks for a refresh when the recycle is done (WM_APP_DELETED), which can be while another item
    // is being renamed: it waits for the rename, as one the folder's watch asks for does (4.2).
    add(L"a refresh asked for while a rename is open, as a delete's reply does, waits for the rename (4.2)",
        [=, this] {
            focusRow(L"file1.txt");
            selfTestKey(VK_F2);
            SetWindowTextW(ListView_GetEditControl(list_.hwnd()), L"typed.txt");
            refresh(ViewState::selecting(L"file1.txt"));
        },
        [=, this] { return list_.renaming() && editText() == L"typed.txt" && refreshQueued_; });
    add(L"(cancel that rename: the refresh then runs)", [=, this] { cancelRename(); },
        [=, this] { return !list_.renaming() && !refreshQueued_ && idle(); });
    add(L"a refresh that lands during a rename waits for it",
        [=, this] {
            SetWindowTextW(filter_, L"");
            writeFile(path(L"added.txt"));   // sorts first, so every other file moves down one row
            rows = list_.count();
            refresh();                       // lands while the rename box below is open
            focusRow(L"\u5831\u544A.pdf");   // untouched by the steps above
            selfTestKey(VK_F2);
            SetWindowTextW(ListView_GetEditControl(list_.hwnd()), L"renamed2.pdf");
        },
        [=, this] { return idle() && list_.renaming() && editText() == L"renamed2.pdf" && list_.count() == rows; });
    add(L"Enter then renames the right file, and the refresh runs",
        [=, this] { if (list_.renaming()) selfTestKey(VK_RETURN); },
        [=, this] {
            return idle() && !list_.renaming() && exists(path(L"renamed2.pdf")) && !exists(path(L"\u5831\u544A.pdf")) &&
                   listed(L"added.txt");
        });
    // Windows can name a renamed item otherwise than typed: "b (2).txt" when b.txt is taken (once the user agrees), or
    // without the trailing spaces typed. What it made is selected, not the name typed.
    add(L"(a file to rename)", [=, this] { writeFile(path(L"spaced.txt")); refresh(); },
        [=, this] { return idle() && listed(L"spaced.txt"); });
    add(L"after a rename that Windows names otherwise than typed (it drops trailing spaces), the item it made is "
        L"selected (4.6)",
        [=, this] {
            focusRow(L"spaced.txt");
            selfTestKey(VK_F2);
            renameTo(L"trimmed.txt  ");
        },
        [=, this] {
            return idle() && exists(path(L"trimmed.txt")) &&
                   list_.selectedNames() == std::vector<std::wstring>{L"trimmed.txt"};
        });
    removeListed(L"(remove the renamed file)", L"trimmed.txt");
    // What the Recycle Bin of the test folder's drive holds: one more after a Delete, which must not delete for good.
    // Counted on a thread of the test's own: Windows reads every deleted item's record for it, which took 0.3 s with
    // 900 in the bin, and once 5 s while a delete was writing there, on the window's thread, whose waits steps measure.
    struct BinCount {
        std::atomic<long long> items = -3;   // -3: not counted, -2: counting, -1: it failed
    };
    auto countBin = [dir](const std::shared_ptr<BinCount>& c) {
        c->items = -2;
        std::thread([c, dir] {
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            SHQUERYRBINFO bin{};
            bin.cbSize = sizeof bin;
            c->items = SUCCEEDED(SHQueryRecycleBinW(dir.c_str(), &bin)) ? bin.i64NumItems : -1;
            CoUninitialize();
        }).detach();
    };
    auto binBefore = std::make_shared<BinCount>(), binAfter = std::make_shared<BinCount>();
    add(L"(the Recycle Bin counted)", [=] { countBin(binBefore); }, [=] { return binBefore->items >= 0; }, 30000);
    add(L"Delete moves the file to the Recycle Bin and selects the item after it",
        [=, this] {
            SetWindowTextW(filter_, L"");   // unfiltered, so there is an item after it (4.6)
            int row = focusRow(L"file10.txt");
            next = row >= 0 && row + 1 < list_.count() ? list_.at(row + 1).name : L"";
            binAfter->items = -3;
            waitsFrom();
            selfTestKey(VK_DELETE);
            // Listed until the reload lands, but it must not stay selected (a second Delete would fail).
            if (!list_.selection().empty()) selfTest_->note = L"the deleted file stayed selected until the reload";
        },
        [=, this] {
            int stall = waitedMs();
            if (stall >= 100) selfTest_->note = waitedNote(stall);
            if (!idle() || exists(path(L"file10.txt")) || list_.selectedNames() != std::vector<std::wstring>{next} ||
                !selfTest_->note.empty())
                return false;
            long long after = binAfter->items;
            if (after == -3 || (after != -2 && after <= binBefore->items)) countBin(binAfter);   // again: not in yet
            return after > binBefore->items;
        },
        30000);
    // A big delete takes minutes: what it selects afterwards is about its own folder, not one shown since.
    auto readsSince = std::make_shared<UINT>(0);
    auto keptName = std::make_shared<std::wstring>();
    add(L"(a file to delete)", [=, this] { writeFile(path(L"doomed.txt")); refresh(); },
        [=, this] { return idle() && listed(L"doomed.txt"); });
    add(L"(Delete it, and open sub before the delete is done)",
        [=, this] {
            focusRow(L"doomed.txt");
            selfTestKey(VK_DELETE);
            open(path(L"sub"), Nav::New);
            *readsSince = generation_;
        },
        [=, this] {
            if (!at(path(L"sub")) || exists(path(L"doomed.txt"))) return false;
            *keptName = list_.count() > 0 ? list_.at(list_.count() - 1).name : L"";
            list_.select({*keptName}, *keptName);
            return true;
        },
        10000);
    add(L"a Delete that is done after the tab went to another folder leaves that folder as it is (4.6)", nullptr,
        [=, this] {
            selfTest_->note = std::to_wstring(generation_ - *readsSince) + L" read(s)";
            std::vector<std::wstring> kept;
            if (!keptName->empty()) kept.push_back(*keptName);
            // 0.8 s of nothing: the delete's reply comes as soon as the file is gone.
            return GetTickCount64() - selfTest_->startTick >= 800 && generation_ == *readsSince &&
                   list_.selectedNames() == kept;
        });
    backHome(L"(back to the test folder)");
    add(L"files created by other programs appear by themselves, and the selection stays (4.5)",
        [=, this] {
            SetWindowTextW(filter_, L"");
            list_.select({L"file1.txt"}, L"file1.txt");
            writeFile(path(L"external.txt"));
        },
        [=, this] { return idle() && listed(L"external.txt") && list_.focusedName() == L"file1.txt"; }, kNoticeMs);
    // A burst of changes is read once, not once for each (4.5): the folder is read again once each 0.4 s at most. Here
    // the folder's watch tells of a change at every tick of the window's timer for a second, played by the test:
    // Windows itself sends one notice for many changes made at once, so files made by the test would not show it.
    // And the changes show while they still come, as during a long copy into the folder: not only once they stop.
    struct Burst { int notices = 0, readsBefore = 0, readsWhileComing = -1; };
    auto burst = std::make_shared<Burst>();
    add(L"(an empty folder for a burst of changes)",
        [=, this] {
            CreateDirectoryW(path(L"burst").c_str(), nullptr);
            open(path(L"burst"), Nav::New);
        },
        [=, this] { return at(path(L"burst")) && list_.count() == 0; });
    add(L"twenty notices of a change in one second read the folder again a few times, not once for each (4.5)",
        [=, this] { *burst = {0, loadsDone_, -1}; },
        [=, this] {
            if (burst->notices < 20) {
                if (++burst->notices == 20) burst->readsWhileComing = loadsDone_ - burst->readsBefore;
                onFolderChanged({});
            }
            int reads = loadsDone_ - burst->readsBefore;
            selfTest_->note = std::to_wstring(burst->notices) + L" notices, " + std::to_wstring(reads) + L" read(s), " +
                              std::to_wstring(burst->readsWhileComing) + L" while they came";
            return burst->notices == 20 && idle() && !refreshQueued_ && reads <= 5 && burst->readsWhileComing >= 1;
        });
    add(L"(back, and remove that folder)", [=, this] { open(dir, Nav::New); },
        [=, this] {
            if (at(dir) && exists(path(L"burst"))) deleteTree(path(L"burst"));
            return at(dir) && !exists(path(L"burst"));
        });
    add(L"opening a folder", [=, this] { CreateDirectoryW(path(L"gone").c_str(), nullptr); open(path(L"gone"), Nav::New); },
        [=, this] { return at(path(L"gone")); });
    add(L"...that another program deletes stays in its tab, shown as not available",
        [=, this] { RemoveDirectoryW(path(L"gone").c_str()); },
        [=, this] { return at(path(L"gone")) && list_.count() == 0 && statusHas(L"not available"); }, kNoticeMs);
    // The tab keeps its gone folder (4.3), which a command must not get as its working folder.
    add(L"(F5 while it is still gone keeps it shown as not available)", [=, this] { selfTestKey(VK_F5); },
        [=, this] { return at(path(L"gone")) && list_.count() == 0 && statusHas(L"not available"); });
    auto commandsBefore = std::make_shared<UINT>(0);   // typed commands before a step's own: it must start one
    add(L"a command typed there still runs (the dead folder is not its working folder)",
        [=, this] {
            *commandsBefore = commands_;
            goTo(L"rundll32");
        },
        [=, this] {
            return commands_ == *commandsBefore + 1 && commandsDone_ == commands_ && at(path(L"gone")) &&
                   statusHas(L"not available");
        });
    add(L"F5 tries again once it is back", [=, this] { CreateDirectoryW(path(L"gone").c_str(), nullptr); selfTestKey(VK_F5); },
        [=, this] { return at(path(L"gone")) && list_.shows(path(L"gone")) && !statusHas(L"not available"); });
    add(L"...and one that another program renames is shown as not available too (4.5)",
        [=, this] { MoveFileW(path(L"gone").c_str(), path(L"gone2").c_str()); },
        [=, this] { return at(path(L"gone")) && list_.count() == 0 && statusHas(L"not available"); }, kNoticeMs);
    add(L"(its name back, and F5 shows it)",
        [=, this] {
            MoveFileW(path(L"gone2").c_str(), path(L"gone").c_str());
            selfTestKey(VK_F5);
        },
        [=, this] { return at(path(L"gone")) && list_.shows(path(L"gone")) && !statusHas(L"not available"); });
    add(L"(back up to the test folder)", [=, this] { SetFocus(list_.hwnd()); selfTestKey(VK_BACK); }, [=, this] { return at(dir); });
    add(L"(sub)", [=, this] { open(path(L"sub"), Nav::New); }, [=, this] { return at(path(L"sub")); });
    add(L"Ctrl+T opens a new tab on Home, not on the folder shown, as Explorer does (5.7)", [=, this] { selfTestKey('T', true); },
        [=, this] { return tabs_.size() == 2 && active_ == 1 && at(dir) && samePath(tabs_[0].path, path(L"sub")); });
    add(L"Ctrl+W closes it", [=, this] { selfTestKey('W', true); },
        [=, this] { return tabs_.size() == 1 && at(path(L"sub")); });
    // A closed tab comes back where it was, with its history and selection (5.7): one that went to sub and back, so
    // that its Forward leads to sub, with sub selected.
    add(L"(a second tab on Home)", [=, this] { selfTestKey('T', true); },
        [=, this] { return tabs_.size() == 2 && active_ == 1 && at(dir) && idle(); });
    add(L"(sub in it)", [=, this] { open(path(L"sub"), Nav::New); }, [=, this] { return at(path(L"sub")) && idle(); });
    add(L"(back)", [=, this] { goBack(); }, [=, this] { return at(dir) && idle(); });
    add(L"(sub selected)", [=, this] { list_.select({L"sub"}, L"sub"); },
        [=, this] { return list_.selectedNames() == std::vector<std::wstring>{L"sub"}; });
    add(L"Ctrl+W says in the status bar that Ctrl+Shift+T brings the tab back (5.7)", [=, this] { selfTestKey('W', true); },
        [=, this] {
            return tabs_.size() == 1 && at(path(L"sub")) && idle() && statusHas(L"Ctrl+Shift+T brings it back");
        });
    add(L"Ctrl+Shift+T reopens the closed tab where it was, with its history and selection (5.7)",
        [=, this] { selfTestKey('T', true, true); },
        [=, this] {
            return tabs_.size() == 2 && active_ == 1 && at(dir) && idle() && tab().forward.size() == 1 &&
                   samePath(tab().forward.back(), path(L"sub")) &&
                   list_.selectedNames() == std::vector<std::wstring>{L"sub"};
        });
    add(L"Ctrl+Shift+T with no closed tab left opens none, and says so (5.7)",
        [=, this] {
            closed_.clear();   // the tabs earlier steps closed
            selfTestKey('T', true, true);
        },
        [=, this] { return tabs_.size() == 2 && active_ == 1 && statusHas(L"No closed tab to reopen"); });
    add(L"(close it again)", [=, this] { closeTab(1); },
        [=, this] { return tabs_.size() == 1 && at(path(L"sub")) && idle(); });
    add(L"(back to the test folder)", [=, this] { open(dir, Nav::New); }, oneTabHome);
    add(L"Ctrl+W on the last tab keeps it (the last tab cannot be closed)", [=, this] { selfTestKey('W', true); },
        oneTabHome);
    add(L"Ctrl+Shift+PgDn moves the tab one place right, and no further; it stays the current tab",
        [=, this] {
            newTab(path(L"sub"), false);   // a second tab, right of this one
            selfTestKey(VK_NEXT, true, true);
            selfTestKey(VK_NEXT, true, true);
        },
        [=, this] {
            return tabs_.size() == 2 && samePath(tabs_[0].path, path(L"sub")) && active_ == 1 &&
                   TabCtrl_GetCurSel(tabBar_) == 1 && at(dir);
        });
    add(L"Ctrl+Shift+PgUp moves it back, and no further",
        [=, this] {
            selfTestKey(VK_PRIOR, true, true);
            selfTestKey(VK_PRIOR, true, true);
        },
        [=, this] {
            return tabs_.size() == 2 && samePath(tabs_[1].path, path(L"sub")) && active_ == 0 &&
                   TabCtrl_GetCurSel(tabBar_) == 0 && at(dir);
        });
    add(L"(close that tab)", [=, this] { closeTab(1); }, oneTabHome);
    auto dragAlongBar = [this, tabRect](int from, int x) {   // a mouse drag of tab 'from' to x, as the tab bar gets it
        RECT r = tabRect(from);
        int y = (r.top + r.bottom) / 2;
        SendMessageW(tabBar_, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM((r.left + r.right) / 2, y));
        SendMessageW(tabBar_, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x, y));
        SendMessageW(tabBar_, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
    };
    auto wheel = [this, tabPoint](int delta) {   // the mouse wheel turned with the cursor over the tab bar
        POINTL pt = tabPoint(0);
        SendMessageW(tabBar_, WM_MOUSEWHEEL, MAKEWPARAM(0, delta), MAKELPARAM(pt.x, pt.y));
    };
    add(L"pressing a tab makes it current at once, and dragging it along the bar moves it past the others "
        L"(a slip just into the next tab moves nothing)",
        [=, this] {
            newTab(path(L"sub"), false);
            newTab(L"", false);   // tabs: the test folder, sub, This PC
            dragAlongBar(0, tabRect(1).left + 1);   // a slip during a click, short of the next tab's middle
            dragAlongBar(1, tabRect(2).right - 1);
        },
        [=, this] {
            return tabs_.size() == 3 && samePath(tabs_[0].path, dir) && tabs_[1].path.empty() && active_ == 2 &&
                   TabCtrl_GetCurSel(tabBar_) == 2 && at(path(L"sub"));
        });
    add(L"dragging it back to the start puts it first", [=, this] { dragAlongBar(2, tabRect(0).left + 1); },
        [=, this] {
            return samePath(tabs_[1].path, dir) && tabs_[2].path.empty() && active_ == 0 &&
                   TabCtrl_GetCurSel(tabBar_) == 0 && at(path(L"sub"));
        });
    add(L"a touchpad's small steps over the tabs add up to one wheel step",
        [=, this] { for (int i = 0; i < 4; ++i) wheel(-30); },   // four small steps make one
        [=, this] { return active_ == 1 && at(dir); });
    add(L"a wheel step shows the next tab, and past the last it stops",
        [=, this] {
            wheel(-120);
            wheel(-120);   // past the last tab: nothing
        },
        [=, this] { return active_ == 2 && at(L""); });
    add(L"turning the wheel the other way goes back to the first tab, and stops there",
        [=, this] { for (int i = 0; i < 3; ++i) wheel(120); },
        [=, this] { return active_ == 0 && at(path(L"sub")); });
    // In the title bar the tabs start a little under the window's top, which a maximized window's meets the screen's
    // edge at: a mouse pushed up there is over the window, not the tabs (5.2).
    auto wheelAtTop = [this, tabPoint](int delta) {   // the wheel turned at the window's top edge, over the first tab
        POINTL pt = tabPoint(0);
        POINT edge{0, 0};
        ClientToScreen(wnd_, &edge);
        SendMessageW(wnd_, WM_MOUSEWHEEL, MAKEWPARAM(0, delta), MAKELPARAM(pt.x, edge.y));
    };
    add(L"the wheel at the window's top edge, above the tabs, switches them too (5.2)", [=] { wheelAtTop(-120); },
        [=, this] { return active_ == 1 && at(dir); });
    add(L"(and back)", [=] { wheelAtTop(120); }, [=, this] { return active_ == 0 && at(path(L"sub")); });
    // The current tab's ×, pressed as the mouse would (5.7). A double-click's time first: the press that made a tab
    // current, a few steps back, keeps its × from closing for that long, and a step here would pass for that alone.
    auto clickClose = [this](bool upOnIt) {   // the button down on the current tab's ×, and up there or on its name
        RECT x = tabCloseBox(tabBar_, active_);
        POINT c{(x.left + x.right) / 2, (x.top + x.bottom) / 2};
        SendMessageW(tabBar_, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(c.x, c.y));
        SendMessageW(tabBar_, WM_LBUTTONUP, 0, MAKELPARAM(upOnIt ? c.x : c.x - 3 * (x.right - x.left), c.y));
    };
    add(L"(a double-click's time)", nullptr,
        [=, this] { return GetTickCount64() - selfTest_->startTick > GetDoubleClickTime() + 100; });
    add(L"a press on the current tab's × that comes up off it closes nothing (5.7)", [=] { clickClose(false); },
        [=, this] { return tabs_.size() == 3 && active_ == 0 && at(path(L"sub")); });
    add(L"a click on the current tab's × closes it (5.7)", [=] { clickClose(true); },
        [=, this] { return tabs_.size() == 2 && active_ == 0; });   // at once: the next step must come soon after
    add(L"a click at once on the × that slid under the pointer closes nothing, as a double-click would, and the "
        L"status bar says Ctrl+Shift+T brings the closed one back (5.7)",
        [=] { clickClose(true); },
        [=, this] {   // a while first: a close the click posted would come after the step looked
            return GetTickCount64() - selfTest_->startTick >= 300 && tabs_.size() == 2 && active_ == 0 && at(dir) &&
                   idle() && statusHas(L"Ctrl+Shift+T brings it back");
        });
    add(L"(Ctrl+Shift+T brings it back)", [=, this] { selfTestKey('T', true, true); },
        [=, this] { return tabs_.size() == 3 && active_ == 0 && at(path(L"sub")) && samePath(tabs_[1].path, dir); });
    add(L"the current tab's name, and only its, starts with a bullet", nullptr, [=, this] {
        for (int i = 0; i < int(tabs_.size()); ++i)
            if (caption(i).starts_with(L"• ") != (i == active_)) return false;
        return true;
    });
    // A drag over another tab shows that one as current while it is there (tabDropTarget): the × stays on the tab with
    // the bullet, whose name alone is cut short of it (5.7). The other is named "a" here, so no name reaches its × box.
    add(L"a drag over another tab, shown as current meanwhile, gives it no ×: the current tab keeps it (5.7)", nullptr,
        [=, this] {
            auto inked = [&](int index) {   // whether the black of a × is in that tab's × box
                Canvas c(tabBar_);
                c.print();
                RECT x = tabCloseBox(tabBar_, index);
                for (LONG px = x.left; px < x.right; ++px)
                    for (LONG py = x.top; py < x.bottom; ++py)
                        if (GetGValue(c.at(px, py)) < 100) return true;
                return false;
            };
            wchar_t a[] = L"a";
            TCITEMW item{};
            item.mask = TCIF_TEXT;
            item.pszText = a;
            TabCtrl_SetItem(tabBar_, 1, &item);
            bool own = inked(0);
            POINTL over = tabPoint(1);
            POINT pt{over.x, over.y};
            tabDropTarget(&pt);
            bool hovered = inked(1);
            tabDropTarget(nullptr);
            showTabs();   // its own name back
            selfTest_->note = std::wstring(L"current: ") + (own ? L"×" : L"none") + L", hovered: " + (hovered ? L"×" : L"none");
            return own && !hovered;
        });
    // With more tabs than the bar holds, a wheel step does not build the bar anew: only the two names whose bullet
    // moves change, and the bar scrolls no further than the new current tab needs. Built anew at each step, the bar
    // jumped the current tab to its far left, and a fast wheel blurred all the names (5.2).
    auto wheelOnBar = [this] {   // one step down, with the cursor in the middle of the bar
        RECT bar{};
        GetWindowRect(tabBar_, &bar);
        SendMessageW(tabBar_, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA),
                     MAKELPARAM((bar.left + bar.right) / 2, (bar.top + bar.bottom) / 2));
    };
    auto viewEnd = [this] {   // where the bar's tabs stop showing: its arrows, when it scrolls
        RECT r{};
        GetClientRect(tabBar_, &r);
        if (HWND arrows = FindWindowExW(tabBar_, nullptr, UPDOWN_CLASSW, nullptr); arrows && IsWindowVisible(arrows)) {
            GetWindowRect(arrows, &r);
            MapWindowPoints(nullptr, tabBar_, reinterpret_cast<POINT*>(&r), 2);
            return r.left;
        }
        return r.right;
    };
    auto tabWas = std::make_shared<LONG>(0);
    add(L"(tabs enough for the bar to scroll)", [=, this] { while (tabs_.size() < 30) newTab(path(L"sub"), false); },
        [=, this] { return idle() && tabs_.size() == 30 && active_ == 0 && tabRect(29).right > viewEnd(); });
    add(L"a wheel step onto a tab in view moves no tab, and builds none anew (5.2)",
        [=, this] {
            TCITEMW mark{};
            mark.mask = TCIF_PARAM;
            mark.lParam = 0x5151;   // the bar's tab 2 keeps it until the bar is built anew
            TabCtrl_SetItem(tabBar_, 2, &mark);
            *tabWas = tabRect(1).left;
            wheelOnBar();
        },
        [=, this] {
            TCITEMW mark{};
            mark.mask = TCIF_PARAM;
            TabCtrl_GetItem(tabBar_, 2, &mark);
            return active_ == 1 && tabRect(1).left == *tabWas && mark.lParam == 0x5151;
        });
    add(L"a wheel step onto the tab past the bar's end scrolls only as far as that tab needs (5.2)",
        [=, this] {
            int last = active_;   // the last tab in view whole
            while (last + 1 < int(tabs_.size()) && tabRect(last + 1).right <= viewEnd()) ++last;
            switchTab(last);
            wheelOnBar();
        },
        [=, this] {
            RECT r = tabRect(active_);
            return idle() && r.right <= viewEnd() && r.left > viewEnd() / 2;
        });
    add(L"(back to three tabs, the first one current)",
        [=, this] {
            while (tabs_.size() > 3) closeTab(int(tabs_.size()) - 1);
            switchTab(0);
        },
        [=, this] { return tabs_.size() == 3 && active_ == 0 && at(path(L"sub")); });
    // Drawn into a bitmap, the current tab is the toolbar's gray in a gray outline, and the next one the bar's darker
    // gray (5.2): read low in each tab, under its name, and at the current tab's top. A name's darkest pixel is the
    // colour it is written in: black for the current tab, a lighter gray for the others.
    add(L"the current tab is drawn in the toolbar's gray in an outline, the others in the bar's darker gray, their "
        L"names a lighter gray than its (5.2)",
        nullptr, [=, this] {
            RECT current = tabRect(0), other = tabRect(1);
            Canvas c(tabBar_);
            c.print();
            auto rgb = [&](LONG x, LONG y) { return rgbText(c.at(x, y)); };
            auto ink = [&](RECT r) {   // the darkest pixel inside a tab, past its outline
                int least = 255;
                for (LONG x = r.left + 2; x < r.right - 2; ++x)
                    for (LONG y = r.top + 2; y < r.bottom - 2; ++y) least = std::min(least, int(GetGValue(c.at(x, y))));
                return least;
            };
            LONG low = c.rc.bottom - 2, middle = (current.left + current.right) / 2;
            std::wstring colours = L"current " + rgb(middle, low) + L", its top " + rgb(middle, current.top) +
                                   L", another " + rgb((other.left + other.right) / 2, low);
            int name = ink(current), otherName = ink(other);
            selfTest_->note = colours + L"; names " + std::to_wstring(name) + L" and " + std::to_wstring(otherName);
            return colours == L"current 246,248,250, its top 209,217,224, another 230,234,239" && name < 40 &&
                   otherName >= 96 && otherName < 140;
        });
    add(L"a new tab goes at the end, so the newest is the last one", [=, this] { selfTestKey('T', true); },
        [=, this] {
            return tabs_.size() == 4 && samePath(tabs_[1].path, dir) && tabs_[2].path.empty() && active_ == 3 &&
                   at(dir);   // Home
        });
    add(L"(close the other tabs)", [=, this] { closeOtherTabs(1); },   // keeps the test folder's own tab
        oneTabHome);
    // Other programs broadcast in the WM_APP range, where the window's own messages are: one of those numbers with
    // nothing in it, as a broadcast has, must not crash it (4.10) or close, switch or move a tab.
    add(L"(a second tab, the current one)", [=, this] { newTab(dir, true); },
        [=, this] { return tabs_.size() == 2 && active_ == 1 && at(dir); });
    // Nor with anything else in it: a stray value, or the address of an object of the type that number's replies carry
    // (the step's own, which post() never handed over). Taken for a reply, either would crash the window. This goes
    // before the step whose numbers include the folder watch's: a notice there reads the folder again.
    struct Strays {
        Listing listing;
        IconBatch icons;
        TreeBatch tree;
        std::vector<std::wstring> folders;
        Deleted deleted{};
        CommandDone command{};
        LinksFound links;
        FolderMade made{};
        std::wstring reached;
    };
    auto strays = std::make_shared<Strays>();
    // What a reply taken for one would change. Not the folder reads done: one asked for before, late on a busy PC, can
    // end meanwhile, and a read taken from the broadcast would be the step's own listing, "stray" no more (untouched).
    auto replies = [this] {
        return std::to_wstring(commandsDone_) + L" " + std::to_wstring(linksDone_) + L" " + std::to_wstring(newFoldersDone_) +
               L" " + std::to_wstring(tabs_.size()) + L" " + message();
    };
    auto repliesBefore = std::make_shared<std::wstring>();
    add(L"a worker's reply number, broadcast with a stray pointer or the address of an object of its type no worker "
        L"handed over, does nothing and leaves the object as it was (4.10)",
        [=, this] {
            Strays& s = *strays;
            s.listing.path = s.icons.dir = s.deleted.view.focus = s.command.text = s.links.why = s.made.name =
                s.reached = L"stray";
            s.folders = {L"stray"};
            *repliesBefore = replies();
            for (auto [msg, object] : std::initializer_list<std::pair<UINT, const void*>>{
                     {WM_APP_LOADED, &s.listing}, {WM_APP_ICONS, &s.icons}, {WM_APP_TREE, &s.tree},
                     {WM_APP_TREE_ICONS, &s.icons}, {WM_APP_TABS_READ, &s.folders}, {WM_APP_DELETED, &s.deleted},
                     {WM_APP_COMMAND, &s.command}, {WM_APP_LINKS, &s.links}, {WM_APP_NEWFOLDER, &s.made},
                     {WM_APP_REACHED, &s.reached}}) {
                PostMessageW(wnd_, msg, 0, 1);
                PostMessageW(wnd_, msg, 0, reinterpret_cast<LPARAM>(object));
            }
        },
        [=, this] {
            const Strays& s = *strays;
            bool untouched = s.listing.path == L"stray" && s.icons.dir == L"stray" && s.folders.size() == 1 &&
                             s.deleted.view.focus == L"stray" && s.command.text == L"stray" && s.links.why == L"stray" &&
                             s.made.name == L"stray" && s.reached == L"stray";
            if (replies() != *repliesBefore) selfTest_->note = *repliesBefore + L" -> " + replies();
            return GetTickCount64() - selfTest_->startTick >= 300 && untouched && replies() == *repliesBefore &&
                   active_ == 1;
        });
    add(L"the window's own message numbers, broadcast by another program with nothing in them, close, switch or "
        L"move no tab, and open no menu (5.13)",
        [=, this] {
            for (UINT msg = WM_APP; msg < WM_APP + 64; ++msg) PostMessageW(wnd_, msg, 0, 0);
        },
        [=, this] {
            bool menuShown = false;   // a menu of this thread's on screen, as one is drawn (#32768)
            EnumThreadWindows(
                GetCurrentThreadId(),
                [](HWND h, LPARAM found) {
                    wchar_t name[16] = {};
                    GetClassNameW(h, name, 16);
                    if (IsWindowVisible(h) && lstrcmpW(name, L"#32768") == 0) *reinterpret_cast<bool*>(found) = true;
                    return TRUE;
                },
                reinterpret_cast<LPARAM>(&menuShown));
            return GetTickCount64() - selfTest_->startTick >= 300 && tabs_.size() == 2 && active_ == 1 && !menuShown;
        });
    // The replies that carry only how it went, in wParam: broadcast, their numbers must not say that tabs were saved or
    // a bookmark made, or beep about a terminal or a window that never failed to start (4.10).
    auto bookmarkReplies = std::make_shared<int>(0);
    add(L"those of the replies that carry no object, broadcast either way, say nothing in the status bar (4.10)",
        [=, this] {
            setMessage(L"untouched");
            *bookmarkReplies = bookmarksDone_;
            for (UINT msg : {WM_APP_TABS_SAVED, WM_APP_NEWWINDOW, WM_APP_BOOKMARKED, WM_APP_TERMINAL})
                for (LPARAM lp : {LPARAM(0), LPARAM(1)}) {
                    PostMessageW(wnd_, msg, 0, lp);
                    PostMessageW(wnd_, msg, 1, lp);
                }
        },
        [=, this] {
            if (message() != L"untouched") selfTest_->note = message();
            return GetTickCount64() - selfTest_->startTick >= 300 && message() == L"untouched" &&
                   bookmarksDone_ == *bookmarkReplies;
        });
    add(L"(close it)",
        [=, this] {
            closeTab(active_);
            setMessage(L"");
        },
        oneTabHome);
    add(L"a double-click on a tab opens no tab",
        [=, this] {
            RECT r = tabRect(0);
            int x = (r.left + r.right) / 2, y = (r.top + r.bottom) / 2;
            SendMessageW(tabBar_, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(x, y));
            SendMessageW(tabBar_, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
        },
        [=, this] {   // after the posted "+" a wrong double-click would bring, not before it
            return GetTickCount64() - selfTest_->startTick >= 200 && tabs_.size() == 1 && active_ == 0 && at(dir);
        });
    auto rightOfTabs = [=, this] {   // a point of the bar right of the last tab, in screen coordinates
        RECT r = tabRect(TabCtrl_GetItemCount(tabBar_) - 1);
        POINT pt{r.right + scale(20, dpi_), (r.top + r.bottom) / 2};
        ClientToScreen(tabBar_, &pt);
        return pt;
    };
    auto hitAt = [](HWND h, POINT pt) { return SendMessageW(h, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y)); };
    if (!captionTabs_) {   // the tabs under a title bar of the window's own: Windows 10, or a high-contrast theme
        add(L"a double-click on the empty bar right of the tabs opens one on Home, as \"+\" does",
            [=, this] {
                if (tabs_.size() != 1) selfTest_->note = std::to_wstring(tabs_.size()) + L" tabs before it";
                POINT pt = rightOfTabs();
                ScreenToClient(tabBar_, &pt);
                SendMessageW(tabBar_, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(pt.x, pt.y));
                SendMessageW(tabBar_, WM_LBUTTONUP, 0, MAKELPARAM(pt.x, pt.y));
            },
            [=, this] {   // a real click lands only where the bar says it is its own: right of the last tab
                return hitAt(tabBar_, rightOfTabs()) == HTCLIENT && tabs_.size() == 2 && active_ == 1 && at(dir);
            });
        add(L"(close it)", [=, this] { closeTab(1); }, oneTabHome);
    } else {
        // The tabs in the title bar (5.1): the window has no caption of its own, and the tab row is as tall as Windows'
        // caption buttons and ends where they start. Where there is no tab, the row is the title bar.
        add(L"with the tabs in the title bar the window's client area starts at its top, and the tab row, as tall as "
            L"Windows' caption buttons, ends where they start (5.1)",
            nullptr, [=, this] {
                RECT window{}, buttons = captionButtons(), bar = rectOf(tabBar_), plus = rectOf(plus_);
                MapWindowPoints(nullptr, wnd_, reinterpret_cast<POINT*>(&bar), 2);
                MapWindowPoints(nullptr, wnd_, reinterpret_cast<POINT*>(&plus), 2);
                POINT origin{0, 0};
                ClientToScreen(wnd_, &origin);
                GetWindowRect(wnd_, &window);
                selfTest_->note = L"row " + std::to_wstring(captionHeight_) + L", buttons from x " +
                                  std::to_wstring(buttons.left) + L" to y " + std::to_wstring(buttons.bottom);
                return origin.y == window.top && !IsRectEmpty(&buttons) && captionHeight_ >= buttons.bottom &&
                       bar.bottom == captionHeight_ && bar.right <= plus.left && plus.right <= buttons.left;
            });
        add(L"right of the tabs the row is the title bar, which a drag moves, its top edge sizes the "
            L"window, and a tab is the bar's own (5.1)",
            nullptr, [=, this] {
                RECT r = tabRect(0);
                POINT tab{(r.left + r.right) / 2, (r.top + r.bottom) / 2}, edge{scale(200, dpi_), 1};
                ClientToScreen(tabBar_, &tab);
                ClientToScreen(wnd_, &edge);
                POINT empty = rightOfTabs();
                return hitAt(tabBar_, empty) == HTTRANSPARENT && hitAt(wnd_, empty) == HTCAPTION &&
                       hitAt(tabBar_, tab) == HTCLIENT && hitAt(wnd_, edge) == HTTOP;
            });
        // Maximized, Windows draws its caption buttons from the screen's top edge, gives their place a frame higher,
        // and finds none under the mouse: the window answers for them, also at the edge and in the corner (5.1).
        // Windows gives a window it maximizes the focus, unless the window takes none.
        auto quietly = [this](const std::function<void()>& act) {
            LONG_PTR style = GetWindowLongPtrW(wnd_, GWL_EXSTYLE);
            SetWindowLongPtrW(wnd_, GWL_EXSTYLE, style | WS_EX_NOACTIVATE);
            act();
            SetWindowLongPtrW(wnd_, GWL_EXSTYLE, style);
        };
        auto showQuietly = [this, quietly](int how) { quietly([this, how] { ShowWindow(wnd_, how); }); };
        auto hitInWindow = [this, hitAt](int x, int y) {   // the hit test at a point of the client area
            POINT pt{x, y};
            ClientToScreen(wnd_, &pt);
            return hitAt(wnd_, pt);
        };
        add(L"maximized, Windows' caption buttons answer where they are drawn, from the screen's top edge to its "
            L"corner, and the tab row is as tall as they are (5.1)",
            [=] { showQuietly(SW_MAXIMIZE); },
            [=, this] {
                RECT b = captionButtons(), rc{};
                GetClientRect(wnd_, &rc);
                int third = (b.right - b.left) / 3, middle = b.bottom / 2;
                selfTest_->note = L"buttons from y " + std::to_wstring(b.top) + L" to " + std::to_wstring(b.bottom) +
                                  L", row " + std::to_wstring(captionHeight_) + L", hits " +
                                  std::to_wstring(hitInWindow(b.left + third / 2, middle)) + L" " +
                                  std::to_wstring(hitInWindow(b.left + third * 3 / 2, middle)) + L" " +
                                  std::to_wstring(hitInWindow(b.right - third / 2, middle));
                return IsZoomed(wnd_) && b.top == 0 && captionHeight_ >= b.bottom &&
                       hitInWindow(b.left + third / 2, middle) == HTMINBUTTON &&
                       hitInWindow(b.left + third * 3 / 2, b.bottom - 2) == HTMAXBUTTON &&
                       hitInWindow(b.right - third / 2, middle) == HTCLOSE &&
                       hitInWindow(b.right - third / 2, 0) == HTCLOSE && hitInWindow(rc.right - 1, 0) == HTCLOSE &&
                       hitInWindow(b.left - 2, middle) == HTCAPTION;
            });
        add(L"(back from maximized, where Windows answers for its buttons)", [=] { showQuietly(SW_RESTORE); },
            [=, this] {
                RECT b = captionButtons();
                return !IsZoomed(wnd_) && hitInWindow(b.right - (b.right - b.left) / 6, b.bottom / 2) == HTCLOSE;
            });
        // The bar right of the tabs is the title bar: a drag there moves the window and a double-click, as Windows sends
        // it where the hit test said "title bar", maximizes it (5.1).
        auto titleBarDoubleClick = [this, quietly](POINT pt) {
            quietly([this, pt] { SendMessageW(wnd_, WM_NCLBUTTONDBLCLK, HTCAPTION, MAKELPARAM(pt.x, pt.y)); });
        };
        add(L"in the title bar a double-click on the bar right of the tabs maximizes the window and opens no tab (5.1)",
            [=] { titleBarDoubleClick(rightOfTabs()); },
            [=, this] {   // after the posted "+" a wrong double-click would bring, not before it
                return GetTickCount64() - selfTest_->startTick >= 200 && IsZoomed(wnd_) && tabs_.size() == 1;
            });
        add(L"(back from maximized)", [=] { showQuietly(SW_RESTORE); }, [=, this] { return !IsZoomed(wnd_); });
        // Windows lays the window over its frame there by each pixel's alpha, which GDI leaves at 0: what is drawn there
        // shows only made opaque. Windows' own picture of the window tells.
        add(L"the tab row shows over the frame: in Windows' picture of the window the current tab has the toolbar's "
            L"gray, and the bar and \"+\" the bar's, not the frame's (5.1)",
            nullptr, [=, this] {
                RECT window{}, bar = rectOf(tabBar_), plus = rectOf(plus_), tab = tabRect(active_);
                GetWindowRect(wnd_, &window);
                int w = window.right - window.left, h = window.bottom - window.top;
                BITMAPINFO bi{};
                bi.bmiHeader.biSize = sizeof bi.bmiHeader;
                bi.bmiHeader.biWidth = w;
                bi.bmiHeader.biHeight = -h;
                bi.bmiHeader.biPlanes = 1;
                bi.bmiHeader.biBitCount = 32;
                void* bits = nullptr;
                HDC screen = GetDC(wnd_), dc = CreateCompatibleDC(screen);
                HBITMAP bitmap = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
                HGDIOBJ old = SelectObject(dc, bitmap);
                PrintWindow(wnd_, dc, 2);   // PW_RENDERFULLCONTENT: as Windows shows it
                auto rgb = [&](LONG x, LONG y) { return rgbText(GetPixel(dc, x - window.left, y - window.top)); };
                selfTest_->note = L"current " + rgb(bar.left + (tab.left + tab.right) / 2, bar.bottom - 3) + L", bar " +
                                  rgb(rightOfTabs().x, bar.bottom - 3) + L", \"+\" " + rgb(plus.left + 2, plus.top + 2);
                SelectObject(dc, old);
                DeleteObject(bitmap);
                DeleteDC(dc);
                ReleaseDC(wnd_, screen);
                return selfTest_->note == L"current 246,248,250, bar 230,234,239, \"+\" 230,234,239";
            });
    }
    // A middle-click at a point of the bar on the screen, sent where Windows sends it: to the bar where it says the spot
    // is its own (a tab, or all of it under a title bar of the window's own), else to the window as its title bar's. A
    // quick second one on the bar is a double-click to Windows.
    auto middleClick = [=, this](POINT pt, bool quick) {
        if (hitAt(tabBar_, pt) == HTCLIENT) {
            ScreenToClient(tabBar_, &pt);
            SendMessageW(tabBar_, quick ? WM_MBUTTONDBLCLK : WM_MBUTTONDOWN, MK_MBUTTON, MAKELPARAM(pt.x, pt.y));
            SendMessageW(tabBar_, WM_MBUTTONUP, 0, MAKELPARAM(pt.x, pt.y));
        } else {
            SendMessageW(wnd_, WM_NCMBUTTONDOWN, HTCAPTION, MAKELPARAM(pt.x, pt.y));
            SendMessageW(wnd_, WM_NCMBUTTONUP, HTCAPTION, MAKELPARAM(pt.x, pt.y));
        }
    };
    auto tabsBefore = std::make_shared<size_t>(0);
    add(L"a middle-click on the bar right of the tabs opens one on Home, as \"+\" does, and leaves the window's size "
        L"(5.1)",
        [=, this] {
            *tabsBefore = tabs_.size();
            middleClick(rightOfTabs(), false);
        },
        [=, this] {
            return tabs_.size() == *tabsBefore + 1 && size_t(active_) == *tabsBefore && at(dir) && !IsZoomed(wnd_);
        });
    add(L"(close it)", [=, this] { closeTab(1); }, oneTabHome);
    // Tabs closed from the end with quick middle-clicks: the second lands on the room the closed last tab leaves, and
    // opens no tab there (5.2).
    auto lastTab = std::make_shared<POINT>();
    add(L"a middle-click that closes the last tab, and a second one at once where it was, open no tab (5.2)",
        [=, this] {
            newTab(path(L"sub"), false);
            POINTL pt = tabPoint(1);
            *lastTab = {pt.x, pt.y};
            middleClick(*lastTab, false);
        },
        [=, this] { return tabs_.size() == 1; });
    add(L"(the second click)", [=] { middleClick(*lastTab, true); },
        [=, this] { return GetTickCount64() - selfTest_->startTick >= 200 && oneTabHome(); });
    add(L"a lone tab is 150 wide at 100% scaling", nullptr, [=, this] { return tabWidth() == scale(150, dpi_); });
    std::wstring longName = path(L"a folder with a name too long for its tab");   // never opened: only its caption
    auto openTabsPast = [=, this](int width) {   // background tabs until more are open than fit at that width
        RECT bar{};
        GetClientRect(tabBar_, &bar);
        while (int(tabs_.size()) <= bar.right / width) newTab(longName, false);
    };
    add(L"when more tabs are open than fit that wide, all get narrower alike, and all still show",
        [=, this] { openTabsPast(scale(150, dpi_)); },
        [=, this] {
            RECT bar{};
            GetClientRect(tabBar_, &bar);
            RECT last = tabRect(int(tabs_.size()) - 1);
            int width = tabWidth();
            selfTest_->note = std::to_wstring(tabs_.size()) + L" tabs " + std::to_wstring(width) + L" wide";
            return width >= scale(80, dpi_) && width < scale(150, dpi_) && last.right <= bar.right;
        });
    add(L"...but no narrower than 80; with more, the bar scrolls", [=, this] { openTabsPast(scale(80, dpi_)); },
        [=, this] {
            HWND arrows = FindWindowExW(tabBar_, nullptr, UPDOWN_CLASSW, nullptr);
            return tabWidth() == scale(80, dpi_) && arrows && IsWindowVisible(arrows);
        });
    // In the title bar a space half a caption button wide stays after "+", however many tabs: the title bar to drag the
    // window by, where a middle-click opens a tab as on the bar's empty part (5.1).
    if (captionTabs_) {
        auto dragSpace = [=, this] {   // between "+" and Minimize, in screen coordinates
            RECT plus = rectOf(plus_), buttons = captionButtons();
            MapWindowPoints(wnd_, nullptr, reinterpret_cast<POINT*>(&buttons), 2);
            return RECT{plus.right, plus.top, buttons.left, plus.bottom};
        };
        add(L"with the tabs past the bar, a space half a caption button wide stays between \"+\" and Minimize: the "
            L"title bar, which a drag moves, and where a middle-click opens a tab (5.1)",
            [=, this] { *tabsBefore = 0; },
            [=, this] {
                RECT space = dragSpace(), buttons = captionButtons();
                POINT middle{(space.left + space.right) / 2, (space.top + space.bottom) / 2};
                // Clicked once a double-click's time has passed since the middle-click that closed a tab above: a
                // quick second one opens none (5.2).
                if (!*tabsBefore) {
                    if (GetTickCount64() - selfTest_->startTick <= GetDoubleClickTime()) return false;
                    *tabsBefore = tabs_.size();
                    middleClick(middle, false);
                }
                LRESULT hit = hitAt(wnd_, middle);
                selfTest_->note = L"space " + std::to_wstring(space.right - space.left) + L", half a button " +
                                  std::to_wstring((buttons.right - buttons.left) / 6) + L", hit " +
                                  std::to_wstring(hit) + L", tabs " + std::to_wstring(tabs_.size()) + L" of " +
                                  std::to_wstring(*tabsBefore);
                return space.right - space.left >= (buttons.right - buttons.left) / 6 && hit == HTCAPTION &&
                       tabs_.size() == *tabsBefore + 1;
            });
    }
    add(L"(close them)", [=, this] { closeOtherTabs(active_); }, oneTabHome);
    add(L"a tab the control selects by itself (as assistive tools select one) switches to its folder",
        [=, this] {
            newTab(path(L"sub"), false);        // a second tab, right of this one
            TabCtrl_SetCurFocus(tabBar_, 1);   // on plain tabs this selects, and notifies the window as a click would
        },
        [=, this] { return active_ == 1 && at(path(L"sub")); });
    add(L"a tab change that leaves no tab selected keeps the current tab, which shows as selected again",
        [=, this] {
            TabCtrl_SetCurSel(tabBar_, -1);   // none, as the control can be left
            NMHDR nm{tabBar_, UINT_PTR(GetDlgCtrlID(tabBar_)), UINT(TCN_SELCHANGE)};
            SendMessageW(wnd_, WM_NOTIFY, nm.idFrom, LPARAM(&nm));
        },
        [=, this] { return active_ == 1 && TabCtrl_GetCurSel(tabBar_) == 1 && at(path(L"sub")); });
    add(L"(close that tab)", [=, this] { closeTab(1); }, oneTabHome);
    // What Windows sends when the window reaches a monitor with another scaling: the dots per inch there, and where
    // the window goes.
    static UINT dpi0 = 0;
    static int row0 = 0, col0 = 0;
    static RECT at0{};
    auto dpiChange = [this](UINT dpi, RECT place) {
        SendMessageW(wnd_, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&place));
    };
    add(L"a move to a monitor with another scaling (as Windows reports it) rescales the font, the columns, the tabs, "
        L"the notes' strip and the picked items' part of the status bar (5.12, 5.13)",
        [=, this] {
            dpi0 = dpi_;
            row0 = rowHeight_;
            col0 = list_.columnWidths()[0];
            GetWindowRect(wnd_, &at0);
            pickFile(path(L"file1.txt"));   // so the status bar has that part
            RECT bigger{at0.left, at0.top, at0.left + (at0.right - at0.left) * 4 / 3, at0.top + (at0.bottom - at0.top) * 4 / 3};
            dpiChange(dpi0 * 4 / 3, bigger);
        },
        [=, this] {
            UINT dpi = dpi0 * 4 / 3;
            RECT bar = rectOf(notesBar_), box = rectOf(notes_), client{};
            GetClientRect(wnd_, &client);
            int edges[3] = {};
            SendMessageW(status_, SB_GETPARTS, 3, reinterpret_cast<LPARAM>(edges));
            return dpi_ == dpi && rowHeight_ > row0 && list_.columnWidths()[0] == MulDiv(col0, int(dpi), int(dpi0)) &&
                   tabWidth() == scale(150, dpi) && bar.bottom - bar.top == tabHeight_ && box.top == bar.bottom &&
                   edges[1] == client.right - scale(130, dpi);
        });
    add(L"...and the move back restores them",
        [=, this] {
            clearPicked();
            dpiChange(dpi0, at0);
        },
        [=, this] {
            int column = list_.columnWidths()[0] - col0;   // within rounding
            return dpi_ == dpi0 && rowHeight_ == row0 && column >= -1 && column <= 1 && tabWidth() == scale(150, dpi0);
        });
    // The test must not switch the user's theme: it applies the colours for one directly.
    add(L"in a high-contrast theme the window, list and tree take the theme's colours; Explorer's white comes back after",
        [=, this] {
            applyColors(true);
            COLORREF window = GetSysColor(COLOR_WINDOW);
            bool themed = ListView_GetBkColor(list_.hwnd()) == window && ListView_GetTextBkColor(list_.hwnd()) == window &&
                          TreeView_GetBkColor(tree_.hwnd()) == window &&
                          HBRUSH(GetClassLongPtrW(wnd_, GCLP_HBRBACKGROUND)) == GetSysColorBrush(COLOR_WINDOW);
            selfTest_->note = themed ? L"theme colours" : L"still gray";
            applyColors(false);
        },
        [=, this] {
            COLORREF white = RGB(255, 255, 255);
            return selfTest_->note == L"theme colours" && ListView_GetBkColor(list_.hwnd()) == white &&
                   TreeView_GetBkColor(tree_.hwnd()) == white;
        });
    add(L"switching tabs shows the new tab at once; nothing acts on the old one meanwhile",
        [=, this] {
            newTab(path(L"sub"), false);
            SetFocus(list_.hwnd());
            switchTab(active_ + 1);
            // Before "sub" can have loaded: the address bar names it, and Ctrl+Shift+N must not hit the old tab.
            selfTest_->note = samePath(windowText(address_), path(L"sub")) ? L"address bar switched" : L"old tab still shown";
            selfTestKey('N', true, true);
        },
        [=, this] {
            return at(path(L"sub")) && selfTest_->note == L"address bar switched" && !exists(path(L"New folder")) &&
                   !exists(path(L"sub\\New folder"));
        });
    // The switch showed where the tab is at once: what is typed into the address bar since is the user's (5.3).
    firstTab();
    add(L"a tab switch whose folder then loads leaves what was typed into the address bar meanwhile (5.3)",
        [=, this] {
            switchTab(1);
            SetWindowTextW(address_, L"typed meanwhile");   // before the tab's folder can have loaded
        },
        [=, this] { return at(path(L"sub")) && windowText(address_) == L"typed meanwhile"; });
    firstTab();
    add(L"...and so does one whose folder turns out not to be available (5.3)",
        [=, this] {
            switchTab(1);
            SetWindowTextW(address_, L"typed meanwhile");
            Listing failed;   // the switch's read, as a share that is off answers it in the end
            failed.path = path(L"sub");
            failed.error = ERROR_BAD_NETPATH;
            onLoaded(std::move(failed), generation_);
        },
        [=, this] {
            return idle() && tab().unavailable && statusHas(L"not available") &&
                   windowText(address_) == L"typed meanwhile";
        });
    add(L"(close that tab)", [=, this] { closeTab(active_); }, oneTabHome);
    add(L"...and so does a move to the folder shown, while the user types there (5.3)",
        [=, this] {
            open(dir, Nav::New);   // as a click on the tree's selected folder: it is read again
            SetFocus(address_);
            SetWindowTextW(address_, L"typed meanwhile");
        },
        [=, this] { return at(dir) && windowText(address_) == L"typed meanwhile"; });
    add(L"...and a Back to the folder shown still sets the Back and Forward buttons (5.1)",
        [=, this] {
            // The history a Back that failed on a deleted folder can leave: the folder shown, once more (4.3).
            tab().back = {dir};
            tab().forward.clear();
            EnableWindow(back_, TRUE);   // the buttons as they were for it
            EnableWindow(forward_, FALSE);
            selfTestKey(VK_LEFT, false, false, true);   // Alt+Left, in the address bar
        },
        [=, this] {
            return at(dir) && windowText(address_) == L"typed meanwhile" && !IsWindowEnabled(back_) &&
                   IsWindowEnabled(forward_);
        });
    escBack();
    // While a tab switch reads the tab's folder the list shows none: a subfolder's name typed then waits for that
    // folder, and opens. Taken at once, it would be a command's, and a program of that name would run (5.3).
    add(L"(a second tab, on sub, with a folder in it that no program is named as)",
        [=, this] {
            CreateDirectoryW(path(L"sub\\qoqheld").c_str(), nullptr);
            CreateDirectoryW(path(L"sub\\qoqheld\\inner").c_str(), nullptr);
            newTab(path(L"sub"), false);
        },
        [=, this] { return idle() && tabs_.size() == 2 && exists(path(L"sub\\qoqheld\\inner")); });
    add(L"a subfolder's name typed while a tab switch reads the tab's folder opens that subfolder once it is read (5.3)",
        [=, this] {
            switchTab(1);
            goTo(L"qoqheld");   // before the tab's folder can have loaded
        },
        [=, this] { return at(path(L"sub\\qoqheld")); });
    // Esc puts the path back: what was typed is asked for no more. Nor is it once the user went on elsewhere: taken up
    // then, it would take the focus from there (5.3).
    add(L"...but not after Esc in the address bar while the folder is read (5.3)",
        [=, this] {
            switchTab(0);
            switchTab(1);   // its folder, sub\qoqheld, read again
            goTo(L"inner");
            selfTestKey(VK_ESCAPE);
        },
        [=, this] { return GetTickCount64() - selfTest_->startTick >= 500 && at(path(L"sub\\qoqheld")); });
    add(L"...nor once the focus went on to another box while the folder is read (5.3)",
        [=, this] {
            switchTab(0);
            switchTab(1);
            goTo(L"inner");
            SetFocus(notes_ ? notes_ : filter_);   // as a click into the notes
        },
        [=, this] { return GetTickCount64() - selfTest_->startTick >= 500 && at(path(L"sub\\qoqheld")); });
    // Ctrl+` then opens the terminal in the tab's folder, not in the home folder: the list shows none yet (5.3).
    auto terminalAt = std::make_shared<std::wstring>();
    add(L"Ctrl+` while a tab switch reads the tab's folder opens the terminal in that folder (5.3)",
        [=, this] {
            switchTab(0);
            switchTab(1);
            *terminalAt = terminalFolder();
        },
        [=, this] { return at(path(L"sub\\qoqheld")) && samePath(*terminalAt, path(L"sub\\qoqheld")); });
    add(L"(close that tab, and remove its folder)",
        [=, this] {
            closeTab(active_);
            focusList();
        },
        [=, this] {
            if (!oneTabHome()) return false;   // once the folder shown has its own watch, and none is on that one
            RemoveDirectoryW(path(L"sub\\qoqheld\\inner").c_str());
            RemoveDirectoryW(path(L"sub\\qoqheld").c_str());
            return !exists(path(L"sub\\qoqheld"));
        });
    // A box opened while a typed path is out is on a row of the folder still shown. A failure that puts back the filter
    // the move cleared moves the rows, which would close the box keeping the name typed so far: the failure closed it,
    // not the user, so that name is dropped (4.2).
    auto boxOpen = std::make_shared<bool>(false);
    add(L"(a file of its own, shown by a filter)",
        [=, this] {
            writeFile(path(L"report.txt"));
            refresh();
            SetWindowTextW(filter_, L"rep");
        },
        [=, this] { return idle() && listed(L"report.txt") && list_.count() == 1; });
    add(L"a typed path that fails while a rename box is open drops the name typed so far when its filter comes back "
        L"(4.2)",
        [=, this] {
            goTo(L"C:\\no\\such\\folder\\anywhere");   // the filter goes, and comes back when the path fails
            list_.select({L"report.txt"}, L"report.txt");
            selfTestKey(VK_F2);
            *boxOpen = list_.renaming();
            if (*boxOpen) SetWindowTextW(ListView_GetEditControl(list_.hwnd()), L"halfway.txt");
        },
        [=, this] {
            bool dropped = !list_.renaming() && exists(path(L"report.txt")) && !exists(path(L"halfway.txt"));
            return GetTickCount64() - selfTest_->startTick >= 500 && *boxOpen && at(dir) && dropped &&
                   windowText(filter_) == L"rep" && listed(L"report.txt");
        });
    add(L"(the filter cleared)",
        [=, this] {
            SetWindowTextW(filter_, L"");
            DeleteFileW(path(L"halfway.txt").c_str());   // there only if the half-typed name was given to the file
        },
        [=, this] { return list_.count() == list_.total(); });
    // New folder's reply, late on a slow share, clears the filter to show the folder it made: that moves the rows too,
    // and a rename box opened meanwhile goes as Esc closes it (4.2). Its name box then opens on the new folder (4.6).
    add(L"New folder's reply that clears the filter drops the name typed so far in a rename box opened meanwhile (4.2)",
        [=, this] {
            SetWindowTextW(filter_, L"rep");
            focusRow(L"report.txt");
            selfTestKey(VK_F2);
            *boxOpen = list_.renaming();
            if (*boxOpen) SetWindowTextW(ListView_GetEditControl(list_.hwnd()), L"halfway.txt");
            CreateDirectoryW(path(L"made late").c_str(), nullptr);   // as its worker made it
            post(wnd_, WM_APP_NEWFOLDER, 0, std::make_unique<FolderMade>(FolderMade{list_.visit(), L"made late"}));
        },
        [=, this] {
            bool dropped = exists(path(L"report.txt")) && !exists(path(L"halfway.txt"));
            return *boxOpen && dropped && idle() && windowText(filter_).empty() && editText() == L"made late";
        });
    add(L"(that box closed, and the folder removed)",
        [=, this] {
            cancelRename();
            RemoveDirectoryW(path(L"made late").c_str());
            DeleteFileW(path(L"halfway.txt").c_str());   // there only if the half-typed name was given to the file
        },
        [=, this] { return idle() && !list_.renaming() && !listed(L"made late") && !refreshQueued_; });
    // Rename on a tree node opens the box in the list once the node's folder is read (renameNode): on a slow share the
    // user may open a box of their own meanwhile, which the move then closes. No box opens for the node: what they type
    // next would go into it, and their Enter rename the node's item (4.6).
    add(L"a move that asks for a rename box opens none when the user opened a rename box meanwhile (4.6)",
        [=, this] {
            ViewState node = ViewState::selecting(L"sub");
            node.rename = true;
            open(dir, Nav::New, node);   // as Rename on a tree node: it lands after the box below opened
            focusRow(L"file1.txt");
            selfTestKey(VK_F2);
            *boxOpen = list_.renaming();
        },
        [=, this] {
            return GetTickCount64() - selfTest_->startTick >= 500 && *boxOpen && at(dir) && !list_.renaming() &&
                   exists(path(L"file1.txt"));
        });
    removeListed(L"(remove that file)", L"report.txt");
    // Delete on a tree node's menu recycles on a worker, as the list's Delete does: Windows' own menu command would do
    // it on the window's thread, which then answers nothing until a big folder is gone (4.7). An empty folder here.
    auto nodeDeleted = std::make_shared<bool>(false);
    add(L"Delete on a tree node's menu returns at once, and the folder goes to the Recycle Bin on a worker (4.7, 5.5)",
        [=, this] {
            CreateDirectoryW(path(L"node gone").c_str(), nullptr);
            t0 = nowMs();
            *nodeDeleted = nodeVerb(L"delete", path(L"node gone"), false);   // Qoqdir's to do, not Windows' command
            keyMs = nowMs() - t0;
            selfTest_->note = L"took " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [=, this] { return *nodeDeleted && keyMs < 100 && !exists(path(L"node gone")) && !listed(L"node gone"); },
        10000);
    add(L"a typed path that fails while a rename box is open leaves the box alone",
        [=, this] {
            // The failure lands after the rename box opens (a dead share fails a minute later).
            goTo(L"C:\\no\\such\\folder\\anywhere");
            list_.select({L"file1.txt"}, L"file1.txt");
            selfTestKey(VK_F2);
        },
        [=, this] { return at(dir) && list_.renaming() && GetFocus() != address_; });
    add(L"a refresh asked to select an item, landing during a rename, keeps that for later",
        [=, this] {
            cancelRename();   // the box from the step before
            focusRow(L"file1.txt");
            refresh(ViewState::selecting(L"added.txt"));   // as after a rename or a new folder; the load is in flight
            selfTestKey(VK_F2);                             // the box opens before it lands
        },
        [=, this] { return idle() && list_.renaming(); });
    add(L"...and once the box closes the queued refresh selects it",
        [=, this] { cancelRename(); },
        [=, this] {
            selfTest_->note = L"focused " + list_.focusedName();
            return idle() && !refreshQueued_ && list_.focusedName() == L"added.txt";
        });
    add(L"a newer request to select an item replaces an older one still waiting",
        [=, this] {
            queued_.view = ViewState::selecting(L"file1.txt");   // an older request, waiting (a slow folder)
            queued_.visit = list_.visit();
            refresh(ViewState::selecting(L"added.txt"));         // then a newer one, as after a second rename
        },
        [=, this] { return idle() && list_.focusedName() == L"added.txt"; });
    add(L"...so the waiting refresh, when it runs, leaves the newer item selected",
        [=, this] { SendMessageW(wnd_, WM_TIMER, kRefreshTimer, 0); },
        [=, this] {
            selfTest_->note = L"focused " + list_.focusedName();
            return idle() && list_.focusedName() == L"added.txt";
        });
    // A delete's reply comes when the recycle is done, for a big one minutes later (4.7): stood in for here, as a test
    // that really recycled would race it.
    auto visit = std::make_shared<UINT>(0);
    add(L"(leave the folder, as during a big delete)",
        [=, this] {
            *visit = list_.visit();
            open(path(L"sub"), Nav::New);
        },
        [=, this] { return at(path(L"sub")); });
    backHome(L"(and come back)");
    add(L"a delete's reply in a later visit to its folder leaves that visit's selection alone (4.6)",
        [=, this] {
            list_.select({L"added.txt"}, L"added.txt");
            onDeleted(*visit, ViewState::selecting(L"file1.txt"));
        },
        [=, this] {
            selfTest_->note = L"focused " + list_.focusedName();
            return GetTickCount64() - selfTest_->startTick >= 300 && idle() && list_.focusedName() == L"added.txt";
        });
    add(L"...and in the visit it began in, it selects what followed the deleted items (4.6)",
        [=, this] { onDeleted(list_.visit(), ViewState::selecting(L"file1.txt")); },
        [=, this] {
            selfTest_->note = L"focused " + list_.focusedName();
            return idle() && list_.focusedName() == L"file1.txt";
        });
    add(L"a move that replaces a refresh keeps a newer request to select an item, for when the move fails (4.6)",
        [=, this] {
            refresh(ViewState::selecting(L"file1.txt"));
            refresh(ViewState::selecting(L"added.txt"));   // newer, as after a second rename: it waits for the read
            open(path(L"no such folder"), Nav::New);
        },
        [=, this] {
            selfTest_->note = L"focused " + list_.focusedName();
            return idle() && !refreshQueued_ && list_.focusedName() == L"added.txt";
        });
    // A box opened while a move is out is on a row of the folder that leaves. The move's landing closes it, not the
    // user: what was typed so far is not given to the file (4.2).
    add(L"a rename box open when another folder lands goes with the old rows, and the name typed so far is dropped "
        L"(4.2)",
        [=, this] {
            focusRow(L"file1.txt");
            open(path(L"sub"), Nav::New);   // out: the list still shows the test folder
            selfTestKey(VK_F2);
            *boxOpen = list_.renaming();
            if (*boxOpen) SetWindowTextW(ListView_GetEditControl(list_.hwnd()), L"half.txt");
        },
        [=, this] {
            bool dropped = !list_.renaming() && exists(path(L"file1.txt")) && !exists(path(L"half.txt"));
            return GetTickCount64() - selfTest_->startTick >= 500 && *boxOpen && at(path(L"sub")) && dropped;
        });
    backHome(L"(back to the test folder)");
    // So does a reply that moves the list on later: the saved tabs Ctrl+O read (from Bookmarks on a slow stick).
    add(L"...and so does one open when the saved tabs come in after Ctrl+O (4.2)",
        [=, this] {
            focusRow(L"file1.txt");
            selfTestKey(VK_F2);
            *boxOpen = list_.renaming();
            if (*boxOpen) SetWindowTextW(ListView_GetEditControl(list_.hwnd()), L"half.txt");
            addSavedTabs({path(L"sub")});
        },
        [=, this] {
            bool dropped = !list_.renaming() && exists(path(L"file1.txt")) && !exists(path(L"half.txt"));
            return GetTickCount64() - selfTest_->startTick >= 500 && *boxOpen && at(path(L"sub")) && dropped;
        });
    add(L"(close that tab)", [=, this] { closeTab(active_); }, [=, this] { return at(dir); });
    // A rename the read makes wait (a new folder on a slow share) opens only where the user still is.
    add(L"a rename that waits for the folder's read does not open once the user has gone on to type elsewhere (4.6)",
        [=, this] {
            ViewState v = ViewState::selecting(L"file1.txt");
            v.rename = true;
            refresh(v);   // the read goes out, and the rename waits for it
            SetFocus(address_);
        },
        [=, this] {
            return idle() && !list_.renaming() && GetFocus() == address_ && list_.focusedName() == L"file1.txt";
        });
    add(L"(back to the list)",
        [=, this] {
            cancelRename();
            SetFocus(list_.hwnd());
        },
        [=, this] { return !list_.renaming() && GetFocus() == list_.hwnd(); });
    // Enter on many folders: a background tab each (5.4), the tab bar filled and drawn once for them all. Filled
    // again for each tab, it held the window for minutes with a few hundred, and drawn after each, for seconds. The
    // folders are beside the test folder, not in it: Windows tells of their removal late, and told to the watch of a
    // later step's folder here, which also watches the test folder for its own removal, it would read that again.
    const std::wstring manyDirs = dir + L"-many";
    add(L"(a folder of 400 folders)",
        [=, this] {
            deleteTree(manyDirs);   // what a run that stopped halfway left
            CreateDirectoryW(manyDirs.c_str(), nullptr);
            for (int i = 0; i < 400; ++i) CreateDirectoryW(joinPath(manyDirs, std::to_wstring(i)).c_str(), nullptr);
            open(manyDirs, Nav::New);
        },
        [=, this] { return tabs_.size() == 1 && at(manyDirs) && list_.count() == 400; }, 20000);
    add(L"Enter on 400 folders opens a background tab for each without holding the window (4.1)",
        [=, this] {
            SetFocus(list_.hwnd());
            list_.selectAll();
            t0 = nowMs();
            selfTestKey(VK_RETURN);
            keyMs = nowMs() - t0;
            selfTest_->note = L"took " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [=, this] { return tabs_.size() == 401 && keyMs < 1000; });
    add(L"(close those tabs, and remove that folder)",
        [=, this] {
            closeOtherTabs(active_);
            open(dir, Nav::New);
        },
        [=, this] {
            if (at(dir) && exists(manyDirs)) deleteTree(manyDirs);
            return tabs_.size() == 1 && at(dir) && !exists(manyDirs);
        }, 20000);
    // A refresh asked for while a move is out is about the folder it was asked in, and the move may land elsewhere.
    // These steps go on in quieter folders than the test folder, whose earlier changes are still being reported.
    auto readsBefore = std::make_shared<UINT>(0);
    auto oldWatch = std::make_shared<UINT>(0);
    add(L"a refresh a rename asks for while a move is loading is not read again where the move lands (4.5)",
        [=, this] {
            *readsBefore = generation_;
            *oldWatch = watch_.message();
            open(path(L"sub"), Nav::New);
            refresh(ViewState::selecting(L"file1.txt"));
        },
        [=, this] {
            selfTest_->note = std::to_wstring(generation_ - *readsBefore) + L" read(s)";
            return at(path(L"sub")) && !refreshQueued_ && generation_ == *readsBefore + 1;
        });
    // Each watch's notices come under a number of their own: one still on its way when the watch goes is told apart.
    add(L"a notice the old watch sent before it went reads nothing (4.5)",
        [=, this] {
            *readsBefore = generation_;
            PostMessageW(wnd_, *oldWatch, 0, 0);
        },
        [=, this] {
            selfTest_->note = std::to_wstring(generation_ - *readsBefore) + L" read(s)";
            return GetTickCount64() - selfTest_->startTick >= 800 && !refreshQueued_ && generation_ == *readsBefore;
        });
    add(L"...and one from the watch it has now reads the folder again (4.5)",
        [=, this] {
            *readsBefore = generation_;
            PostMessageW(wnd_, watch_.message(), 0, 0);
        },
        [=, this] { return idle() && !refreshQueued_ && generation_ == *readsBefore + 1; });
    add(L"a refresh that a move replaced is not read again where the move lands (4.5)",
        [=, this] {
            *readsBefore = generation_;
            refresh();
            open(path(L"Bookmarks"), Nav::New);
        },
        [=, this] {
            selfTest_->note = std::to_wstring(generation_ - *readsBefore) + L" read(s)";
            return at(path(L"Bookmarks")) && !refreshQueued_ && generation_ == *readsBefore + 2;
        });
    add(L"...not even when the move lands on the folder that refresh was reading",
        [=, this] {
            *readsBefore = generation_;
            refresh();
            open(path(L"Bookmarks"), Nav::New);
        },
        [=, this] {
            selfTest_->note = std::to_wstring(generation_ - *readsBefore) + L" read(s)";
            return at(path(L"Bookmarks")) && !refreshQueued_ && generation_ == *readsBefore + 2;
        });
    backHome(L"(back to the test folder)");
    // It beeps only for what the user did wrong (4.9): counted here, as a self-test is kept quiet.
    auto beepsBefore = std::make_shared<int>(0);
    add(L"what works says so without a beep: F5 says Refreshed (4.9)",
        [=, this] {
            *beepsBefore = beeps_;
            SetFocus(list_.hwnd());
            selfTestKey(VK_F5);
        },
        [=, this] { return at(dir) && message() == L"Refreshed" && beeps_ == *beepsBefore; });
    add(L"...and a typed folder that can't be opened leaves the tab where it was and says why, with one beep (4.3, 4.9)",
        [=, this] {
            *beepsBefore = beeps_;
            goTo(path(L"no such folder"));
        },
        [=, this] { return at(dir) && statusHas(L"no such folder") && beeps_ == *beepsBefore + 1; });
    add(L"a command that does not exist says Can't find",
        [=, this] { goTo(L"no-such-program-qoqdir"); },
        [=, this] {
            DWORD from = 0, to = 0;   // the text stays selected, so it can be corrected (5.3)
            SendMessageW(address_, EM_GETSEL, WPARAM(&from), LPARAM(&to));
            return at(dir) && statusHas(L"Can't find") && from == 0 && int(to) == GetWindowTextLengthW(address_);
        });
    // The program is looked up on the PATH and started on a worker, so a folder there that doesn't answer (Windows can
    // take 20 to 60 s to give up on one) can't hold the window (4.1). Here the PATH's first folder is on a server that
    // never answers (the process's own PATH, for this step: nothing else on the PC sees it): the key press returns at
    // once, and Can't find comes once Windows has given up. Its reply is a message, so it can't be in before that.
    auto answeredAtOnce = std::make_shared<bool>(false);
    auto pathKept = std::make_shared<std::wstring>(32767, L'\0');
    add(L"a typed command is looked up and started on a worker, so a folder on the PATH that doesn't answer can't "
        L"hold the window (4.1)",
        [=, this] {
            setMessage(L"");
            pathKept->resize(GetEnvironmentVariableW(L"PATH", pathKept->data(), DWORD(pathKept->size())));
            SetEnvironmentVariableW(L"PATH", (L"\\\\192.0.2.15\\share;" + *pathKept).c_str());
            t0 = nowMs();
            goTo(L"no-such-program-qoqdir");
            keyMs = nowMs() - t0;
            *answeredAtOnce = !statusMessage().empty();
            selfTest_->note = L"the key press took " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [=, this] {
            if (*answeredAtOnce) selfTest_->note = L"answered before the key press returned";
            return !*answeredAtOnce && keyMs < 100 && statusHas(L"Can't find");
        },
        90000);
    // A late reply (a folder on the PATH that doesn't answer) must not take the focus back from where the user went:
    // keys typed there, or a rename box, would end up in the address bar.
    add(L"...and its Can't find leaves the focus where it went meanwhile (5.3)",
        [=, this] {
            SetEnvironmentVariableW(L"PATH", pathKept->c_str());   // the PATH as it was
            setMessage(L"");
            goTo(L"no-such-program-qoqdir");
            SetFocus(list_.hwnd());
        },
        [=, this] { return commandsDone_ == commands_ && statusHas(L"Can't find") && GetFocus() == list_.hwnd(); });
    add(L"a program typed by name is Windows' own, not a file of that name in the folder shown",
        [=, this] {
            writeFile(path(L"rundll32.exe"));   // not a program: run from here, it would fail
            setMessage(L"");
            *commandsBefore = commands_;
            goTo(L"rundll32");
        },
        [=, this] {
            if (commands_ != *commandsBefore + 1) return false;   // never started: no reply to wait for
            if (commandsDone_ != commands_) return false;   // looked up on a worker: the decoy stays until its reply
            DeleteFileW(path(L"rundll32.exe").c_str());
            selfTest_->note = L"status: " + statusMessage();
            return at(dir) && statusMessage().empty();
        });
    auto resolved = std::make_shared<std::pair<bool, bool>>();   // {a name not on PATH is refused, "cmd" resolves}
    add(L"a program name on neither the PATH nor App Paths is refused, not run from the folder shown",
        [=, this] {
            writeFile(path(L"qoqnotonpath.exe"));   // a decoy in the folder: commandProgram must ignore it
            std::optional<std::wstring> decoy = commandProgram(L"qoqnotonpath");
            std::optional<std::wstring> onPath = commandProgram(L"cmd");
            DeleteFileW(path(L"qoqnotonpath.exe").c_str());
            resolved->first = !decoy;
            resolved->second = onPath && onPath->size() >= 7 && onPath->find(L'\\') != std::wstring::npos &&
                               _wcsicmp(onPath->substr(onPath->size() - 7).c_str(), L"cmd.exe") == 0;
            selfTest_->note = L"cmd -> " + onPath.value_or(L"(none)") + L", decoy " + (decoy ? *decoy : L"(refused)");
        },
        [=, this] { return resolved->first && resolved->second; });
    auto firstOnPath = std::make_shared<std::wstring>();
    add(L"a program name is found folder by folder along the PATH, as cmd and the Run box find it: a .cmd in an "
        L"earlier folder wins over an .exe in a later one (5.3)",
        [=, this] {
            CreateDirectoryW(path(L"pathA").c_str(), nullptr);
            CreateDirectoryW(path(L"pathB").c_str(), nullptr);
            writeFile(path(L"pathA\\qoqprobe.cmd"));
            writeFile(path(L"pathB\\qoqprobe.exe"));
            // For this one call only: the process's own PATH, so nothing else on the PC sees it.
            std::wstring saved(32767, L'\0');
            saved.resize(GetEnvironmentVariableW(L"PATH", saved.data(), DWORD(saved.size())));
            SetEnvironmentVariableW(L"PATH", (path(L"pathA") + L";" + path(L"pathB")).c_str());
            *firstOnPath = commandProgram(L"qoqprobe").value_or(L"(none)");
            SetEnvironmentVariableW(L"PATH", saved.c_str());
            deleteTree(path(L"pathA"));
            deleteTree(path(L"pathB"));
            selfTest_->note = *firstOnPath;
        },
        [=, this] { return samePath(*firstOnPath, path(L"pathA\\qoqprobe.cmd")); });
    add(L"a web address that ends as a program's name does (www.example.com) is handed to Windows as one (5.3)", nullptr,
        [=, this] {
            selfTest_->note = commandProgram(L"www.qoqdir-test.com").value_or(L"(none)");
            return selfTest_->note == L"http://www.qoqdir-test.com" && !commandProgram(L"qoqdir-test.com");
        });
    // An empty PATHEXT, or blanks round its entries, is no reason to take a program's name for a document's: "cmd.exe"
    // would then be run from the folder shown (5.3).
    add(L"a program's name is found on the PATH when PATHEXT is empty or has blanks round its entries (5.3)", nullptr,
        [=, this] {
            std::wstring before = expandVars(L"%PATHEXT%");
            auto found = [](const wchar_t* exts, const wchar_t* name) {
                SetEnvironmentVariableW(L"PATHEXT", exts);
                return commandProgram(name).value_or(L"(none)");
            };
            std::wstring got = found(L"", L"cmd.exe") + L" | " + found(L" .COM ; .EXE ;.BAT", L"cmd") + L" | " +
                               found(L" .COM ; .EXE ;.BAT", L"cmd.exe");
            SetEnvironmentVariableW(L"PATHEXT", before.find(L'%') == std::wstring::npos ? before.c_str() : nullptr);
            selfTest_->note = got;
            wchar_t sys[MAX_PATH] = {};
            GetSystemDirectoryW(sys, MAX_PATH);
            std::wstring cmd = toLower(joinPath(sys, L"cmd.exe"));
            return toLower(got) == cmd + L" | " + cmd + L" | " + cmd;
        });
    // Windows sees no extension there ("Mr. Smith"), and would run a "Mr. Smith.exe" in the folder shown.
    add(L"a name with a blank after its period is a program's, not a document's, as Windows reads it (5.3)", nullptr,
        [=, this] {
            selfTest_->note = commandProgram(L"qoq. notonpath").value_or(L"(none)");
            return !commandProgram(L"qoq. notonpath");
        });

    add(L"(open This PC)", [=, this] { open(L"", Nav::New); }, [=, this] { return at(L""); });
    // Drives can't be renamed here (5.4): no box for F2, nor for the list's own edit, as Rename on a menu would ask.
    add(L"F2 on a drive opens no rename box, and neither does the list's own rename (5.4)",
        [=, this] {
            focusRow(list_.at(0).name);
            selfTestKey(VK_F2);
            selfTest_->note = list_.renaming() ? L"F2 opened a box" : L"";
            ListView_EditLabel(list_.hwnd(), 0);
            if (list_.renaming()) selfTest_->note += L" the list opened a box";
            cancelRename();
        },
        [=, this] { return at(L"") && selfTest_->note.empty() && !list_.renaming(); });
    // Windows' menus offer Rename for a drive, and for This PC: the status bar says they can't be (5.4).
    add(L"F2 or Rename on a drive, in the list or the tree, says drives can't be renamed here; Rename on This PC "
        L"says it can't be (5.4)",
        [=, this] {
            std::wstring told[4];
            setMessage(L"");
            focusRow(list_.at(0).name);
            selfTestKey(VK_F2);
            told[0] = message();
            setMessage(L"");
            itemVerb(L"rename", menuItems());
            told[1] = message();
            setMessage(L"");
            nodeVerb(L"rename", list_.at(0).name, false);
            told[2] = message();
            setMessage(L"");
            nodeVerb(L"rename", L"", false);
            told[3] = message();
            setMessage(L"");
            const std::wstring drives = L"Drives can't be renamed here", pc = L"This PC can't be renamed here";
            if (told[0] != drives || told[1] != drives || told[2] != drives || told[3] != pc)
                selfTest_->note = L"F2 '" + told[0] + L"', Rename '" + told[1] + L"', the tree's '" + told[2] +
                                  L"', This PC's '" + told[3] + L"'";
        },
        [=, this] { return at(L"") && selfTest_->note.empty() && !list_.renaming(); });
    add(L"typing . on This PC says Can't find (not handed to Windows, which opens Explorer)",
        [=, this] { setMessage(L""); goTo(L"."); },
        [=, this] {
            selfTest_->note = L"status: " + statusMessage();
            return at(L"") && statusHas(L"Can't find");
        });
    backHome(L"(back to the test folder from This PC)");
    add(L"Enter in an address bar left with only blanks and quotes goes nowhere: the path comes back, as on Esc (5.3)",
        [=, this] { goTo(L" \"\" "); },
        [=, this] {
            return GetTickCount64() - selfTest_->startTick >= 300 && at(dir) &&
                   windowText(address_) == locationText(tab().path) && GetFocus() == list_.hwnd();
        });
    backHome(L"(back to the test folder)");

    add(L"typing a folder path opens it", [=, this] { goTo(path(L"sub")); }, [=, this] { return at(path(L"sub")); });
    add(L"typing an unreachable network path does not freeze the window",
        [=, this] {
            SetWindowTextW(address_, L"\\\\192.0.2.1\\share");   // reserved test address: nothing answers
            SetFocus(address_);
            t0 = nowMs();
            selfTestKey(VK_RETURN);
            keyMs = nowMs() - t0;
            selfTest_->note = L"Enter took " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [=, this] { return keyMs < 100; });   // 4.1, item 15: well under 100 ms (the read is on a worker)
    add(L"...and opening another folder cancels it",
        [=, this] {
            // The network read reports back after its timeout, during a later step.
            uncountedLoad_ = generation_;
            open(dir, Nav::New);
        },
        [=, this] { return at(dir); }).whileLoading = true;
    add(L"typing the path to a folder shortcut opens the folder here, not in Explorer (4.4)",
        [=, this] {
            makeShortcut(path(L"ff-link.lnk"), path(L"sub"));
            goTo(path(L"ff-link.lnk"));
        },
        [=, this] { return at(path(L"sub")); });
    backHome(L"(back to the test folder)");
    add(L"typing a folder shortcut's name alone, in the folder it is in, opens the folder here too (4.4)",
        [=, this] { goTo(L"ff-link.lnk"); }, [=, this] { return at(path(L"sub")); });
    add(L"(remove the shortcut and return to the test folder)",
        [=, this] {
            DeleteFileW(path(L"ff-link.lnk").c_str());
            open(dir, Nav::New);
        },
        [=, this] { return at(dir) && !exists(path(L"ff-link.lnk")); });
    add(L"typing a subfolder's name opens it here (not in Explorer)", [=, this] { goTo(L"sub"); },
        [=, this] { return at(path(L"sub")); });
    add(L"typing ..\\ goes up", [=, this] { goTo(L"..\\"); }, [=, this] { return at(dir); });
    add(L"typing .\\sub opens it here (not in Explorer)", [=, this] { goTo(L".\\sub"); },
        [=, this] { return at(path(L"sub")); });
    // A path from the root without a drive ("\Users\...\qoqdir-selftest", as a script or another program can give one):
    // on the folder's own drive or share, as Explorer takes it (5.3).
    add(L"typing a path that starts at the root, without a drive, opens it on the folder's own drive",
        [=, this] {
            std::wstring root = dir;
            while (!parentPath(root).empty()) root = parentPath(root);   // "C:\" or "\\server\share"
            goTo(dir.substr(root.size() - (root.back() == L'\\' ? 1 : 0)));
        },
        [=, this] { return at(dir); });
    add(L"typing a path with \\\\?\\ in front opens that folder, and shows it the plain way (5.3)",
        [=, this] { goTo(L"\\\\?\\" + path(L"sub")); },
        [=, this] { return at(path(L"sub")) && windowText(address_) == path(L"sub"); });
    // "C:Users\...": Windows would start from a folder it keeps for that drive, and run it as a command (5.3).
    add(L"typing a path with no backslash after its drive's colon opens it from the drive's root (5.3)",
        [=, this] { goTo(dir.substr(0, 2) + dir.substr(3)); }, [=, this] { return at(dir); });
    backHome(L"(back to the test folder)");
    add(L"a long folder name of emojis is cut to fit its tab, ending in an ellipsis, with no broken character",
        [=, this] {
            std::wstring name;
            for (int i = 0; i < 40; ++i) name += L"\U0001F600";   // each is two UTF-16 units; the cut lands among them
            CreateDirectoryW(path(name).c_str(), nullptr);
            open(path(name), Nav::New);
        },
        [=, this] {
            if (!idle() || leafName(tab().path).size() != 80) return false;
            std::wstring shown = caption(active_);
            for (size_t i = 0; i < shown.size(); ++i)   // every high surrogate must be followed by its low one
                if (IS_HIGH_SURROGATE(shown[i]) && (i + 1 >= shown.size() || !IS_LOW_SURROGATE(shown[i + 1])))
                    return false;
            return shown.size() < 80 && shown.back() == L'…';
        });
    backHome(L"(back up to the test folder)");

    // A folder whose name looks like an environment variable: only what the user types is expanded.
    add(L"(open a folder literally named %TEMP%, with sub and other in it)",
        [=, this] {
            for (const wchar_t* name : {L"%TEMP%", L"%TEMP%\\sub", L"%TEMP%\\other"})
                CreateDirectoryW(path(name).c_str(), nullptr);
            open(path(L"%TEMP%"), Nav::New);
        },
        [=, this] { return at(path(L"%TEMP%")) && list_.count() == 2; });
    add(L"typing a subfolder's name in a folder named %TEMP% opens it (the folder's own path is not expanded)",
        [=, this] { goTo(L"sub"); },
        [=, this] {
            selfTest_->note = L"tab at " + tab().path + L", status: " + statusMessage();
            return at(path(L"%TEMP%\\sub"));
        });
    add(L"(back to the %TEMP% folder)", [=, this] { open(path(L"%TEMP%"), Nav::New); },
        [=, this] { return at(path(L"%TEMP%")) && list_.count() == 2; });
    add(L"Enter in the filter box opens only the highlighted match, not every selected one (5.4)",
        [=, this] {
            SetFocus(list_.hwnd());
            list_.selectAll();      // both folders selected, "sub" highlighted (it was just left)
            selfTestType(L"*");     // a filter both still match
            selfTestKey(VK_RETURN);
        },
        [=, this] {
            selfTest_->note = L"tab at " + tab().path + L", " + std::to_wstring(tabs_.size()) + L" tab(s)";
            return at(path(L"%TEMP%\\sub")) && tabs_.size() == 1;
        });
    add(L"(close any tabs that opened)",
        [=, this] { while (tabs_.size() > 1) closeTab(int(tabs_.size()) - 1); },
        [=, this] { return idle() && tabs_.size() == 1; });
    backHome(L"(back to the test folder)");
    add(L"(remove the %TEMP% folder)",
        [=, this] {
            for (const wchar_t* name : {L"%TEMP%\\sub", L"%TEMP%\\other", L"%TEMP%"})
                RemoveDirectoryW(path(name).c_str());
            refresh();
        },
        [=, this] { return at(dir) && !list_.opensHere(L"%TEMP%"); });

    // Hidden items, the filter during a load, a refresh queued before a failure.
    add(L"(add a hidden file and a hidden folder)",
        [=, this] {
            writeFile(path(L"secret.txt"));
            CreateDirectoryW(path(L"hid").c_str(), nullptr);
            for (const wchar_t* name : {L"secret.txt", L"hid"})
                SetFileAttributesW(path(name).c_str(), GetFileAttributesW(path(name).c_str()) | FILE_ATTRIBUTE_HIDDEN);
            refresh();
        },
        [=, this] { return idle() && !listed(L"secret.txt") && !listed(L"hid"); });
    auto loads = std::make_shared<UINT>(0);
    add(L"Ctrl+H shows hidden files at once, without reading the folder again",
        [=, this] {
            *loads = generation_;
            SetFocus(list_.hwnd());
            selfTestKey('H', true);
        },
        [=, this] {
            selfTest_->note = std::to_wstring(generation_ - *loads) + L" read(s)";
            return idle() && listed(L"secret.txt") && generation_ == *loads;
        });
    add(L"(Ctrl+H hides them again)", [=, this] { selfTestKey('H', true); },
        [=, this] { return idle() && !listed(L"secret.txt"); });
    // The "…" button's menu (5.1), as it would open now: a line's text, and whether it has a check.
    auto moreLine = [this](UINT cmd) {
        Menu m = moreMenu();
        wchar_t text[80] = {};
        GetMenuStringW(m.get(), cmd, text, 80, MF_BYCOMMAND);
        return std::pair{std::wstring(text), (GetMenuState(m.get(), cmd, MF_BYCOMMAND) & MF_CHECKED) != 0};
    };
    add(L"the \"…\" menu shows each line's key, and a check by a part shown: the tree, not hidden files (5.1)",
        nullptr, [=, this] {
            return GetMenuItemCount(moreMenu().get()) == 14 && moreLine(2).first == L"Reopen closed tab\tCtrl+Shift+T" &&
                   moreLine(8).first == L"Open a terminal here\tCtrl+`" && moreLine(14).first == L"Keyboard shortcuts\tF1" &&
                   moreLine(11) == std::pair{std::wstring(L"Folder tree\tCtrl+B"), treeShown_} &&
                   moreLine(10) == std::pair{std::wstring(L"Hidden files\tCtrl+H"), false} && !moreLine(2).second;
        });
    add(L"its \"Hidden files\" does what Ctrl+H does, and then has a check (5.1)", [=, this] { moreChoice(10); },
        [=, this] { return idle() && listed(L"secret.txt") && statusHas(L"Showing hidden files") && moreLine(10).second; });
    add(L"(again: hides them, and the check goes)", [=, this] { moreChoice(10); },
        [=, this] { return idle() && !listed(L"secret.txt") && !moreLine(10).second; });
    add(L"typing a hidden folder's name opens it here (not in Explorer)",
        [=, this] { goTo(L"hid"); },
        [=, this] { return at(path(L"hid")); });
    add(L"letters typed while a folder loads stay in the filter box when it lands (5.4)",
        [=, this] {
            open(dir, Nav::New);   // back up from "hid"
            SetFocus(list_.hwnd());
            selfTestType(L"file");
        },
        [=, this] {
            selfTest_->note = L"filter \"" + windowText(filter_) + L"\"";
            return at(dir) && windowText(filter_) == L"file";
        });
    add(L"a folder that fails to open leaves the filter of the folder still shown",
        [=, this] { open(path(L"no-such-folder"), Nav::New); },
        [=, this] {
            selfTest_->note = L"filter \"" + windowText(filter_) + L"\"";
            return at(dir) && windowText(filter_) == L"file";
        });
    add(L"(and so does one that fails after taking over from another that was still loading)",
        [=, this] {
            open(path(L"no-such-folder"), Nav::New);
            open(path(L"no-such-folder-2"), Nav::New);   // before the first has failed
        },
        [=, this] {
            selfTest_->note = L"filter \"" + windowText(filter_) + L"\"";
            return at(dir) && idle() && windowText(filter_) == L"file";
        });
    add(L"a refresh queued just before a tab became not available waits for F5 (4.3)",
        [=, this] {
            queueRefresh(std::nullopt);   // a drive came or went, just before
            showUnavailable(dir, ERROR_BAD_NETPATH);   // then it became unreachable
            SendMessageW(wnd_, WM_TIMER, kRefreshTimer, 0);          // and the queued refresh fires
        },
        [=, this] {
            return idle() && tab().unavailable && statusHas(L"not available");
        });
    add(L"(F5 shows it again)", [=, this] { selfTestKey(VK_F5); }, [=, this] { return at(dir) && !tab().unavailable; });

    // History entries for deleted folders, and shortcuts.
    add(L"(open a folder that will be deleted)",
        [=, this] { CreateDirectoryW(path(L"temp1").c_str(), nullptr); open(path(L"temp1"), Nav::New); },
        [=, this] { return at(path(L"temp1")); });
    backHome(L"(go back to the test folder)");
    add(L"Back to a deleted folder drops it from history instead of getting stuck",
        [=, this] { RemoveDirectoryW(path(L"temp1").c_str()); selfTestKey(VK_LEFT, false, false, true); },
        [=, this] { return at(dir) && (tab().back.empty() || !samePath(tab().back.back(), path(L"temp1"))); });
    add(L"(go into a temp folder)",
        [=, this] { CreateDirectoryW(path(L"temp2").c_str(), nullptr); open(path(L"temp2"), Nav::New); },
        [=, this] { return at(path(L"temp2")); });
    add(L"(go back, so the temp folder waits ahead in the history)",
        [=, this] { selfTestKey(VK_LEFT, false, false, true); },
        [=, this] { return at(dir) && !tab().forward.empty() && samePath(tab().forward.back(), path(L"temp2")); });
    add(L"Forward to a deleted folder drops it from history instead of getting stuck",
        [=, this] { RemoveDirectoryW(path(L"temp2").c_str()); selfTestKey(VK_RIGHT, false, false, true); },
        [=, this] { return at(dir) && (tab().forward.empty() || !samePath(tab().forward.back(), path(L"temp2"))); });
    add(L"a shortcut to a folder opens it here",
        [=, this] {
            makeShortcut(path(L"sub-link.lnk"), path(L"sub"));
            refresh(ViewState::selecting(L"sub-link.lnk"));
        },
        enterWhen({L"sub-link.lnk"}));
    add(L"(the shortcut's folder is shown)", nullptr, [=, this] { return at(path(L"sub")); });
    backHome(L"(back up to the test folder)");
    add(L"a shortcut whose target ends with a backslash opens the folder with a clean path",
        [=, this] {
            makeShortcut(path(L"slash.lnk"), path(L"sub") + L"\\");   // as hand-made shortcuts often have it
            openShortcut(path(L"slash.lnk"), false);
        },
        [=, this] { return at(path(L"sub")) && tab().path.back() != L'\\'; });   // else the caption and Up break
    backHome(L"(back up to the test folder)");
    add(L"Ctrl+Enter on a shortcut to a folder opens it in a new background tab (not in Explorer)",
        [=, this] {
            list_.select({L"sub-link.lnk"}, L"sub-link.lnk");
            SetFocus(list_.hwnd());
            selfTestKey(VK_RETURN, true);
        },
        [=, this] { return tabs_.size() == 2 && samePath(tabs_[size_t(active_) + 1].path, path(L"sub")) && at(dir); });
    add(L"(close that tab)", [=, this] { closeTab(active_ + 1); }, [=, this] { return idle() && tabs_.size() == 1; });
    add(L"Enter on two shortcuts to folders, one whose target ends with a backslash, opens both in background tabs",
        [=, this] {
            makeShortcut(path(L"slash2.lnk"), path(L"sub") + L"\\");
            refresh(ViewState{{L"sub-link.lnk", L"slash2.lnk"}, L"sub-link.lnk"});
        },
        enterWhen({L"sub-link.lnk", L"slash2.lnk"}));
    add(L"(both are in tabs behind the test folder, with clean paths, so with captions)", nullptr, [=, this] {
        if (tabs_.size() != 3 || !at(dir)) return false;
        selfTest_->note = L"tab paths: " + tabs_[1].path + L" | " + tabs_[2].path;
        return samePath(tabs_[1].path, path(L"sub")) && samePath(tabs_[2].path, path(L"sub"));   // not "sub\"
    });
    add(L"(close those tabs)", [=, this] { closeTab(1); closeTab(1); },
        oneTabHome);
    add(L"in a network folder that is not available, paste, new folder and a drag over its tab return at once",
        [=, this] {
            // As if this tab's folder had just failed to load (a real failure can take minutes to arrive).
            tab().path = L"\\\\192.0.2.1\\share";
            showUnavailable(tab().path, ERROR_BAD_NETPATH);
            POINTL cursor = tabPoint(active_);
            Com<IDataObject> data = dataObject(wnd_, path(L"file1.txt"));
            if (!data) return noData();
            DWORD effect = DROPEFFECT_COPY;
            SetFocus(list_.hwnd());
            t0 = nowMs();
            selfTestKey('V', true);
            selfTestKey('N', true, true);
            tabDrop_->DragEnter(data.get(), MK_LBUTTON, cursor, &effect);
            tabDrop_->DragLeave();
            keyMs = nowMs() - t0;
            selfTest_->note = L"took " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [=, this] { return keyMs < 100; });
    auto propertiesBefore = std::make_shared<int>(0);
    add(L"Alt+Enter in a tab that is not available opens nothing: there is no folder to show properties of",
        [=, this] {
            *propertiesBefore = propertiesAsked_;
            SetFocus(list_.hwnd());
            selfTestKey(VK_RETURN, false, false, true);
        },
        // Windows is never asked (the empty list's "" would have opened This PC's System page).
        [=, this] { return propertiesAsked_ == *propertiesBefore; });
    // A share that stopped answering after its folder was read: shown as read, without a read (it would wait on the
    // share). Another server than the typed path's above, which Windows has just given up on: for half a minute or
    // so it answers for that one at once.
    auto foldersBefore = std::make_shared<int>(0);
    add(L"Ctrl+Shift+N in a network folder that stopped answering keeps the window responsive (4.1)",
        [=, this] {
            Listing shown;
            shown.path = L"\\\\192.0.2.2\\share";
            list_.setListing(std::move(shown));
            *foldersBefore = newFoldersDone_;
            setMessage(L"");
            SetFocus(list_.hwnd());
            waitsFrom();
            selfTestKey('N', true, true);
        },
        [=, this] {
            int stall = noteWaited();
            return GetTickCount64() - selfTest_->startTick >= 1000 && stall < 450;
        });
    // Its reply changes the status bar and could open a name box: it must be in before any later step.
    add(L"(its reply, once Windows gives up on the share, says why in the status bar)", nullptr,
        [=, this] {
            selfTest_->note = message();
            return newFoldersDone_ > *foldersBefore && !message().empty() && !list_.renaming();
        },
        60000);
    add(L"(back to the test folder)", reopenHome, [=, this] { return at(dir); });
    // Paste, Copy and the menus ask the shell about the folder on the window thread: in a network folder whose server
    // stopped answering after it was read, its server is asked first, 1 s at most, and a late one is named (4.1). Each
    // step has a server of its own: for half a minute after Windows gives up on one, it answers for that one at once.
    auto deadShare = [=, this](const std::wstring& share, bool oneFile) {
        Listing shown;
        shown.path = share;
        if (oneFile) {
            Item file;
            file.name = L"a.txt";
            shown.items.push_back(file);
        }
        list_.setListing(std::move(shown));
        if (oneFile) list_.select({L"a.txt"}, L"a.txt");
        setMessage(L"");
        SetFocus(list_.hwnd());
        waitsFrom();
    };
    auto answeredSoon = [=, this](const std::wstring& share) {
        int stall = noteWaited();
        return GetTickCount64() - selfTest_->startTick >= 1500 && stall < 1450 && message() == L"Can't reach " + share;
    };
    add(L"Ctrl+V in a network folder that stopped answering asks its server first, 1 s at most (4.1)",
        [=, this] {
            deadShare(L"\\\\192.0.2.7\\share", false);
            selfTestKey('V', true);
        },
        [=] { return answeredSoon(L"\\\\192.0.2.7\\share"); });
    add(L"...and so does Ctrl+C on a file there (4.1)",
        [=, this] {
            deadShare(L"\\\\192.0.2.8\\share", true);
            selfTestKey('C', true);
        },
        [=] { return answeredSoon(L"\\\\192.0.2.8\\share"); });
    add(L"...and the menu of the list's empty space (4.1)",
        [=, this] {
            deadShare(L"\\\\192.0.2.9\\share", false);
            RECT r{};
            GetClientRect(list_.hwnd(), &r);
            POINT pt{r.right / 2, r.bottom - 5};
            ClientToScreen(list_.hwnd(), &pt);
            onContextMenu(list_.hwnd(), pt);
        },
        [=] { return answeredSoon(L"\\\\192.0.2.9\\share"); });
    // A drop there would ask the shell for the folder's drop target on the window thread: the drag waits for a worker
    // to find the server answering, and is refused meanwhile (4.1).
    add(L"...and a drag over the list there is refused at once, not waited for (4.1)",
        [=, this] {
            deadShare(L"\\\\192.0.2.11\\share", false);
            RECT r{};
            GetClientRect(list_.hwnd(), &r);
            POINT pt{r.right / 2, r.bottom - 5};
            ClientToScreen(list_.hwnd(), &pt);
            Com<IDataObject> data = dataObject(wnd_, path(L"file1.txt"));
            dragEffect = DROPEFFECT_COPY;   // what fails the step, should there be no drag to make
            keyMs = 1e9;
            if (!data) return noData();
            t0 = nowMs();
            listDrop_->DragEnter(data.get(), MK_LBUTTON, {pt.x, pt.y}, &dragEffect);
            DWORD over = DROPEFFECT_COPY;
            listDrop_->DragOver(MK_LBUTTON, {pt.x, pt.y}, &over);
            dragEffect |= over;
            listDrop_->DragLeave();
            keyMs = nowMs() - t0;
            selfTest_->note = L"took " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [] { return dragEffect == DROPEFFECT_NONE && keyMs < 100; });
    // So is one over a folder's row there, whose drop target would be asked for on the window thread too (4.1).
    add(L"...and so is one over a folder's row there (4.1, 5.8)",
        [=, this] {
            deadShare(L"\\\\192.0.2.17\\share", false);
            Listing shown;
            shown.path = L"\\\\192.0.2.17\\share";
            Item folder;
            folder.name = L"d";
            folder.attrs = FILE_ATTRIBUTE_DIRECTORY;
            shown.items.push_back(folder);
            list_.setListing(std::move(shown));
            UpdateWindow(list_.hwnd());
            Com<IDataObject> data = dataObject(wnd_, path(L"file1.txt"));
            dragEffect = DROPEFFECT_COPY;
            keyMs = 1e9;
            if (!data) return noData();
            t0 = nowMs();
            listDrop_->DragEnter(data.get(), MK_LBUTTON, rowPoint(L"d"), &dragEffect);
            listDrop_->DragLeave();
            keyMs = nowMs() - t0;
            selfTest_->note = L"took " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [] { return dragEffect == DROPEFFECT_NONE && keyMs < 100; });
    // Once its server answers, the row takes the drop as one on this PC does: asked for after the folder shown, so a
    // share that is off is asked once, not once for each row the pointer crosses (4.1, 5.8).
    auto rowSeen = std::make_shared<std::wstring>();
    add(L"...which takes a drop once a worker has found the server answering for the folder shown, and then for the row, "
        L"in that drag only (4.1, 5.8)",
        [=, this] {
            POINTL over = rowPoint(L"d");
            POINT pt{over.x, over.y};
            const std::wstring share = L"\\\\192.0.2.17\\share", row = share + L"\\d";
            auto goesIn = [&]() -> std::wstring {
                std::optional<std::wstring> to = listDropTarget(&pt, {});
                return !to ? L"refused" : *to == row ? L"the row" : *to;
            };
            std::wstring seen = goesIn();   // a worker asks the server about the folder shown
            onReached(share, true);         // as when it answers
            seen += L", " + goesIn();       // and now about the row
            onReached(row, true);
            seen += L", " + goesIn();
            listDropTarget(nullptr, {});   // the drag ends: answers after it are none for the next
            onReached(share, true);
            onReached(row, true);
            seen += L", " + goesIn();
            listDropTarget(nullptr, {});
            *rowSeen = selfTest_->note = seen;
        },
        [=] { return *rowSeen == L"refused, refused, the row, refused"; });
    // Properties, a drag out of the list and the end of a rename ask the server first too: each asks Windows about the
    // folder on the window thread (4.1). Properties is for the folder the tab shows: here the tab is on that share too.
    add(L"...and so does Alt+Enter on a file there (4.1)",
        [=, this] {
            deadShare(L"\\\\192.0.2.12\\share", true);
            tab().path = L"\\\\192.0.2.12\\share";
            selfTestKey(VK_RETURN, false, false, true);
        },
        [=] { return answeredSoon(L"\\\\192.0.2.12\\share"); });
    add(L"...and a drag of a file out of the list there (4.1)",
        [=, this] {
            tab().path = dir;
            deadShare(L"\\\\192.0.2.13\\share", true);
            NMLISTVIEW begin{};
            begin.hdr.hwndFrom = list_.hwnd();
            begin.hdr.idFrom = UINT_PTR(GetDlgCtrlID(list_.hwnd()));
            begin.hdr.code = LVN_BEGINDRAG;
            begin.iItem = 0;
            onNotify(&begin.hdr);
        },
        [=] { return answeredSoon(L"\\\\192.0.2.13\\share"); });
    add(L"...and the end of a rename there (4.1)",
        [=, this] {
            deadShare(L"\\\\192.0.2.14\\share", true);
            rename_ = {L"\\\\192.0.2.14\\share\\a.txt", L"b.txt", list_.visit()};
            PostMessageW(wnd_, WM_APP_RENAME, 0, 0);
        },
        [=] { return answeredSoon(L"\\\\192.0.2.14\\share"); });
    // A file's own icon is read on a worker (4.1): there, a program's would hold the window for Windows' timeout. Its
    // row, drawn, asks for it; the window keeps answering meanwhile.
    add(L"...and a program's row there, drawn, asks for its own icon without holding the window (4.1)",
        [=, this] {
            deadShare(L"\\\\192.0.2.16\\share", false);
            Listing shown;
            shown.path = L"\\\\192.0.2.16\\share";
            Item program;
            program.name = L"tool.exe";
            shown.items.push_back(program);
            list_.setListing(std::move(shown));
            UpdateWindow(list_.hwnd());
        },
        [=, this] {
            int stall = noteWaited();
            return GetTickCount64() - selfTest_->startTick >= 1500 && stall < 450;
        });
    add(L"(back to the test folder)", reopenHome, [=, this] { return at(dir); });
    add(L"a shortcut to a folder that is gone says so here (no Windows dialog)",
        [=, this] {
            makeShortcut(path(L"gone.lnk"), path(L"no-such-folder"));
            refresh(ViewState::selecting(L"gone.lnk"));
        },
        enterWhen({L"gone.lnk"}));
    add(L"(the status bar names the missing folder, and the tab stays put)", nullptr,
        [=, this] { return at(dir) && statusHas(L"no-such-folder"); });
    // The drive letter the next step makes, until it is removed: left, it would show among the user's drives until they
    // sign out. The cleanup tries again, and fails while it can't.
    auto madeDrive = std::make_shared<std::wstring>();
    auto dropDrive = [=, this] {
        if (!madeDrive->empty() &&
            DefineDosDeviceW(DDD_REMOVE_DEFINITION | DDD_EXACT_MATCH_ON_REMOVE | DDD_NO_BROADCAST_SYSTEM,
                             madeDrive->c_str(), path(L"pack").c_str()))
            madeDrive->clear();
        return madeDrive->empty();
    };
    add(L"a bookmark whose drive letter is gone (a flash drive that came back under another letter) opens its folder "
        L"where the shortcut says it is, relative to itself (5.6)",
        [=, this] {
            // The folder under a drive letter of its own, as on a flash drive: the shortcut is made through the letter,
            // and then the letter goes, as it does when the drive comes back as another one. Only a free letter, and
            // the shortcut opened only once it is there: Windows would ask what to do about a missing one.
            DWORD used = GetLogicalDrives();
            wchar_t letter = L'Z';
            while (letter >= L'D' && (used & (1u << (letter - L'A')))) --letter;
            if (letter < L'D') {
                selfTest_->note = L"no drive letter free";
                return;
            }
            std::wstring drive = std::wstring(1, letter) + L":";
            CreateDirectoryW(path(L"pack").c_str(), nullptr);
            CreateDirectoryW(path(L"pack\\target").c_str(), nullptr);
            if (!DefineDosDeviceW(DDD_NO_BROADCAST_SYSTEM, drive.c_str(), path(L"pack").c_str())) {
                selfTest_->note = L"can't make " + drive;
                return;
            }
            *madeDrive = drive;
            makeShortcut(drive + L"\\go.lnk", drive + L"\\target");   // both through the letter: Windows stores the way between them
            if (!dropDrive()) {
                selfTest_->note = L"can't remove " + drive;
                return;
            }
            if (!exists(path(L"pack\\go.lnk"))) {
                selfTest_->note = L"no shortcut made";
                return;
            }
            openShortcut(path(L"pack\\go.lnk"), false);
        },
        [=, this] { return at(path(L"pack\\target")); });
    backHome(L"(back to the test folder)");
    add(L"(remove them)",
        [=, this] {
            dropDrive();
            deleteTree(path(L"pack"));
        },
        [=, this] {
            if (!dropDrive()) selfTest_->note = L"can't remove " + *madeDrive;
            return madeDrive->empty() && !exists(path(L"pack"));
        });
    add(L"a shortcut to This PC opens This PC here (not in Explorer)",
        [=, this] {
            makeShortcut(path(L"pc.lnk"), L"");
            refresh(ViewState::selecting(L"pc.lnk"));
        },
        enterWhen({L"pc.lnk"}));
    add(L"(This PC is shown, with its drives)", nullptr, [=, this] { return at(L"") && list_.count() > 0; });
    backHome(L"(back to the test folder)");

    // Regression tests for bugs fixed earlier.
    add(L"holding F5 while a folder loads does not start more loads",
        [=, this] {
            UINT before = generation_;
            open(path(L"sub"), Nav::New);
            SetFocus(list_.hwnd());
            for (int i = 0; i < 20; ++i) selfTestKey(VK_F5);   // like a held-down key
            selfTest_->note = std::to_wstring(generation_ - before) + L" load(s) started";
        },
        [=, this] { return at(path(L"sub")) && selfTest_->note == L"1 load(s) started"; });
    add(L"holding Backspace goes up once while the folder above loads, not again at every repeat (4.2)",
        [=, this] {
            UINT before = generation_;
            SetFocus(list_.hwnd());
            selfTestKey(VK_BACK);
            for (int i = 0; i < 19; ++i)   // its repeats, with the key down already
                onKey({WM_KEYDOWN, VK_BACK, list_.hwnd(), false, false, false, true});
            selfTest_->note = std::to_wstring(generation_ - before) + L" load(s) started";
        },
        [=, this] { return at(dir) && selfTest_->note == L"1 load(s) started"; });
    backHome(L"(back up to the test folder again)");
    add(L"a background refresh never cancels a folder being opened",
        [=, this] {
            open(path(L"sub"), Nav::New);
            SendMessageW(wnd_, WM_TIMER, kRefreshTimer, 0);   // auto-refresh fires while "sub" is loading
        },
        [=, this] { return at(path(L"sub")); });
    add(L"\"Loading...\" goes away after a slow refresh",
        [=, this] {
            refresh();
            SendMessageW(wnd_, WM_TIMER, kLoadingTimer, 0);   // as if the refresh took over 250 ms
        },
        [=, this] { return idle() && statusMessage() != L"Loading…"; });
    auto saidLoading = std::make_shared<bool>(false);
    add(L"...and what it took the place of comes back: a slow F5 still says Refreshed (4.1)",
        [=, this] {
            refreshAll();
            SendMessageW(wnd_, WM_TIMER, kLoadingTimer, 0);   // as if the refresh took over 250 ms
            *saidLoading = statusMessage() == L"Loading…";
        },
        [=, this] { return *saidLoading && idle() && statusMessage() == L"Refreshed"; });
    add(L"back up to the test folder", [=, this] { SetFocus(list_.hwnd()); selfTestKey(VK_BACK); }, [=, this] { return at(dir); });
    add(L"(open a folder two levels down)",
        [=, this] { CreateDirectoryW(path(L"sub\\deep").c_str(), nullptr); open(path(L"sub\\deep"), Nav::New); },
        [=, this] { return at(path(L"sub\\deep")); });
    add(L"a removed drive is noticed by a tab two folders deep (shown as not available)",
        [=, this] {
            // Two levels down only WM_DEVICECHANGE tells: drop the watch, remove the folder, send it.
            watch_ = {};
            RemoveDirectoryW(path(L"sub\\deep").c_str());
            volumeChange(DBT_DEVICEREMOVECOMPLETE);
        },
        [=, this] {
            return at(path(L"sub\\deep")) && list_.count() == 0 && statusHas(L"not available");
        });
    add(L"(back to the test folder)", reopenHome, [=, this] { return at(dir); });

    // Slow lookups happen on worker threads (so network drives cannot freeze the window). The program is copied in
    // first, on a thread of its own: a virus scanner can hold a new program's copy for seconds, and that is no part of
    // what the window does.
    auto programCopied = std::make_shared<std::atomic<bool>>(false);
    add(L"(a program, copied in)",
        [=, this] {
            std::thread([programCopied, to = path(L"tool.exe")] {
                wchar_t cmd[MAX_PATH] = {};
                GetSystemDirectoryW(cmd, MAX_PATH);
                CopyFileW(joinPath(cmd, L"cmd.exe").c_str(), to.c_str(), FALSE);
                *programCopied = true;
            }).detach();
        },
        [=] { return programCopied->load(); }, 60000);
    add(L"a program's own icon arrives from the background", [=, this] { refresh(); },
        [=, this] {
            SHFILEINFOW sfi = fileInfo(path(L"tool.exe"), 0, SHGFI_SYSICONINDEX | SHGFI_SMALLICON).value_or(SHFILEINFOW{});
            for (int row = 0; row < list_.count(); ++row) {
                if (list_.at(row).name != L"tool.exe") continue;
                LVITEMW item{};
                item.mask = LVIF_IMAGE;
                item.iItem = row;
                ListView_GetItem(list_.hwnd(), &item);
                return idle() && item.iImage == sfi.iIcon;
            }
            return false;
        });
    // Own icons are read for the rows on screen, a screenful at a time as the list scrolls, not for the whole folder:
    // System32 has 700 programs (4.7).
    add(L"(a folder of 300 shortcuts, each with its own icon)",
        [=, this] {
            CreateDirectoryW(path(L"links").c_str(), nullptr);
            // One saved, the rest copies of it: each save sends a shell notice, and a stream of them makes Windows
            // report no other change, to any program, for a while (heardAgain).
            std::wstring first = path(L"links\\link 0.lnk");
            makeShortcut(first, path(L"sub"));
            for (int i = 1; i < 300; ++i)
                CopyFileW(first.c_str(), path(L"links\\link " + std::to_wstring(i) + L".lnk").c_str(), TRUE);
            open(path(L"links"), Nav::New);
        },
        [=, this] { return at(path(L"links")) && list_.count() == 300; }, 20000);
    auto iconsRead = [this](int pages) {   // read for a few rows more than that many screenfuls at most
        size_t read = list_.ownIconCount();
        int page = ListView_GetCountPerPage(list_.hwnd());
        selfTest_->note = std::to_wstring(read) + L" read, " + std::to_wstring(page) + L" rows to a screenful";
        return read > 0 && read <= size_t(pages * page + 4);
    };
    add(L"in a folder of 300 shortcuts, own icons are read only for the rows on screen (4.7)", nullptr,
        [=, this] {
            return GetTickCount64() - selfTest_->startTick >= 1000 && list_.ownIconKnown(list_.at(0).name) &&
                   iconsRead(1);
        });
    add(L"scrolled to the end, its last rows get their own icons too, and two screenfuls in all were read (4.7)",
        [=, this] { ListView_EnsureVisible(list_.hwnd(), list_.count() - 1, FALSE); },
        [=, this] { return list_.ownIconKnown(list_.at(list_.count() - 1).name) && iconsRead(2); });
    add(L"(remove them)",
        [=, this] {
            open(dir, Nav::New);
            deleteTree(path(L"links"));
        },
        [=, this] { return at(dir) && !exists(path(L"links")); }, 10000);
    // Until its own icon comes, a file shows its type's, which the folder's read asked the shell for: the window asks
    // nothing as it draws the row (4.1). A type no step met before, in a folder beside the test folder.
    const std::wstring icons = dir + L"-icons";
    Item cursorFile;
    cursorFile.name = L"arrow.cur";
    auto askedBefore = std::make_shared<bool>(false);
    add(L"(a folder beside the test folder, with a cursor file in it)",
        [=, this] {
            CreateDirectoryW(icons.c_str(), nullptr);
            writeFile(joinPath(icons, cursorFile.name));
            *askedBefore = typeAsked(cursorFile);
            open(icons, Nav::New);
        },
        [=, this] { return at(icons) && listed(cursorFile.name); });
    add(L"a file with an icon of its own, drawn in the list, shows its type's icon from the folder's read: the window "
        L"asks Windows nothing (4.1)",
        [=, this] {
            LVITEMW item{};   // what the list asks for as it draws the row
            item.mask = LVIF_IMAGE;
            ListView_GetItem(list_.hwnd(), &item);
            selfTest_->note = L"icon " + std::to_wstring(item.iImage) + (*askedBefore ? L", type asked before" : L"");
        },
        [=, this] { return !*askedBefore && !typeAsked(cursorFile); });
    add(L"(back, and remove that folder)", [=, this] { open(dir, Nav::New); },
        [=, this] {
            if (exists(icons)) deleteTree(icons);
            return at(dir) && !exists(icons);
        });
    add(L"sorting by Type puts the Type column in order",
        [=, this] {
            makeShortcut(path(L"sub-link2.lnk"), path(L"sub"));   // a few different types
            writeFile(path(L"archive.zip"));
            writeFile(path(L"page.html"));
            refresh();
        },
        [=, this] {
            if (!idle() || list_.total() < 8) return false;
            list_.setSort(SortKey::Type, true);
            bool ordered = true;
            for (int row = 0; row + 1 < list_.count(); ++row) {
                const Item &a = list_.at(row), &b = list_.at(row + 1);
                if (a.isDir() == b.isDir() && StrCmpLogicalW(a.typeText().c_str(), b.typeText().c_str()) > 0)
                    ordered = false;
            }
            list_.setSort(SortKey::Name, true);
            return ordered;
        });
    // The read's worker sorts what it read, so a big folder's sort doesn't hold the window up (4.7).
    auto sorts = std::make_shared<int>(0);
    add(L"a folder's read comes back sorted: the window does not sort it again (4.7)",
        [=, this] {
            *sorts = list_.arrivalSorts();
            refresh();
        },
        [=, this] {
            selfTest_->note = std::to_wstring(list_.arrivalSorts() - *sorts) + L" sort(s) here";
            return idle() && list_.arrivalSorts() == *sorts;
        });
    add(L"...unless the sort changed while it was read: then it shows in the new order (4.7)",
        [=, this] {
            *sorts = list_.arrivalSorts();
            refresh();
            list_.setSort(SortKey::Name, false);
        },
        [=, this] {
            if (!idle()) return false;
            bool ordered = true;
            for (int row = 0; row + 1 < list_.count(); ++row) {
                const Item &a = list_.at(row), &b = list_.at(row + 1);
                if (a.isDir() == b.isDir() && StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0) ordered = false;
            }
            int sortedHere = list_.arrivalSorts() - *sorts;
            selfTest_->note = std::to_wstring(sortedHere) + L" sort(s) here";
            list_.setSort(SortKey::Name, true);
            return ordered && sortedHere == 1;
        });
    add(L"the Bookmarks folder is created and shown at the top of the tree", nullptr, [=, this] {
        return isDirectory(path(L"Bookmarks")) && nodeText(TreeView_GetRoot(tree_.hwnd())) == L"Bookmarks";
    });
    add(L"right-click menus can be built for This PC, a drive and a file", nullptr, [=, this] {
        return itemMenu(wnd_, L"") && itemMenu(wnd_, L"C:\\") && itemMenu(wnd_, path(L"file1.txt"));
    });
    // An item menu's own verbs, picked as the menu would pick them (no menu is shown). A shortcut's Open file location
    // shows the folder its target is in, here, where Windows would open an Explorer window (4.4).
    add(L"a shortcut's Open file location shows the target's folder here, with the target selected (not in Explorer)",
        [=, this] {
            writeFile(path(L"sub\\target.txt"));
            makeShortcut(path(L"far.lnk"), path(L"sub\\target.txt"));
            open(dir, Nav::New, ViewState::selecting(L"far.lnk"));
        },
        verbWhen(L"opencontaining", {L"far.lnk"}));
    auto targetShown = [=, this] {
        return at(path(L"sub")) && list_.selectedNames() == std::vector<std::wstring>{L"target.txt"};
    };
    add(L"(the target's folder is shown, with the target selected)", nullptr, targetShown);
    backHome(L"(back to the test folder)");
    add(L"the same on a bookmark's menu in the tree",
        [=, this] { nodeVerb(L"opencontaining", path(L"far.lnk"), true); }, targetShown);
    backHome(L"(back to the test folder)");
    add(L"(remove them)",
        [=, this] {
            DeleteFileW(path(L"far.lnk").c_str());
            DeleteFileW(path(L"sub\\target.txt").c_str());
            refresh();
        },
        [=, this] { return idle() && !listed(L"far.lnk"); });
    // This PC on the clipboard, put there again if another program took it: a shell item with no file path, as a
    // zip's or a phone's items are.
    auto pcOnClipboard = [=, this] {
        UINT items = RegisterClipboardFormatW(CFSTR_SHELLIDLIST);
        if (IsClipboardFormatAvailable(items) && !IsClipboardFormatAvailable(CF_HDROP)) return;
        if (Com<IDataObject> pc = dataObject(wnd_, L"")) OleSetClipboard(pc.get());
    };
    add(L"Paste on empty space is offered for items without a file path, as copied from a zip or a phone",
        pcOnClipboard, [=, this] { pcOnClipboard(); return canPaste(); });
    add(L"a tab made on a file, as qoqdir <file> makes one, shows the file's folder with the file selected",
        [=, this] { newTab(path(L"file1.txt"), true); },
        [=, this] {
            return tabs_.size() == 2 && at(dir) && list_.selectedNames() == std::vector<std::wstring>{L"file1.txt"} &&
                   windowText(address_) == locationText(dir) && windowText(wnd_) == displayName(dir);
        });
    add(L"(close it)", [=, this] { closeTab(active_); }, oneTabHome);
    // In a folder of its own: late notices of the test folder's earlier changes read that one again.
    auto fileReads = std::make_shared<UINT>(0);
    add(L"a tab made on a file takes one read: the one that finds the file reads its folder too (5.10)",
        [=, this] {
            writeFile(path(L"sub\\one read.txt"));
            *fileReads = generation_;
            newTab(path(L"sub\\one read.txt"), true);
        },
        [=, this] {
            selfTest_->note = std::to_wstring(generation_ - *fileReads) + L" read(s)";
            return tabs_.size() == 2 && at(path(L"sub")) && generation_ == *fileReads + 1;
        });
    add(L"(close that one, and remove the file)",
        [=, this] {
            closeTab(active_);
            DeleteFileW(path(L"sub\\one read.txt").c_str());
        },
        oneTabHome);
    add(L"a tab made on a file whose read a failed move overtakes still shows the file's folder (4.2)",
        [=, this] {
            newTab(path(L"file1.txt"), true);
            open(path(L"no such folder"), Nav::New);
        },
        [=, this] {
            return tabs_.size() == 2 && idle() && list_.shows(dir) && !tab().unavailable &&
                   list_.selectedNames() == std::vector<std::wstring>{L"file1.txt"} && statusHas(L"no such folder");
        });
    add(L"(close that one too)", [=, this] { closeTab(active_); }, oneTabHome);
    // A file dragged over the tab right of the current one, entering and moving on it: what the tab let it do, and how
    // long the window was busy with it. Both steps that use it want it refused, at once.
    auto dragOverNextTab = [=, this] {
        POINTL cursor = tabPoint(active_ + 1);
        Com<IDataObject> data = dataObject(wnd_, path(L"file1.txt"));
        dragEffect = DROPEFFECT_COPY;   // what fails the step, should there be no drag to make
        keyMs = 1e9;
        if (!data) return noData();
        t0 = nowMs();
        tabDrop_->DragEnter(data.get(), MK_LBUTTON, cursor, &dragEffect);
        DWORD over = DROPEFFECT_COPY;
        tabDrop_->DragOver(MK_LBUTTON, cursor, &over);
        dragEffect |= over;   // refused as the drag enters, and as it moves
        tabDrop_->DragLeave();
        keyMs = nowMs() - t0;
        selfTest_->note = L"took " + std::to_wstring(int(keyMs)) + L" ms";
    };
    auto refusedAtOnce = [] { return dragEffect == DROPEFFECT_NONE && keyMs < 100; };
    // A tab whose folder was shown, on a server that stopped answering since: its drop target, asked for on the window
    // thread, would hold the window for Windows' timeout. A worker asks the server first, and the tab waits (4.1).
    add(L"(a tab on a share whose server stopped answering after its folder was shown)",
        [=, this] {
            newTab(L"\\\\192.0.2.4\\share", false);
            tabs_[size_t(active_) + 1].unavailable = false;
        },
        [=, this] { return tabs_.size() == 2; });
    add(L"a drag over a tab whose server stopped answering is refused at once, not waited for (4.1)", dragOverNextTab,
        refusedAtOnce);
    auto waited = std::make_shared<std::wstring>();
    add(L"...and it takes a drop once a worker has found its server answering, in that drag only (4.1)",
        [=, this] {
            POINTL cursor = tabPoint(active_ + 1);
            POINT pt{cursor.x, cursor.y};
            const std::wstring share = tabs_[size_t(active_) + 1].path;
            auto goesIn = [&] { return tabDropTarget(&pt) == share ? L"taken" : L"refused"; };
            std::wstring seen = goesIn();   // a worker asks the server
            onReached(share, true);         // as when the server answers
            seen += std::wstring(L", ") + goesIn();
            tabDropTarget(nullptr);         // the drag ends
            onReached(share, true);         // an answer after it is no answer for the next drag
            seen += std::wstring(L", ") + goesIn();
            tabDropTarget(nullptr);
            *waited = selfTest_->note = seen;
        },
        [=] { return *waited == L"refused, taken, refused"; });
    add(L"(close that one)", [=, this] { closeTab(active_ + 1); }, oneTabHome);
    add(L"a drag over a tab whose folder was never shown is refused at once (nobody has checked that folder)",
        [=, this] {
            newTab(path(L"made"), false);   // a second tab, right of the current one, as from --tab= or a middle-click
            dragOverNextTab();
        },
        refusedAtOnce);
    add(L"(show that tab once)", [=, this] { switchTab(active_ + 1); }, [=, this] { return at(path(L"made")); });
    add(L"(and come back)", [=, this] { switchTab(active_ - 1); }, [=, this] { return at(dir); });
    add(L"dropping a file on a tab puts it in that tab's folder; while the file is over it, that tab shows as the "
        L"current one, and afterwards the real one does again",
        [=, this] {
            POINTL cursor = tabPoint(active_ + 1);
            Com<IDataObject> data = dataObject(wnd_, path(L"file1.txt"));   // what a drag carries
            if (!data) return noData();
            DWORD effect = DROPEFFECT_COPY;
            tabDrop_->DragEnter(data.get(), MK_LBUTTON, cursor, &effect);
            effect = DROPEFFECT_COPY;
            tabDrop_->DragOver(MK_LBUTTON, cursor, &effect);
            selfTest_->note = TabCtrl_GetCurSel(tabBar_) == active_ + 1 ? L"shown while over it" : L"not shown while over it";
            effect = DROPEFFECT_COPY;
            tabDrop_->Drop(data.get(), MK_LBUTTON, cursor, &effect);
        },
        [=, this] {
            return exists(path(L"made\\file1.txt")) && dropTab_ == -1 && selfTest_->note == L"shown while over it" &&
                   TabCtrl_GetCurSel(tabBar_) == active_;
        },
        10000);
    // Ctrl says copy, so a drop that could move the file asks nothing: it copies at once (5.8). Without a key, the same
    // drop would ask with Windows' menu, which only a person can answer: that is checked by hand.
    add(L"a drop with Ctrl held copies at once, without asking, though the file could be moved (5.8)",
        [=, this] {
            writeFile(path(L"held.txt"));
            POINTL cursor = tabPoint(active_ + 1);
            Com<IDataObject> data = dataObject(wnd_, path(L"held.txt"));
            if (!data) return noData();
            DWORD any = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, effect = any;
            tabDrop_->DragEnter(data.get(), MK_LBUTTON | MK_CONTROL, cursor, &effect);
            effect = any;
            tabDrop_->DragOver(MK_LBUTTON | MK_CONTROL, cursor, &effect);
            effect = any;
            tabDrop_->Drop(data.get(), MK_LBUTTON | MK_CONTROL, cursor, &effect);
        },
        [=, this] {
            if (!exists(path(L"made\\held.txt")) || !exists(path(L"held.txt"))) return false;   // copied, not moved
            DeleteFileW(path(L"made\\held.txt").c_str());
            DeleteFileW(path(L"held.txt").c_str());
            return true;
        },
        10000);
    // A folder in the list takes a drop too (5.8): copy only here, so nothing asks.
    add(L"dropping a file on a folder in the list puts it in that folder, whose row lights up while the file is over "
        L"it, and not afterwards (5.8)",
        [=, this] {
            writeFile(path(L"into.txt"));
            POINTL cursor = rowPoint(L"sub");
            Com<IDataObject> data = dataObject(wnd_, path(L"into.txt"));
            if (!data) return noData();
            DWORD effect = DROPEFFECT_COPY;
            listDrop_->DragEnter(data.get(), MK_LBUTTON, cursor, &effect);
            effect = DROPEFFECT_COPY;
            listDrop_->DragOver(MK_LBUTTON, cursor, &effect);
            selfTest_->note = rowLit(L"sub") ? L"lit while over it" : L"not lit while over it";
            effect = DROPEFFECT_COPY;
            listDrop_->Drop(data.get(), MK_LBUTTON, cursor, &effect);
        },
        [=, this] {
            bool landed = exists(path(L"sub\\into.txt")) && selfTest_->note == L"lit while over it" && !rowLit(L"sub");
            if (!landed) return false;
            DeleteFileW(path(L"sub\\into.txt").c_str());
            DeleteFileW(path(L"into.txt").c_str());
            return true;
        },
        10000);
    // What a drag carries is read from its data, so it doesn't matter where it started, this list or another window:
    // the folder it carries refuses, and so do a file's row and the tab, which mean the folder it is in; another
    // folder's row takes it. No drop: a plain drop that could move asks, and only a person answers (5.8).
    add(L"a drag that carries the folder sub, from this list or another window, takes another folder's row, but not "
        L"sub's own, nor a file's row or the tab of the folder sub is in (4.8)",
        [=, this] {
            Com<IDataObject> data = dataObject(wnd_, path(L"sub"));
            if (!data) return noData();
            DWORD any = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, effect = any;
            listDrop_->DragEnter(data.get(), MK_LBUTTON, rowPoint(L"sub"), &effect);
            std::wstring seen = effect == DROPEFFECT_NONE && !rowLit(L"sub") ? L"sub refused" : L"sub taken";
            effect = any;
            listDrop_->DragOver(MK_LBUTTON, rowPoint(L"made"), &effect);
            seen += effect != DROPEFFECT_NONE && rowLit(L"made") ? L", made taken" : L", made refused";
            effect = any;
            listDrop_->DragOver(MK_LBUTTON, rowPoint(L"file1.txt"), &effect);
            seen += effect == DROPEFFECT_NONE && !rowLit(L"made") ? L", file refused" : L", file taken";
            listDrop_->DragLeave();
            effect = any;
            tabDrop_->DragEnter(data.get(), MK_LBUTTON, tabPoint(active_), &effect);
            seen += effect == DROPEFFECT_NONE ? L", tab refused" : L", tab taken";
            tabDrop_->DragLeave();
            selfTest_->note = seen;
        },
        [=, this] {
            return selfTest_->note == L"sub refused, made taken, file refused, tab refused" && !rowLit(L"made");
        });
    add(L"the same drag from an older program, whose file list is in ANSI, is refused on sub's own row too (4.8)",
        [=, this] {
            Com<IDataObject> data = ansiDrag(path(L"sub"));
            if (!data) return noData();
            DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
            listDrop_->DragEnter(data.get(), MK_LBUTTON, rowPoint(L"sub"), &effect);
            selfTest_->note = effect == DROPEFFECT_NONE && !rowLit(L"sub") ? L"refused" : L"taken";
            listDrop_->DragLeave();
        },
        [=, this] { return selfTest_->note == L"refused"; });
    // A drag that can only make shortcuts moves and copies nothing: a shortcut may go anywhere, also into the folder its
    // file is in (4.8). No drop: Windows would make the shortcut.
    add(L"a drag that can only make shortcuts is let through, also over the folder its file is in (4.8)",
        [=, this] {
            Com<IDataObject> data = dataObject(wnd_, path(L"file1.txt"));
            if (!data) return noData();
            DWORD effect = DROPEFFECT_LINK;
            listDrop_->DragEnter(data.get(), MK_LBUTTON, rowPoint(L"file1.txt"), &effect);
            selfTest_->note = effect == DROPEFFECT_LINK ? L"taken" : L"refused";
            listDrop_->DragLeave();
        },
        [=, this] { return selfTest_->note == L"taken"; });
    // While a drop would ask, the drag's tip says so, with no icon, not Windows' "Move to" with its arrow. With Ctrl
    // held it is the folder's own, which it writes again as the drag moves. No drop here: it would ask (5.8).
    auto tipsRight = std::make_shared<bool>(false);
    add(L"while a drop on a folder would ask, the drag's tip says Copy or move to it, with no icon; with Ctrl held it "
        L"is Windows' own, and once the drag has left there is none (5.8)",
        [=, this] {
            Com<IDataObject> data = dataObject(wnd_, path(L"file1.txt"));
            if (!data) return noData();
            DWORD any = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, effect = any;
            listDrop_->DragEnter(data.get(), MK_LBUTTON, rowPoint(L"sub"), &effect);
            std::wstring asking = dragTip(data.get());
            effect = any;
            listDrop_->DragOver(MK_LBUTTON | MK_CONTROL, rowPoint(L"sub"), &effect);
            std::wstring held = dragTip(data.get());
            listDrop_->DragLeave();
            std::wstring left = dragTip(data.get());
            *tipsRight = asking == L"Copy or move to %1 [sub]" && held == L"(1) Copy to %1 [sub]" && left.empty();
            selfTest_->note = asking + L" / " + held + L" / " + left;
        },
        [=, this] { return *tipsRight; });
    // Windows' hit test takes most of the column header for the first row, or for one scrolled behind it: a drag over
    // the header goes to the folder shown, and no row lights up (5.8). No drop: it would ask.
    add(L"a drag over the list's column header goes to the folder shown, and no row lights up (5.8)",
        [=, this] {
            RECT r{};
            GetWindowRect(ListView_GetHeader(list_.hwnd()), &r);
            POINTL header{r.left + 20, (r.top + r.bottom) / 2};   // over the Name column's title
            // From elsewhere: nothing here refuses it.
            Com<IDataObject> data = dataObject(wnd_, path(L"made\\file1.txt"));
            if (!data) return noData();
            DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
            listDrop_->DragEnter(data.get(), MK_LBUTTON, header, &effect);
            selfTest_->note = dragTip(data.get()) + (rowLit(list_.at(0).name) ? L", the first row lit" : L"");
            listDrop_->DragLeave();
        },
        [=, this] { return selfTest_->note == L"Copy or move to %1 [" + displayName(dir) + L"]"; });
    // The shortcut still says folder, so only looking tells that its folder is gone. Its row is then like a file's.
    add(L"(a shortcut in the list to a folder that is then deleted)",
        [=, this] {
            CreateDirectoryW(path(L"vanished").c_str(), nullptr);
            makeShortcut(path(L"vanished.lnk"), path(L"vanished"));
            RemoveDirectoryW(path(L"vanished").c_str());
        },
        [=, this] { return listed(L"vanished.lnk") && !listed(L"vanished"); });
    add(L"a shortcut in the list whose folder is gone doesn't light up, and a drop on it goes to the folder "
        L"shown (5.8)",
        [=, this] {
            Com<IDataObject> data = dataObject(wnd_, path(L"made\\file1.txt"));
            if (!data) return noData();
            DWORD effect = DROPEFFECT_COPY;
            listDrop_->DragEnter(data.get(), MK_LBUTTON, rowPoint(L"vanished.lnk"), &effect);
            selfTest_->note = std::wstring(effect == DROPEFFECT_NONE ? L"refused" : L"taken") +
                              (rowLit(L"vanished.lnk") ? L", lit" : L", not lit");
            listDrop_->DragLeave();
        },
        [=, this] { return selfTest_->note == L"taken, not lit"; });
    // Read again, not left to the watch: the shortcut's save sent a shell notice, and Windows may not report the
    // delete so soon after (heardAgain).
    removeListed(L"(remove it)", L"vanished.lnk");
    add(L"(close the extra tab)", [=, this] { closeTab(active_ + 1); }, [=, this] { return idle() && tabs_.size() == 1; });
    add(L"middle-click on a folder opens it in a new background tab",
        [=, this] {
            for (int row = 0; row < list_.count(); ++row) {
                if (list_.at(row).name != L"sub") continue;
                RECT r{};
                ListView_GetItemRect(list_.hwnd(), row, &r, LVIR_LABEL);
                SendMessageW(list_.hwnd(), WM_MBUTTONUP, 0, MAKELPARAM((r.left + r.right) / 2, (r.top + r.bottom) / 2));
            }
        },
        [=, this] { return tabs_.size() == 2 && samePath(tabs_[size_t(active_) + 1].path, path(L"sub")) && at(dir); });
    add(L"(close that tab)", [=, this] { closeTab(active_ + 1); }, [=, this] { return idle() && tabs_.size() == 1; });
    // Below the last row is the list's empty space: a click there picks nothing, where one on a file's icon or past its
    // name, on its size, picks that file (5.4). The button's release waits in the queue as it goes down, so the list
    // takes it for a click. The box a drag draws follows the real mouse: checked by hand (7.6).
    add(L"a click below the last row picks nothing, one on an icon or on a size picks its file (5.4)",
        [=, this] {
            HWND lv = list_.hwnd();
            RECT icon{}, size{}, last{};
            ListView_GetItemRect(lv, 1, &icon, LVIR_ICON);
            ListView_GetSubItemRect(lv, 1, 3, LVIR_BOUNDS, &size);
            ListView_GetItemRect(lv, list_.count() - 1, &last, LVIR_BOUNDS);
            int row = (icon.top + icon.bottom) / 2, below = last.bottom + (last.bottom - last.top) / 2;
            auto click = [lv](int x, int y) {
                PostMessageW(lv, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
                SendMessageW(lv, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
                std::wstring picked;
                for (int i = -1; (i = ListView_GetNextItem(lv, i, LVNI_SELECTED)) >= 0;) picked += L" " + std::to_wstring(i);
                return picked.empty() ? std::wstring(L" none") : picked;
            };
            ListView_SetItemState(lv, 0, LVIS_SELECTED, LVIS_SELECTED);
            selfTest_->note = L"below" + click(size.left + 4, below) + L", size" + click(size.left + 4, row);
            selfTest_->note += L", below" + click(icon.left + 4, below) + L", icon" + click(icon.left + 4, row);
        },
        [=, this] { return list_.count() > 1 && selfTest_->note == L"below none, size 1, below none, icon 1"; });
    // Drawn into a bitmap, the column header's "Name" starts a few pixels right of where the icons do, and "Type" as
    // far right of where its column does (5.4): the first pixel well darker than the header's background is where a
    // header's text starts, whatever its colour and smoothing. The lines under the header and between its columns are
    // lighter.
    add(L"the column header's \"Name\" starts over the icons, and \"Type\" over its column (5.4)", nullptr,
        [=, this] {
            HWND lv = list_.hwnd(), header = ListView_GetHeader(lv);
            RECT icon{}, type{};
            ListView_GetItemRect(lv, 0, &icon, LVIR_ICON);
            Header_GetItemRect(header, 2, &type);
            Canvas c(header);
            c.print();
            auto textAt = [&](int from) {
                for (int x = from; x < c.rc.right; ++x)
                    for (int y = 0; y < c.rc.bottom; ++y)
                        if (COLORREF p = c.at(x, y); GetRValue(p) + GetGValue(p) + GetBValue(p) < 600) return x;
                return -1;
            };
            int name = textAt(0) - icon.left, typeText = textAt(type.left) - type.left;
            selfTest_->note = L"Name " + std::to_wstring(name) + L" px right of the icons, Type " +
                              std::to_wstring(typeText) + L" px right of its column";
            int most = scale(8, dpi_);
            return list_.count() > 0 && name >= 0 && name <= most && typeText >= 0 && typeText <= most;
        });
    // So do Open in new window and Open on a folder's menu: here, not in Explorer (4.4). Picked as the menu would pick
    // them (the self-test opens no menu).
    add(L"Open in new window on a folder's menu opens it in a background tab, and Open opens it here (4.4)",
        [=, this] {
            focusRow(L"sub");
            size_t before = tabs_.size();
            bool opened = itemVerb(L"opennewwindow", menuItems()) && tabs_.size() == before + 1 &&
                          samePath(tabs_.back().path, path(L"sub"));
            selfTest_->note = opened ? L"" : L"no background tab";
            itemVerb(L"open", menuItems());
        },
        [=, this] { return selfTest_->note.empty() && at(path(L"sub")); });
    add(L"(back, and close that tab)",
        [=, this] {
            open(dir, Nav::New);
            if (tabs_.size() > 1) closeTab(int(tabs_.size()) - 1);
        },
        [=, this] { return at(dir) && tabs_.size() == 1; });
    // Windows shows its Open in new tab only in Explorer's own window: a folder's menu has Qoqdir's, as Ctrl+Enter
    // (5.7). A file's menu has none.
    add(L"a folder's menu has Open in new tab, which opens it in a background tab; a file's has none (5.7)",
        [=, this] {
            auto newTabItem = [](const std::vector<OwnItem>& own) {
                return std::find_if(own.begin(), own.end(), [](const OwnItem& o) {
                    return std::wstring_view(o.text).starts_with(L"Open in new tab");
                });
            };
            focusRow(L"file1.txt");
            std::vector<OwnItem> own = itemOwnItems(menuItems(), list_.selectedItems());
            selfTest_->note = newTabItem(own) != own.end() ? L"a file's menu has it" : L"";
            focusRow(L"sub");
            own = itemOwnItems(menuItems(), list_.selectedItems());
            auto item = newTabItem(own);
            if (item == own.end()) {
                selfTest_->note += L" a folder's has none";
                return;
            }
            size_t before = tabs_.size();
            item->act();
            if (tabs_.size() != before + 1 || !samePath(tabs_.back().path, path(L"sub")))
                selfTest_->note += L" no background tab";
        },
        [=, this] { return selfTest_->note.empty() && at(dir); });
    add(L"(close that tab)", [=, this] { if (tabs_.size() > 1) closeTab(int(tabs_.size()) - 1); },
        [=, this] { return at(dir) && tabs_.size() == 1; });
    add(L"middle-click in the tree opens a new background tab",
        [=, this] {
            RECT r{};
            TreeView_GetItemRect(tree_.hwnd(), TreeView_GetNextSibling(tree_.hwnd(), TreeView_GetRoot(tree_.hwnd())), &r, TRUE);   // Desktop (after Bookmarks)
            SendMessageW(tree_.hwnd(), WM_MBUTTONUP, 0, MAKELPARAM((r.left + r.right) / 2, (r.top + r.bottom) / 2));
        },
        [=, this] {
            return tabs_.size() == 2 && samePath(tabs_[size_t(active_) + 1].path, knownFolder(FOLDERID_Desktop)) && at(dir);
        });
    add(L"(close that tab too)", [=, this] { closeTab(active_ + 1); }, [=, this] { return idle() && tabs_.size() == 1; });
    add(L"the tree lists the drives under This PC", nullptr,
        [=, this] { return tree_.lastRoot() && TreeView_GetChild(tree_.hwnd(), tree_.lastRoot()) != nullptr; });
    add(L"root tree nodes have an expand arrow", nullptr, [=, this] {
        // The arrow sits in the indent left of the icon; TVS_HASBUTTONS gives roots one only with TVS_LINESATROOT.
        RECT r{};
        TreeView_GetItemRect(tree_.hwnd(), TreeView_GetRoot(tree_.hwnd()), &r, FALSE);   // the whole Bookmarks row
        TVHITTESTINFO hit{};
        hit.pt = {r.left + int(TreeView_GetIndent(tree_.hwnd())) / 2, (r.top + r.bottom) / 2};
        TreeView_HitTest(tree_.hwnd(), &hit);
        return (hit.flags & TVHT_ONITEMBUTTON) != 0;
    });
    add(L"expanding a tree folder lists its subfolders",
        [=, this] { TreeView_Expand(tree_.hwnd(), TreeView_GetNextSibling(tree_.hwnd(), TreeView_GetRoot(tree_.hwnd())), TVE_EXPAND); },   // Desktop (after Bookmarks)
        [=, this] {
            int expected = 0;
            for (const Item& it : listFolder(knownFolder(FOLDERID_Desktop), false).items) expected += it.isDir();
            HTREEITEM root = TreeView_GetNextSibling(tree_.hwnd(), TreeView_GetRoot(tree_.hwnd()));   // Desktop
            int shown = 0;
            for (HTREEITEM c = TreeView_GetChild(tree_.hwnd(), root); c; c = TreeView_GetNextSibling(tree_.hwnd(), c)) ++shown;
            // Done when the subfolders are shown, or the node knows it has none.
            return expected > 0 ? shown == expected : treeItem(root, TVIF_CHILDREN).cChildren == 0;
        });
    auto nodeTexts = [this, nodeText](HTREEITEM first) {   // the texts of a node and its next siblings, comma-separated
        std::wstring texts;
        for (HTREEITEM c = first; c; c = TreeView_GetNextSibling(tree_.hwnd(), c))
            texts += (texts.empty() ? L"" : L",") + nodeText(c);
        return texts;
    };
    auto one = [this] { return TreeView_GetChild(tree_.hwnd(), TreeView_GetRoot(tree_.hwnd())); };   // the first bookmark
    auto bookmarkNodes = [=, this] {   // the texts under Bookmarks, the tree's first root
        return nodeTexts(one());
    };
    auto rootTexts = [=, this] { return nodeTexts(TreeView_GetRoot(tree_.hwnd())); };
    auto twoRoots = std::make_shared<bool>(false);
    add(L"the user folders arrive from a worker, between Bookmarks and This PC",
        [=, this] {
            tree_.fill();   // as at startup and on a drive change
            // Nothing asks Windows about the user folders here (4.1): they arrive by message, later.
            *twoRoots = rootTexts() == L"Bookmarks,This PC";
        },
        [=, this] {
            SHFILEINFOW sfi = fileInfo(knownFolder(FOLDERID_Desktop), 0, SHGFI_DISPLAYNAME).value_or(SHFILEINFOW{});
            std::wstring roots = rootTexts();
            return *twoRoots && roots.starts_with(L"Bookmarks," + std::wstring(sfi.szDisplayName) + L",") &&
                   roots.ends_with(L",This PC");
        });
    add(L"a drive change during the first read of the drives still lists them under This PC",
        [=, this] {
            tree_.fill();   // This PC's read starts
            volumeChange(DBT_DEVICEARRIVAL);   // before it lands
        },
        [=, this] {
            HWND tv = tree_.hwnd();
            return TreeView_GetChild(tv, tree_.lastRoot()) && expanded(tree_.lastRoot());
        });
    auto arrow = std::make_shared<bool>(false);
    add(L"an empty Bookmarks node keeps its arrow, and F5 lists a bookmark added later",
        [=, this] {
            *arrow = treeItem(TreeView_GetRoot(tree_.hwnd()), TVIF_CHILDREN).cChildren == 1;   // the startup read found Bookmarks empty
            CreateDirectoryW(path(L"Bookmarks\\one").c_str(), nullptr);
            selfTestKey(VK_F5);
        },
        [=] { return *arrow && bookmarkNodes() == L"one"; });
    add(L"Bookmarks shows its folders and shortcuts in the tree, open from the start",
        [=, this] {
            CreateDirectoryW(path(L"Bookmarks\\one").c_str(), nullptr);
            makeShortcut(path(L"Bookmarks\\sub.lnk"), path(L"sub"));
            tree_.fill();   // as at startup
        },
        [=, this] {
            if (bookmarkNodes() != L"one,sub") return false;
            // The shortcut's own icon arrives after its node (it may wait on the target).
            SHFILEINFOW own = fileInfo(path(L"Bookmarks\\sub.lnk"), 0, SHGFI_SYSICONINDEX | SHGFI_SMALLICON).value_or(SHFILEINFOW{});
            HTREEITEM sub = TreeView_GetNextSibling(tree_.hwnd(), one());
            return treeItem(sub, TVIF_IMAGE).iImage == own.iIcon;
        });
    add(L"choosing a bookmark shortcut in the tree opens its folder",
        [=, this] {
            TreeView_SelectItem(tree_.hwnd(), one());
            SendMessageW(tree_.hwnd(), WM_KEYDOWN, VK_DOWN, 0);   // to "sub", as the user would
        },
        [=, this] { return at(path(L"sub")); });
    // A shortcut may say "folder" and lead to a file: one Qoqdir wrote for a tab that was a file, a stale one, one put
    // there. Moved onto with the keyboard it opens as a folder or not at all, never through Windows (5.6).
    auto nodesBefore = std::make_shared<std::wstring>();
    auto keyedOrigin = std::make_shared<std::wstring>(L"-");
    const std::wstring stale = dir + L"-stale\\was a folder";   // beside the test folder: its own lists stay as they are
    add(L"(a bookmark to a folder that has become a file since: the shortcut still says \"folder\")",
        [=, this] {
            *nodesBefore = bookmarkNodes();
            CreateDirectoryW(parentPath(stale).c_str(), nullptr);
            CreateDirectoryW(stale.c_str(), nullptr);
            bookmarkFolder(path(L"Bookmarks"), stale);
            RemoveDirectoryW(stale.c_str());
            writeFile(stale);
            tree_.refreshFolder(tree_.bookmarks());
        },
        // And the shortcut can be read: a shortcut just made can be open in another program for a moment (the shell, a
        // virus scanner), and a move onto one that can't be read starts nothing, which the next step would take for
        // what it checks.
        [=, this] {
            std::optional<ShortcutTarget> target = shortcutTarget(path(L"Bookmarks\\was a folder.lnk"));
            return bookmarkNodes().find(L"was a folder") != std::wstring::npos && target && target->folder;
        });
    add(L"arrowing onto a bookmark that says folder but leads to a file starts nothing (5.6)",
        [=, this] {
            HTREEITEM node = one();
            while (node && nodeText(node) != L"was a folder") node = TreeView_GetNextSibling(tree_.hwnd(), node);
            HTREEITEM from = TreeView_GetPrevSibling(tree_.hwnd(), node);
            TreeView_SelectItem(tree_.hwnd(), from ? from : TreeView_GetParent(tree_.hwnd(), node));   // opens nothing
            UINT before = pending_.generation;
            SendMessageW(tree_.hwnd(), WM_KEYDOWN, VK_DOWN, 0);   // onto it, as the user would: it says "folder", so a
                                                                  // read of it starts, and must not lead to Windows
            *keyedOrigin = TreeView_GetSelection(tree_.hwnd()) != node ? L"not reached"
                           : pending_.generation == before           ? L"nothing started"
                                                                     : pending_.origin.shortcut;
            open(dir, Nav::New);   // the newest request wins: what that started is dropped
        },
        [=, this] {
            selfTest_->note = *keyedOrigin;
            return at(dir) && keyedOrigin->empty();
        });
    add(L"(that bookmark and its file removed)",
        [=, this] {
            DeleteFileW(path(L"Bookmarks\\was a folder.lnk").c_str());
            DeleteFileW(stale.c_str());
            RemoveDirectoryW(parentPath(stale).c_str());
            tree_.refreshFolder(tree_.bookmarks());
        },
        [=, this] { return bookmarkNodes() == *nodesBefore && !exists(parentPath(stale)); });
    add(L"Rename on a tree folder's menu opens the rename box for it in the list",
        [=, this] { renameNode(path(L"sub")); },
        [=, this] { return at(dir) && list_.renaming() && list_.focusedName() == L"sub"; });
    auto noticesThen = std::make_shared<int>(0);
    add(L"a folder made in Bookmarks shows up in the tree by itself (5.5)",
        [=, this] {
            cancelRename();   // the box from the step before
            *noticesThen = bookmarkNotices_;
            CreateDirectoryW(path(L"Bookmarks\\two").c_str(), nullptr);
        },
        [=, this] {   // for a run where it doesn't come in time: what the tree shows, and where the change got to
            std::wstring nodes = bookmarkNodes();
            selfTest_->note = nodes + L"; " + std::to_wstring(bookmarkNotices_ - *noticesThen) + L" notice(s)" +
                              (tree_.readingBookmarks() ? L", a read of Bookmarks out" : L"");
            return nodes == L"one,two,sub";
        }, kNoticeMs);
    add(L"collapsing a node while a child is being read drops the late result",
        [=, this] {
            CreateDirectoryW(path(L"Bookmarks\\one\\deep").c_str(), nullptr);
            HWND tv = tree_.hwnd();
            TreeView_Expand(tv, one(), TVE_EXPAND);   // its read starts
            TreeView_SelectItem(tv, TreeView_GetRoot(tv));
            SendMessageW(tv, WM_KEYDOWN, VK_LEFT, 0);    // collapse Bookmarks: deletes "one" before its read lands
            SendMessageW(tv, WM_KEYDOWN, VK_RIGHT, 0);   // and read it fresh
        },
        [=, this] {
            // Both reads landed: no late "deep" under Bookmarks, and every node the tree counts is reachable.
            HWND tv = tree_.hwnd();
            if (GetTickCount64() - selfTest_->startTick < 400 || bookmarkNodes() != L"one,two,sub") return false;
            for (HTREEITEM c = one(); c; c = TreeView_GetNextSibling(tv, c))
                if (TreeView_GetChild(tv, c)) return false;
            std::function<UINT(HTREEITEM)> count = [&](HTREEITEM n) {
                UINT k = 0;
                for (; n; n = TreeView_GetNextSibling(tv, n)) k += 1 + count(TreeView_GetChild(tv, n));
                return k;
            };
            return count(TreeView_GetRoot(tv)) == TreeView_GetCount(tv);
        });
    add(L"(expand a bookmark folder in the tree)",
        [=, this] {
            TreeView_Expand(tree_.hwnd(), one(), TVE_EXPAND);
        },
        [=, this] { return TreeView_GetChild(tree_.hwnd(), one()) != nullptr; });   // "deep" is shown
    add(L"collapsing a folder while F5 reads it again leaves it collapsed, with its arrow (5.5)",
        [=, this] {
            TreeView_SelectItem(tree_.hwnd(), one());   // open, with "deep"
            selfTestKey(VK_F5);                                        // reads every open node again, "one" among them
            SendMessageW(tree_.hwnd(), WM_KEYDOWN, VK_LEFT, 0);       // collapsed before that read lands
        },
        [=, this] {
            HWND tv = tree_.hwnd();
            if (GetTickCount64() - selfTest_->startTick < 400 || !at(dir) || !one()) return false;
            return !expanded(one()) && !TreeView_GetChild(tv, one()) && treeItem(one(), TVIF_CHILDREN).cChildren == 1 &&
                   bookmarkNodes() == L"one,two,sub";
        });
    add(L"(expand it again)",
        [=, this] {   // as the user would: TVM_EXPAND tells nothing about a node expanded before
            TreeView_SelectItem(tree_.hwnd(), one());
            SendMessageW(tree_.hwnd(), WM_KEYDOWN, VK_RIGHT, 0);
        },
        [=, this] { return TreeView_GetChild(tree_.hwnd(), one()) != nullptr; });
    auto drivesRead = std::make_shared<unsigned>(0);   // the tree's reads before (This PC's starts with the notice)
    add(L"a drive coming or going re-reads This PC and leaves the rest of the tree as it was (4.5)",
        [=, this] {
            *drivesRead = tree_.reads_;
            volumeChange(DBT_DEVICEARRIVAL);
        },
        [=, this] {
            HWND tv = tree_.hwnd();
            return tree_.reads_ > *drivesRead && bookmarkNodes() == L"one,two,sub" && one() &&
                   TreeView_GetChild(tv, one()) && expanded(one()) && TreeView_GetChild(tv, tree_.lastRoot());
        });
    // Made where no watch sees them (Bookmarks' watch takes only its own children, and the list shows another folder):
    // only the read when the node opens again can show them, and never the hidden one (5.5).
    add(L"collapsing and expanding a tree folder shows its new subfolders, and not its hidden ones",
        [=, this] {
            CreateDirectoryW(path(L"Bookmarks\\one\\fresh").c_str(), nullptr);
            CreateDirectoryW(path(L"Bookmarks\\one\\hidden").c_str(), nullptr);
            SetFileAttributesW(path(L"Bookmarks\\one\\hidden").c_str(),
                               GetFileAttributesW(path(L"Bookmarks\\one\\hidden").c_str()) | FILE_ATTRIBUTE_HIDDEN);
            TreeView_SelectItem(tree_.hwnd(), one());
            SendMessageW(tree_.hwnd(), WM_KEYDOWN, VK_LEFT, 0);    // collapse, as the user would
            SendMessageW(tree_.hwnd(), WM_KEYDOWN, VK_RIGHT, 0);   // and expand again
        },
        [=, this] { return nodeTexts(TreeView_GetChild(tree_.hwnd(), one())) == L"deep,fresh"; });
    add(L"(remove them, and read the folder again)",
        [=, this] {
            RemoveDirectoryW(path(L"Bookmarks\\one\\fresh").c_str());
            RemoveDirectoryW(path(L"Bookmarks\\one\\hidden").c_str());
            TreeView_SelectItem(tree_.hwnd(), one());
            SendMessageW(tree_.hwnd(), WM_KEYDOWN, VK_LEFT, 0);
            SendMessageW(tree_.hwnd(), WM_KEYDOWN, VK_RIGHT, 0);
        },
        [=, this] { return nodeTexts(TreeView_GetChild(tree_.hwnd(), one())) == L"deep"; });
    // A change that comes while a node is being read: that read may have listed the folder before it, so one more
    // follows (5.5). Made where no watch sees it, only that second read can show it.
    auto readIn = std::make_shared<bool>(false);   // the first read listed the folder before the change
    add(L"a change to a tree folder while it is being read shows once that read is in (5.5)",
        [=, this] {
            tree_.refreshFolder(path(L"Bookmarks\\one"));   // a read of "one" goes out...
            MSG m;
            ULONGLONG start = GetTickCount64();   // ...and lists the folder: its result waits in the queue
            while (!(*readIn = PeekMessageW(&m, wnd_, tree_.batchMessage(), tree_.batchMessage(), PM_NOREMOVE)) &&
                   GetTickCount64() - start < 2000)
                Sleep(5);
            if (!*readIn) selfTest_->note = L"that read was not in after 2 s: nothing to test";
            CreateDirectoryW(path(L"Bookmarks\\one\\fresh").c_str(), nullptr);
            tree_.refreshFolder(path(L"Bookmarks\\one"));   // the change, as a watch tells it, while that read is out
        },
        [=, this] { return *readIn && nodeTexts(TreeView_GetChild(tree_.hwnd(), one())) == L"deep,fresh"; });
    add(L"(remove it)",
        [=, this] {
            RemoveDirectoryW(path(L"Bookmarks\\one\\fresh").c_str());
            tree_.refreshFolder(path(L"Bookmarks\\one"));
        },
        [=, this] { return nodeTexts(TreeView_GetChild(tree_.hwnd(), one())) == L"deep"; });
    add(L"F5 reads the folders open in the tree again: one that is the same stays as it is (\"one\" stays open), one "
        L"that changed shows its new subfolder (5.5)",
        [=, this] {
            CreateDirectoryW(path(L"Bookmarks\\one\\new").c_str(), nullptr);
            selfTestKey(VK_F5);
        },
        [=, this] {
            return bookmarkNodes() == L"one,two,sub" && nodeTexts(TreeView_GetChild(tree_.hwnd(), one())) == L"deep,new" &&
                   expanded(one());
        });
    add(L"(the status bar says Refreshed)", nullptr, [=, this] { return statusMessage() == L"Refreshed"; });
    auto newNode = [=, this] { return TreeView_GetNextSibling(tree_.hwnd(), TreeView_GetChild(tree_.hwnd(), one())); };
    add(L"(open the folder new in the tree: it has no subfolders, so its arrow goes)",
        [=, this] { TreeView_Expand(tree_.hwnd(), newNode(), TVE_EXPAND); },
        [=, this] { return treeItem(newNode(), TVIF_CHILDREN).cChildren == 0; });
    add(L"the Refresh button does the same, and reads again a folder known to have no subfolders: it shows the one "
        L"made since",
        [=, this] {
            CreateDirectoryW(path(L"Bookmarks\\one\\new\\inside").c_str(), nullptr);
            SendMessageW(refresh_, BM_CLICK, 0, 0);
        },
        [=, this] {   // with its arrow back: without it Windows won't open or close the folder
            return nodeTexts(TreeView_GetChild(tree_.hwnd(), newNode())) == L"inside" &&
                   treeItem(newNode(), TVIF_CHILDREN).cChildren == 1 && expanded(newNode());
        });
    add(L"(open Bookmarks\\one in the list)", [=, this] { open(path(L"Bookmarks\\one"), Nav::New); },
        [=, this] { return at(path(L"Bookmarks\\one")); });
    auto laterReads = std::make_shared<int>(0);
    add(L"a subfolder made in the folder shown shows up in the tree by itself: its open node is read again (5.5)",
        [=, this] {
            *laterReads = loadsDone_;
            CreateDirectoryW(path(L"Bookmarks\\one\\later").c_str(), nullptr);
        },
        [=, this] {   // for a run where it doesn't come in time: whether the list's watch heard of it
            std::wstring nodes = nodeTexts(TreeView_GetChild(tree_.hwnd(), one()));
            selfTest_->note = L"tree: " + nodes + L"; " + std::to_wstring(loadsDone_ - *laterReads) +
                              L" read(s) of the folder since" + (listed(L"later") ? L", it listed" : L"");
            return nodes == L"deep,later,new";
        }, kNoticeMs);
    add(L"a shortcut made in the folder shown shows up in the tree by itself too, after the subfolders, with its own icon "
        L"and no arrow (5.6)",
        [=, this] { makeShortcut(path(L"Bookmarks\\one\\sub.lnk"), path(L"sub")); },
        [=, this] {
            if (nodeTexts(TreeView_GetChild(tree_.hwnd(), one())) != L"deep,later,new,sub") return false;
            SHFILEINFOW own = fileInfo(path(L"Bookmarks\\one\\sub.lnk"), 0, SHGFI_SYSICONINDEX | SHGFI_SMALLICON).value_or(SHFILEINFOW{});
            HTREEITEM sub = TreeView_GetChild(tree_.hwnd(), one());   // the last child
            while (HTREEITEM after = TreeView_GetNextSibling(tree_.hwnd(), sub)) sub = after;
            TVITEMW item = treeItem(sub, TVIF_IMAGE | TVIF_CHILDREN);
            return item.iImage == own.iIcon && !item.cChildren;
        }, kNoticeMs);
    backHome(L"(back to the test folder)");
    add(L"a folder deleted while the list shows another leaves the tree once its parent is read again, as it is when a "
        L"node's own menu closes",
        [=, this] {
            RemoveDirectoryW(path(L"Bookmarks\\one\\later").c_str());
            tree_.refreshFolder(path(L"Bookmarks\\one"));
        },
        [=, this] { return nodeTexts(TreeView_GetChild(tree_.hwnd(), one())) == L"deep,new,sub"; });
    auto nodePoint = [this](HTREEITEM node) {   // the middle of a tree node, in screen coordinates
        RECT r{};
        TreeView_GetItemRect(tree_.hwnd(), node, &r, TRUE);
        POINT pt{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        ClientToScreen(tree_.hwnd(), &pt);
        return POINTL{pt.x, pt.y};
    };
    auto two = [=, this] { return TreeView_GetNextSibling(tree_.hwnd(), one()); };   // Bookmarks' folder "two", closed
    auto dragged = std::make_shared<Com<IDataObject>>();
    add(L"This PC in the tree takes no drop",
        [=, this] {
            HTREEITEM pc = tree_.lastRoot();
            Com<IDataObject> data = dataObject(wnd_, path(L"file1.txt"));
            dragEffect = DROPEFFECT_COPY;   // what fails the step, should there be no drag to make
            if (!data) return noData();
            treeDrop_->DragEnter(data.get(), MK_LBUTTON, nodePoint(pc), &dragEffect);
            treeDrop_->DragLeave();
        },
        [=, this] {
            return dragEffect == DROPEFFECT_NONE && !TreeView_GetDropHilight(tree_.hwnd()) &&
                   statusMessage() == L"Only a folder takes a drop";
        });
    add(L"...and that goes from the status bar when the drag moves on to a folder that takes it (5.5)",
        [=, this] {
            Com<IDataObject> data = dataObject(wnd_, path(L"file1.txt"));
            if (!data) return noData();
            DWORD effect = DROPEFFECT_COPY;
            treeDrop_->DragEnter(data.get(), MK_LBUTTON, nodePoint(tree_.lastRoot()), &effect);
            effect = DROPEFFECT_COPY;
            treeDrop_->DragOver(MK_LBUTTON, nodePoint(two()), &effect);
            selfTest_->note = L"status: " + statusMessage();
            treeDrop_->DragLeave();
        },
        [=, this] { return selfTest_->note == L"status: "; });
    // Released over This PC, the drop is refused and the why stays to say so (the step before last). Moved on to the
    // list, or a tab, the drag is over the tree no more: the why goes, or it would stay after a drop there.
    add(L"...and when the drag moves on from the tree to the list (5.5)",
        [=, this] {
            Com<IDataObject> data = dataObject(wnd_, path(L"file1.txt"));
            if (!data) return noData();
            DWORD effect = DROPEFFECT_COPY;
            treeDrop_->DragEnter(data.get(), MK_LBUTTON, nodePoint(tree_.lastRoot()), &effect);
            treeDrop_->DragLeave();
            std::wstring said = statusMessage();
            effect = DROPEFFECT_COPY;
            listDrop_->DragEnter(data.get(), MK_LBUTTON, rowPoint(L"sub"), &effect);
            selfTest_->note = said + L" -> " + statusMessage();
            listDrop_->DragLeave();
        },
        [=, this] { return selfTest_->note == L"Only a folder takes a drop -> "; });
    add(L"(the folder two opened first, as by its arrow)",
        [=, this] {
            // With the 10,000 subfolders a later step expands (made at the start), or empty.
            if (!MoveFileW((dir + L"-inner").c_str(), path(L"Bookmarks\\two\\inner").c_str()))
                CreateDirectoryW(path(L"Bookmarks\\two\\inner").c_str(), nullptr);
            TreeView_SelectItem(tree_.hwnd(), two());
            SendMessageW(tree_.hwnd(), WM_KEYDOWN, VK_RIGHT, 0);
        },
        [=, this] { return TreeView_GetChild(tree_.hwnd(), two()) != nullptr; });
    add(L"(and closed again)", [=, this] { SendMessageW(tree_.hwnd(), WM_KEYDOWN, VK_LEFT, 0); },
        [=, this] { return !TreeView_GetChild(tree_.hwnd(), two()); });
    add(L"a drag over a folder in the tree lights it up, and the folder takes the file",
        [=, this] {
            *dragged = dataObject(wnd_, path(L"file1.txt"));
            dragEffect = DROPEFFECT_COPY;
            if (!*dragged) return noData();   // never a drop target handed no data: that could hang the run
            treeDrop_->DragEnter(dragged->get(), MK_LBUTTON, nodePoint(two()), &dragEffect);
        },
        [=, this] { return *dragged && dragEffect == DROPEFFECT_COPY && TreeView_GetDropHilight(tree_.hwnd()) == two(); });
    add(L"held over the closed folder, the drag opens it after a moment", nullptr, [=, this] {
        if (!*dragged) return false;
        DWORD effect = DROPEFFECT_COPY;   // Windows asks again many times a second while the drag is held there
        treeDrop_->DragOver(MK_LBUTTON, nodePoint(two()), &effect);
        return TreeView_GetChild(tree_.hwnd(), two()) != nullptr;   // "inner" is shown
    });
    add(L"dropping it there copies the file into that folder",
        [=, this] {
            if (!*dragged) return noData();
            DWORD effect = DROPEFFECT_COPY;
            treeDrop_->Drop(dragged->get(), MK_LBUTTON, nodePoint(two()), &effect);
            dragged->reset();
        },
        [=, this] { return exists(path(L"Bookmarks\\two\\file1.txt")) && !TreeView_GetDropHilight(tree_.hwnd()); },
        10000);
    add(L"a bookmark shortcut to a folder on this PC takes a drop into that folder",
        [=, this] {
            POINTL shortcut = nodePoint(TreeView_GetNextSibling(tree_.hwnd(), two()));   // "sub", to the folder sub
            Com<IDataObject> data = dataObject(wnd_, path(L"renamed.txt"));   // not in sub yet: Windows would ask
            if (!data) return noData();
            dragEffect = DROPEFFECT_COPY;
            treeDrop_->DragEnter(data.get(), MK_LBUTTON, shortcut, &dragEffect);
            DWORD effect = DROPEFFECT_COPY;
            treeDrop_->Drop(data.get(), MK_LBUTTON, shortcut, &effect);
        },
        [=, this] { return dragEffect == DROPEFFECT_COPY && exists(path(L"sub\\renamed.txt")); }, 10000);
    // One to a folder on the network is that folder's too, but its drop target would be asked for on the window thread:
    // as on a tab, the drag waits for a worker to find the server answering, and is refused meanwhile (4.1, 5.5).
    const std::wstring farShare = L"\\\\192.0.2.19\\share\\f";
    auto farNode = [=, this] {
        HTREEITEM node = TreeView_GetChild(tree_.hwnd(), one());
        while (node && nodeText(node) != L"far") node = TreeView_GetNextSibling(tree_.hwnd(), node);
        return node;
    };
    add(L"(a bookmark in the folder one to a folder on a share whose server is off)",
        [=, this] {
            writeServerShortcut(path(L"Bookmarks\\one\\far.lnk"), farShare);
            tree_.refreshFolder(path(L"Bookmarks\\one"));
        },
        [=, this] { return nodeTexts(TreeView_GetChild(tree_.hwnd(), one())) == L"deep,new,far,sub"; });
    add(L"a drag over a bookmark to a folder on a server that is off is refused at once, not waited for, though that "
        L"folder is where a drop there goes (4.1, 5.5)",
        [=, this] {
            POINTL over = nodePoint(farNode());
            POINT pt{over.x, over.y};
            Com<IDataObject> data = dataObject(wnd_, path(L"file1.txt"));
            dragEffect = DROPEFFECT_COPY;
            keyMs = 1e9;
            if (!data) return noData();
            t0 = nowMs();
            treeDrop_->DragEnter(data.get(), MK_LBUTTON, over, &dragEffect);
            DWORD moved = DROPEFFECT_COPY;
            treeDrop_->DragOver(MK_LBUTTON, over, &moved);
            dragEffect |= moved;
            treeDrop_->DragLeave();
            keyMs = nowMs() - t0;
            std::optional<std::wstring> goes = tree_.dropTarget(&pt);
            tree_.dropTarget(nullptr);
            selfTest_->note = L"took " + std::to_wstring(int(keyMs)) + L" ms, goes to " + goes.value_or(L"none");
        },
        [=, this] {
            return dragEffect == DROPEFFECT_NONE && keyMs < 100 && selfTest_->note.ends_with(L" goes to " + farShare);
        });
    add(L"(that bookmark removed)",
        [=, this] {
            DeleteFileW(path(L"Bookmarks\\one\\far.lnk").c_str());
            tree_.refreshFolder(path(L"Bookmarks\\one"));
        },
        [=, this] { return nodeTexts(TreeView_GetChild(tree_.hwnd(), one())) == L"deep,new,sub"; });
    // Nor does a drag go back where its files are from the tree, which says why (4.8, 5.5).
    add(L"in the tree, a drag is refused on the folder its file is in and on a bookmark to the folder it carries, and "
        L"the status bar says why (4.8)",
        [=, this] {
            Com<IDataObject> file = dataObject(wnd_, path(L"Bookmarks\\two\\file1.txt"));
            DWORD effect = DROPEFFECT_COPY;
            if (!file) return noData();   // the drop before made it: it may have failed
            treeDrop_->DragEnter(file.get(), MK_LBUTTON, nodePoint(two()), &effect);
            std::wstring seen = (effect == DROPEFFECT_NONE ? L"two refused: " : L"two taken: ") + statusMessage();
            treeDrop_->DragLeave();
            Com<IDataObject> folder = dataObject(wnd_, path(L"sub"));
            POINTL shortcut = nodePoint(TreeView_GetNextSibling(tree_.hwnd(), two()));   // "sub", to the folder sub
            effect = DROPEFFECT_COPY;
            if (!folder) return noData();
            treeDrop_->DragEnter(folder.get(), MK_LBUTTON, shortcut, &effect);
            seen += (effect == DROPEFFECT_NONE ? L" / sub refused: " : L" / sub taken: ") + statusMessage();
            treeDrop_->DragLeave();
            selfTest_->note = seen;
        },
        [=, this] {
            return selfTest_->note ==
                   L"two refused: The files come from there / sub refused: A folder can't go into itself";
        });
    // The 10,000 are made on a thread of the test's own: made on the window's, they held it for seconds, and a busy PC
    // logged that as a hang (4.10). The step after times the window alone.
    auto innerMade = std::make_shared<std::atomic<bool>>(false);
    add(L"(10,000 subfolders made, off the window's thread)",
        [=, this] {
            if (isDirectory(path(L"Bookmarks\\two\\inner\\9999"))) {   // made at the start
                *innerMade = true;
                return;
            }
            std::thread([innerMade, inner = path(L"Bookmarks\\two\\inner\\")] {
                for (int i = 0; i < 10000; ++i) CreateDirectoryW((inner + std::to_wstring(i)).c_str(), nullptr);
                *innerMade = true;
            }).detach();
        },
        [=] { return innerMade->load(); }, 60000);
    add(L"expanding a folder with 10,000 subfolders in the tree keeps the window responsive",   // WinSxS has 20,000
        [=, this] {
            TreeView_Expand(tree_.hwnd(), TreeView_GetChild(tree_.hwnd(), two()), TVE_EXPAND);   // "inner"
            waitsFrom();
        },
        [=, this] {
            int stall = waitedMs();
            HWND tv = tree_.hwnd();
            int shown = 0;
            for (HTREEITEM c = TreeView_GetChild(tv, TreeView_GetChild(tv, two())); c; c = TreeView_GetNextSibling(tv, c))
                ++shown;
            selfTest_->note = std::to_wstring(shown) + L" shown, " + waitedNote(stall);
            return shown == 10000 && stall < 450;   // they go in a part at a time (4.7)
        },
        10000);
    // A tree folder is read on a worker (4.1): one on a server that stopped answering takes Windows' timeout. Played by
    // the test: a read of Bookmarks that takes a second and a half, then fails (the tree keeps what it shows), while the
    // window keeps answering. Not while a read of Bookmarks is out, which this one would take the place of.
    add(L"(no read of Bookmarks out)", nullptr, [=, this] { return !tree_.readingBookmarks(); });
    add(L"a tree folder's read that waits on its server never holds the window (4.1)",
        [=, this] {
            waitsFrom();
            tree_.startWorker(TreeView_GetRoot(tree_.hwnd()), [](TreeBatch& batch) {
                Sleep(1500);
                batch.failed = true;
            });
        },
        [=, this] {
            int stall = noteWaited();
            return GetTickCount64() - selfTest_->startTick >= 1500 && !tree_.readingBookmarks() && stall < 450;
        });
    backHome(L"(back to the test folder)");

    // A DLL Windows loads by name, for Qoqdir or a shell extension in it, comes from System32 only: one planted beside
    // the exe (in Downloads, say) is never loaded (3, main.cpp).
    auto plantedLoaded = std::make_shared<bool>(true);
    add(L"a DLL loaded by name is never taken from beside the exe (3)",
        [=] {
            wchar_t exe[MAX_PATH], sys[MAX_PATH];
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            GetSystemDirectoryW(sys, MAX_PATH);
            const std::wstring planted = joinPath(parentPath(exe), L"qoqdir-planted.dll");
            CopyFileW(joinPath(sys, L"version.dll").c_str(), planted.c_str(), FALSE);
            HMODULE loaded = LoadLibraryW(L"qoqdir-planted.dll");
            *plantedLoaded = loaded != nullptr;
            if (loaded) FreeLibrary(loaded);
            DeleteFileW(planted.c_str());
        },
        [=] { return !*plantedLoaded; });
    // Saved tabs: Ctrl+S writes a shortcut per tab in Bookmarks\Tabs, Ctrl+O opens their folders as tabs.
    add(L"Ctrl+S saves each tab as a shortcut in Bookmarks\\Tabs, in tab order, replacing the old ones",
        [=, this] {
            CreateDirectoryW(path(L"Bookmarks\\Tabs").c_str(), nullptr);
            makeShortcut(path(L"Bookmarks\\Tabs\\old.lnk"), path(L"sub"));   // an earlier save: replaced
            writeFile(path(L"Bookmarks\\Tabs\\keep.txt"));                   // not a shortcut: kept
            newTab(path(L"sub"), false);
            newTab(L"", false);   // tabs: the test folder, sub, This PC
            selfTestKey('S', true);
        },
        [=, this] {
            Listing saved = listFolder(path(L"Bookmarks\\Tabs"), true);
            sortItems(saved.items, SortKey::Name, true);
            if (saved.items.size() != tabs_.size() + 1 || saved.items.back().name != L"keep.txt") return false;
            for (size_t i = 0; i < tabs_.size(); ++i) {
                auto target = shortcutTarget(path(L"Bookmarks\\Tabs\\" + saved.items[i].name));
                if (!target || !target->folder || !samePath(target->path, tabs_[i].path)) return false;
            }
            return true;
        });
    add(L"Ctrl+O opens the saved tabs after the open ones, skips any already open, and shows the first new one",
        [=, this] {
            closeTab(2);
            closeTab(1);
            selfTestKey('O', true);
        },
        [=, this] { return tabs_.size() == 3 && samePath(tabs_[1].path, path(L"sub")) && tabs_[2].path.empty() && at(path(L"sub")); });
    // A held key repeats: Ctrl+S saves once, at the press, as saves at each repeat would queue up behind each other and
    // a close's save behind them all (5.7).
    auto savesBefore = std::make_shared<int>(0);
    add(L"a held Ctrl+S saves the tabs once, not at each repeat (5.7)",
        [=, this] {
            *savesBefore = tabSavesDone_;
            SetFocus(list_.hwnd());
            selfTestKey('S', true);
            for (int i = 0; i < 3; ++i) onKey({WM_KEYDOWN, 'S', list_.hwnd(), true, false, false, true});
        },
        [=, this] {
            selfTest_->note = std::to_wstring(tabSavesDone_ - *savesBefore) + L" save(s)";
            return GetTickCount64() - selfTest_->startTick >= 1500 && tabSavesDone_ == *savesBefore + 1;
        });
    // Ctrl+O reads the set only while no save is writing it, in this window or another (5.7).
    auto tabsLock = std::make_shared<HANDLE>(nullptr);
    auto tabReadsBefore = std::make_shared<int>(0);
    add(L"Ctrl+O waits while a save of the tabs holds their lock (5.7)",
        [=, this] {
            *tabsLock = CreateMutexW(nullptr, FALSE, tabSaveLock(path(L"Bookmarks\\Tabs")).c_str());
            if (*tabsLock) WaitForSingleObject(*tabsLock, 0);
            *tabReadsBefore = tabReadsDone_;
            selfTestKey('O', true);
        },
        [=, this] { return GetTickCount64() - selfTest_->startTick >= 600 && *tabsLock && tabReadsDone_ == *tabReadsBefore; });
    add(L"...and reads the set once that save lets go (5.7)",
        [=] {
            if (*tabsLock) {
                ReleaseMutex(*tabsLock);
                CloseHandle(std::exchange(*tabsLock, nullptr));
            }
        },
        [=, this] { return tabReadsDone_ == *tabReadsBefore + 1 && message() == L"The saved tabs are open already"; });
    // A save that can't write every shortcut keeps the set saved before, whole (5.7): here the shortcut for a folder
    // whose name is too long for a file name (the folder needn't be there).
    auto tabFiles = [=] {
        std::vector<std::wstring> names;
        for (const Item& it : listFolder(path(L"Bookmarks\\Tabs"), true).items) names.push_back(it.name);
        std::sort(names.begin(), names.end());
        return names;
    };
    auto savedBefore = std::make_shared<std::vector<std::wstring>>();
    add(L"a save of the tabs that can't write one of them keeps the set saved before, and says so (5.7)",
        [=, this] {
            *savedBefore = tabFiles();   // the test folder's, sub's and This PC's, and keep.txt
            closeTab(2);                 // This PC's: its shortcut is no part of the new set
            std::wstring root = dir;
            while (!parentPath(root).empty()) root = parentPath(root);
            newTab(joinPath(root, std::wstring(250, L'x')), false);
            setMessage(L"");
            SetFocus(list_.hwnd());   // not the notes: there Ctrl+S saves them
            selfTestKey('S', true);
        },
        [=, this] {
            selfTest_->note = std::to_wstring(tabFiles().size()) + L" file(s) there";
            return message() == L"Can't save every tab in Bookmarks\\Tabs" && savedBefore->size() == 4 &&
                   tabFiles() == *savedBefore;
        });
    add(L"(that tab closed, and This PC's opened again)",
        [=, this] {
            closeTab(2);
            newTab(L"", false);
        },
        [=, this] { return tabs_.size() == 3 && tabs_[2].path.empty(); });
    add(L"(close those tabs and remove the saved ones)",
        [=, this] {
            closeTab(2);
            closeTab(1);
            deleteTree(path(L"Bookmarks\\Tabs"));
        },
        oneTabHome);
    // Where a tab's caption starts, from the tab's left edge: the bar drawn into a bitmap, as the filter box is.
    auto captionStart = [this, tabRect](int index) {
        RECT tab = tabRect(index);
        Canvas c(tabBar_);
        c.print();
        // Text is what differs much from the tab's own colour, taken near its right end, where no short name reaches.
        COLORREF paper = c.at(tab.right - 4, (tab.top + tab.bottom) / 2);
        int start = -1;
        for (int x = tab.left + 2; x < tab.right - 4 && start < 0; ++x)
            for (int y = tab.top + 2; y < tab.bottom - 2 && start < 0; ++y)
                if (std::abs(GetGValue(c.at(x, y)) - GetGValue(paper)) > 96) start = x - tab.left;
        return start;
    };
    const std::vector<std::wstring> ampNames{L"sub\\R&D", L"sub\\A&B&C", L"sub\\Q&A notes"};
    add(L"a folder's name with an & in it shows whole on its tab, at the left as the other names do, and its tab is as "
        L"wide as theirs (5.7)",
        [=, this] {
            newTab(path(L"sub"), false);
            for (const std::wstring& name : ampNames) {
                CreateDirectoryW(path(name).c_str(), nullptr);
                newTab(path(name), false);
            }
        },
        [=, this] {
            if (tabs_.size() != 5 || !idle()) return false;
            int plain = captionStart(1), amp = captionStart(2);
            auto wide = [&](int tab) { return tabRect(tab).right - tabRect(tab).left; };
            selfTest_->note = L"starts at " + std::to_wstring(amp) + L", a plain name at " + std::to_wstring(plain) + L"; " +
                              std::to_wstring(wide(1)) + L" wide, theirs " + std::to_wstring(wide(2)) + L", " +
                              std::to_wstring(wide(3)) + L", " + std::to_wstring(wide(4));
            return caption(2).starts_with(L"R&&D") && plain > 0 && std::abs(amp - plain) <= scale(6, dpi_) &&   // centered, it is far off
                   wide(2) == wide(1) && wide(3) == wide(1) && wide(4) == wide(1);
        });
    add(L"(close those tabs)",
        [=, this] {
            for (int tab = 4; tab >= 1; --tab) closeTab(tab);
            for (const std::wstring& name : ampNames) RemoveDirectoryW(path(name).c_str());
        },
        oneTabHome);
    auto stays = std::make_shared<bool>(false);
    add(L"answering Yes to saving the tabs keeps the window when they can't be saved, and says so (5.7)",
        [=, this] {
            setMessage(L"");   // an earlier step's Ctrl+S left the same words there
            writeFile(path(L"Bookmarks\\Tabs"));   // a file where the folder would be: no shortcut can be written there
            *stays = !closeWith(IDYES) && closeWith(IDNO) && !closeWith(IDCANCEL);
            DeleteFileW(path(L"Bookmarks\\Tabs").c_str());
        },
        [=, this] { return *stays && message() == L"Can't save every tab in Bookmarks\\Tabs"; });
    // Each tab is saved as a shortcut, and writing one to a folder on a server that stopped answering would hold the
    // window for Windows' timeout. The servers are asked on workers first, for 3 s at most (4.1, 5.7).
    add(L"Yes to saving the tabs keeps the window, and says why, when a tab's server doesn't answer within 3 s (5.7)",
        [=, this] {
            newTab(L"\\\\192.0.2.5\\share", false);   // a server no other step asks, so Windows has kept no answer
            t0 = nowMs();
            *stays = !closeWith(IDYES);
            keyMs = nowMs() - t0;
            selfTest_->note = L"took " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [=, this] {
            return *stays && keyMs < 4000 && message() == L"Can't reach \\\\192.0.2.5\\share, so the tabs are not saved";
        });
    add(L"(close that tab, and remove any set it saved)",   // saved, Bookmarks would show a Tabs folder from now on
        [=, this] {
            closeTab(active_ + 1);
            deleteTree(path(L"Bookmarks\\Tabs"));
        },
        [=, this] { return oneTabHome() && !exists(path(L"Bookmarks\\Tabs")) && bookmarkNodes() == L"one,two,sub"; });
    // Ctrl+S asks the servers first too. Stuck writing a shortcut to a folder on one that stopped answering, its save
    // would hold the lock that a close's save then waits for, and the window with it, for Windows' timeout (4.1).
    add(L"Ctrl+S with a tab whose server doesn't answer gives up within 3 s, writing nothing (5.7)",
        [=, this] {
            newTab(L"\\\\192.0.2.6\\share", false);   // a server no other step asks
            setMessage(L"");
            saveTabs();
            closeTab(active_ + 1);   // as once its server is seen to be off
        },
        [=, this] {
            // Not asked first, the save would have written the first tab's shortcut and be waiting on that server.
            if (exists(path(L"Bookmarks\\Tabs\\1 ") + leafName(dir) + L".lnk.new")) selfTest_->note = L"it wrote";
            return selfTest_->note.empty() && message() == L"Can't save every tab in Bookmarks\\Tabs";
        },
        10000);
    add(L"...so Yes at a close then saves the tabs at once, not after it (4.1, 5.7)",
        [=, this] {
            t0 = nowMs();
            *stays = !closeWith(IDYES);   // the tabs open now, all on this PC
            keyMs = nowMs() - t0;
            selfTest_->note = L"took " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [=, this] {
            return !*stays && keyMs < 2000 && exists(path(L"Bookmarks\\Tabs\\1 ") + leafName(dir) + L".lnk");
        });
    add(L"(remove the set it saved)", [=, this] { deleteTree(path(L"Bookmarks\\Tabs")); },
        [=, this] { return !exists(path(L"Bookmarks\\Tabs")) && bookmarkNodes() == L"one,two,sub"; });
    // The Tabs folder is asked too, where the shortcuts are written: Qoqdir run from a share that went away (4.1).
    add(L"Yes at a close asks the Tabs folder's server too, and keeps the window when it is late (4.1, 5.7)",
        [=, this] {
            t0 = nowMs();
            *stays = !saveTabsAt(L"\\\\192.0.2.10\\share\\Tabs");   // a server no other step asks
            keyMs = nowMs() - t0;
            selfTest_->note = L"took " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [=, this] {
            return *stays && keyMs < 4000 && message() == L"Can't reach \\\\192.0.2.10\\share\\Tabs, so the tabs are not saved";
        });
    // A save still writing (Ctrl+S's, or another window's, held up by a server that stopped meanwhile) is waited for
    // 3 s at most, then the window stays (4.1). Played by a thread of the test's own that holds the Tabs folder's lock:
    // the close's save runs on the window thread, which can take a lock it holds itself again.
    struct HeldLock {
        HANDLE held = CreateEventW(nullptr, TRUE, FALSE, nullptr), done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ~HeldLock() {
            CloseHandle(held);
            CloseHandle(done);
        }
    };
    auto tabsHeld = std::make_shared<HeldLock>();
    add(L"Yes at a close waits 3 s at most for a save of the tabs still writing, then keeps the window (4.1, 5.7)",
        [=, this] {
            inBackground([tabsHeld, name = tabSaveLock(path(L"Bookmarks\\Tabs"))] {
                HANDLE lock = CreateMutexW(nullptr, FALSE, name.c_str());
                if (lock) WaitForSingleObject(lock, 0);
                SetEvent(tabsHeld->held);
                WaitForSingleObject(tabsHeld->done, 15000);
                if (lock) {
                    ReleaseMutex(lock);
                    CloseHandle(lock);
                }
            });
            WaitForSingleObject(tabsHeld->held, 2000);
            setMessage(L"");
            t0 = nowMs();
            *stays = !closeWith(IDYES);
            keyMs = nowMs() - t0;
            SetEvent(tabsHeld->done);
            selfTest_->note = L"took " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [=, this] {
            return *stays && keyMs >= 2500 && keyMs < 4500 && message() == L"Can't save every tab in Bookmarks\\Tabs" &&
                   !exists(path(L"Bookmarks\\Tabs"));
        });
    // Two saves at once, as Ctrl+S on a worker and then closing with "Save these tabs?" answered Yes: the later one
    // waits for the first and then replaces what it wrote, so none of the first's shortcuts are left over (5.7).
    auto saves = std::make_shared<std::atomic<int>>(0);   // saves finished
    auto overlap = std::make_shared<int>(-1);             // -1: the second not started yet; 1: while the first wrote
    add(L"a save of the tabs that starts while another is still writing waits for it, and replaces all it wrote",
        [=, this] {
            std::vector<std::wstring> many(300, path(L"sub"));   // long enough to still be writing when the next starts
            inBackground([dir = path(L"tabsrace"), many, saves] {
                saveFolderShortcuts(dir, many);
                ++*saves;
            });
        },
        [=, this] {
            if (*overlap < 0) {   // the second save starts once the first is writing
                if (listFolder(path(L"tabsrace"), true).items.empty()) return false;
                *overlap = *saves == 0;
                inBackground([dir = path(L"tabsrace"), made = path(L"made"), saves] {
                    saveFolderShortcuts(dir, {made});
                    ++*saves;
                });
                return false;
            }
            if (*saves < 2) return false;
            std::vector<std::wstring> left;
            for (const Item& it : listFolder(path(L"tabsrace"), true).items) left.push_back(it.name);
            selfTest_->note = *overlap ? std::to_wstring(left.size()) + L" shortcut(s) left"
                                       : L"the first save ended before the second started";
            return *overlap && left == std::vector<std::wstring>{L"1 made.lnk"};
        },
        30000);
    auto savedAgain = std::make_shared<bool>(false);
    add(L"a save of the tabs first removes the shortcuts a save cut short left, named with \".new\" after them (5.7)",
        [=, this] {
            writeFile(path(L"tabsrace\\7 left.lnk.new"));   // as a shutdown leaves a save on a worker
            *savedAgain = saveFolderShortcuts(path(L"tabsrace"), {path(L"sub")});
        },
        [=, this] {
            std::vector<std::wstring> left;
            for (const Item& it : listFolder(path(L"tabsrace"), true).items) left.push_back(it.name);
            selfTest_->note = std::to_wstring(left.size()) + L" file(s) there";
            return *savedAgain && left == std::vector<std::wstring>{L"1 sub.lnk"};
        });
    // Another window is another process: its save holds the same lock, played here by this thread, and a save here
    // waits for it to let go, or the two could leave a mix of both sets, or neither (5.7).
    struct OtherWindow {
        HANDLE lock = nullptr;            // held while its save "writes"
        std::atomic<int> saved = 0;       // this window's save, on a worker, has returned
    };
    auto otherWindow = std::make_shared<OtherWindow>();
    add(L"a save of the tabs waits while another window's save holds the lock (5.7)",
        [=, this] {
            deleteTree(path(L"tabsrace"));
            otherWindow->lock = CreateMutexW(nullptr, FALSE, tabSaveLock(path(L"tabsrace")).c_str());
            if (otherWindow->lock) WaitForSingleObject(otherWindow->lock, 0);
            inBackground([dir = path(L"tabsrace"), sub = path(L"sub"), otherWindow] {
                saveFolderShortcuts(dir, {sub});
                ++otherWindow->saved;
            });
        },
        [=, this] {
            selfTest_->note = otherWindow->saved ? L"saved at once" : L"waiting";
            return GetTickCount64() - selfTest_->startTick >= 500 && otherWindow->lock && !otherWindow->saved &&
                   !exists(path(L"tabsrace\\1 sub.lnk"));
        });
    add(L"...and saves once that one lets go (5.7)",
        [=] {
            if (otherWindow->lock) {
                ReleaseMutex(otherWindow->lock);
                CloseHandle(std::exchange(otherWindow->lock, nullptr));
            }
        },
        [=, this] { return otherWindow->saved == 1 && exists(path(L"tabsrace\\1 sub.lnk")); });
    // The lock is the Tabs folder's own: a save to another one (another copy of Qoqdir, with Bookmarks of its own)
    // doesn't wait for it (5.7).
    add(L"a save to another Tabs folder doesn't wait for this one's lock (5.7)",
        [=, this] {
            deleteTree(path(L"tabsrace2"));
            otherWindow->lock = CreateMutexW(nullptr, FALSE, tabSaveLock(path(L"tabsrace")).c_str());
            if (otherWindow->lock) WaitForSingleObject(otherWindow->lock, 0);
            otherWindow->saved = 0;
            inBackground([dir = path(L"tabsrace2"), sub = path(L"sub"), otherWindow] {
                saveFolderShortcuts(dir, {sub});
                ++otherWindow->saved;
            });
        },
        [=, this] { return otherWindow->saved == 1 && exists(path(L"tabsrace2\\1 sub.lnk")); });
    add(L"(that lock let go)",
        [=] {
            if (otherWindow->lock) {
                ReleaseMutex(otherWindow->lock);
                CloseHandle(std::exchange(otherWindow->lock, nullptr));
            }
        },
        [=] { return otherWindow->saved == 1; });
    // A save that can't take the old set away (a read-only shortcut) saves nothing, and keeps that set whole (5.7).
    auto readOnlySaved = std::make_shared<bool>(true);
    add(L"a save that can't delete an old shortcut (read-only) fails and leaves the old set as it was (5.7)",
        [=, this] {
            deleteTree(path(L"tabsro"));
            CreateDirectoryW(path(L"tabsro").c_str(), nullptr);
            makeShortcut(path(L"tabsro\\1 old.lnk"), path(L"sub"));
            SetFileAttributesW(path(L"tabsro\\1 old.lnk").c_str(), FILE_ATTRIBUTE_READONLY);
            *readOnlySaved = saveFolderShortcuts(path(L"tabsro"), {path(L"made")});
        },
        [=, this] {
            std::vector<std::wstring> left;
            for (const Item& it : listFolder(path(L"tabsro"), true).items) left.push_back(it.name);
            selfTest_->note = L"saved: " + std::to_wstring(*readOnlySaved) + L", " + std::to_wstring(left.size()) + L" left";
            return !*readOnlySaved && left == std::vector<std::wstring>{L"1 old.lnk"};
        });
    add(L"(remove them)",
        [=, this] {
            SetFileAttributesW(path(L"tabsro\\1 old.lnk").c_str(), FILE_ATTRIBUTE_NORMAL);
            deleteTree(path(L"tabsro"));
            deleteTree(path(L"tabsrace2"));
            deleteTree(path(L"tabsrace"));
        },
        [=, this] { return !exists(path(L"tabsrace")) && !exists(path(L"tabsrace2")) && !exists(path(L"tabsro")); });
    heardAgain(L"(until Windows reports changes again: it doesn't while those 300 saves send notices)");
    auto bookmarksBefore = std::make_shared<int>(0);   // Bookmark this folder's replies before a step's own
    add(L"Bookmark this folder on a tab's menu writes a shortcut to the tab's folder in Bookmarks and shows it in the "
        L"tree (5.6)",
        [=, this] {
            *bookmarksBefore = bookmarksDone_;
            bookmarkTab(active_);
        },
        [=, this] {   // its name is there before the shortcut is written: the reply says when that is done
            return bookmarksDone_ > *bookmarksBefore && exists(path(L"Bookmarks\\" + leafName(dir) + L".lnk")) &&
                   bookmarkNodes().find(leafName(dir)) != std::wstring::npos;
        });
    add(L"(remove it)",
        [=, this] {
            if (removeFile(path(L"Bookmarks\\" + leafName(dir) + L".lnk"))) tree_.refreshFolder(tree_.bookmarks());
        },
        [=, this] {
            std::wstring lnk = path(L"Bookmarks\\" + leafName(dir) + L".lnk");
            if (exists(lnk)) {
                if (removeFile(lnk)) tree_.refreshFolder(tree_.bookmarks());
                return false;
            }
            return bookmarkNodes() == L"one,two,sub";
        });
    // These two wait for Windows to pass on another program's change, which has taken it more than 5 s here after this
    // test's own floods of changes (10,000 folders): not a false alarm when the machine is busy. The note tells a
    // notice Windows never sent from a read of Bookmarks still out, or one the tree didn't show.
    auto noticesBefore = std::make_shared<int>(0);
    auto noticesNote = [=, this] {
        selfTest_->note = std::to_wstring(bookmarkNotices_ - *noticesBefore) + L" notice(s)" +
                          (tree_.readingBookmarks() ? L", a read out" : L"");
    };
    add(L"a shortcut another program makes in Bookmarks (or an Alt+drag onto its node) shows in the tree while another "
        L"folder is shown (5.5)",
        [=, this] {
            *noticesBefore = bookmarkNotices_;
            makeShortcut(path(L"Bookmarks\\dropped.lnk"), path(L"sub"));
        },
        [=, this] {
            noticesNote();
            return bookmarkNodes() == L"one,two,dropped,sub";
        },
        kNoticeMs);
    add(L"(and leaves the tree when deleted)",
        [=, this] {
            *noticesBefore = bookmarkNotices_;
            removeFile(path(L"Bookmarks\\dropped.lnk"));
        },
        [=, this] {
            noticesNote();
            if (exists(path(L"Bookmarks\\dropped.lnk")) && !removeFile(path(L"Bookmarks\\dropped.lnk"))) return false;
            return bookmarkNodes() == L"one,two,sub";
        },
        20000);
    // Two folders with the same name, the first on a server that never answers, where writing its shortcut waits (11 s
    // here), and the second bookmarked a second later, while it still does. A server no step asked before: for half a
    // minute or so after Windows gives up on one, it answers for that one at once.
    const std::wstring race = dir + L"-race", deadLogs = L"\\\\192.0.2.3\\x\\logs";
    auto whileWriting = std::make_shared<int>(-1);   // -1: the second not made yet; 1: made while the first was out
    add(L"(tabs on two folders named logs: one on a server that never answers, one beside the test folder)",
        [=, this] {
            CreateDirectoryW(race.c_str(), nullptr);
            CreateDirectoryW((race + L"\\logs").c_str(), nullptr);
            newTab(deadLogs, false);   // in the background: nothing is read
            newTab(race + L"\\logs", false);
        },
        [=, this] { return tabs_.size() == 3 && isDirectory(race + L"\\logs"); });
    add(L"two bookmarks of folders with the same name, the second made while the first is still being written, leave a "
        L"shortcut to each (5.6)",
        [=, this] {
            *bookmarksBefore = bookmarksDone_;
            *whileWriting = -1;
            bookmarkTab(1);
        },
        [=, this] {
            if (*whileWriting < 0) {
                if (GetTickCount64() - selfTest_->startTick < 1000) return false;
                *whileWriting = bookmarksDone_ == *bookmarksBefore;
                bookmarkTab(2);
                return false;
            }
            if (bookmarksDone_ < *bookmarksBefore + 2) return false;
            auto target = [=](const std::wstring& name) {
                std::optional<ShortcutTarget> found = shortcutTarget(path(L"Bookmarks\\" + name));
                return found ? found->path : L"none";
            };
            std::wstring first = target(L"logs.lnk"), second = target(L"logs (2).lnk");
            selfTest_->note = *whileWriting ? L"logs: " + first + L", logs (2): " + second
                                            : L"the first was written before the second began";
            return *whileWriting && samePath(first, deadLogs) && samePath(second, race + L"\\logs");
        },
        60000);
    add(L"a bookmark that can't be written leaves no file in its place, and says so",
        [=, this] {
            *bookmarksBefore = bookmarksDone_;
            newTab(race + L"\\logs.", false);   // a name Windows takes for another one: no shortcut is made for it (5.4)
            bookmarkTab(3);
        },
        [=, this] {
            return bookmarksDone_ > *bookmarksBefore && message() == L"Can't make the bookmark" &&
                   !exists(path(L"Bookmarks\\logs..lnk"));
        });
    add(L"(close those tabs, and remove their bookmarks and folders)",
        [=, this] {
            for (int tab = 3; tab >= 1; --tab) closeTab(tab);
            removeFile(path(L"Bookmarks\\logs.lnk"));
            removeFile(path(L"Bookmarks\\logs (2).lnk"));
            deleteTree(race);
            tree_.refreshFolder(tree_.bookmarks());
        },
        [=, this] {
            for (const wchar_t* name : {L"Bookmarks\\logs.lnk", L"Bookmarks\\logs (2).lnk"})
                if (exists(path(name))) {
                    if (removeFile(path(name))) tree_.refreshFolder(tree_.bookmarks());
                    return false;
                }
            if (exists(race)) deleteTree(race);
            return oneTabHome() && !exists(race) && bookmarkNodes() == L"one,two,sub";
        },
        10000);

    // Speed: a folder with 10,000 files, made off the window's thread as the subfolders above are.
    auto bigMade = std::make_shared<std::atomic<bool>>(false);
    add(L"(10,000 files made, off the window's thread)",
        [=, this] {
            if (MoveFileW((dir + L"-big").c_str(), path(L"big").c_str())) {   // made at the start
                *bigMade = true;
                return;
            }
            CreateDirectoryW(path(L"big").c_str(), nullptr);
            std::thread([bigMade, big = path(L"big\\item ")] {
                for (int i = 0; i < 10000; ++i) writeFile(big + std::to_wstring(i) + L".dat");
                *bigMade = true;
            }).detach();
        },
        [=] { return bigMade->load(); }, 60000);
    add(L"loads a 10,000-file folder",
        [=, this] {
            t0 = nowMs();
            open(path(L"big"), Nav::New);
        },
        [=, this] {
            if (!at(path(L"big")) || list_.count() != 10000) return false;
            int ms = int(nowMs() - t0);
            selfTest_->note = L"load " + std::to_wstring(ms) + L" ms";
            return ms < 2000;   // 4.7: under 1 s, with a margin for a busy PC
        },
        30000);
    add(L"filters 10,000 files, showing the matches from the top even when scrolled to the bottom",
        [=, this] {
            list_.ensureVisible(9999);
            t0 = nowMs();
            SetWindowTextW(filter_, L"99");
            keyMs = nowMs() - t0;
            selfTest_->note = L"filter " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [=, this] {
            int expected = 0;
            for (int i = 0; i < 10000; ++i) expected += std::to_wstring(i).find(L"99") != std::wstring::npos;
            return list_.count() == expected && list_.topRow() == 0 && keyMs < 200;   // 4.7: under 0.1 s, with a margin
        });
    add(L"a run of stars in the filter does not freeze the window (\"********x\" means \"*x\")",
        [=, this] {
            t0 = nowMs();
            SetWindowTextW(filter_, L"********x");   // as when Shift+8 is held a little too long
            keyMs = nowMs() - t0;
            selfTest_->note = L"filter " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [=, this] { return keyMs < 1000 && list_.count() == 0; });
    add(L"sorts 10,000 files by each column",
        [=, this] {
            SetWindowTextW(filter_, L"");
            keyMs = 0;   // the slowest column's sort
            selfTest_->note = L"sort";
            for (auto [key, name] : {std::pair(SortKey::Name, L"name"), std::pair(SortKey::Type, L"type"),
                                      std::pair(SortKey::Modified, L"date"), std::pair(SortKey::Size, L"size")}) {
                t0 = nowMs();
                list_.setSort(key, false);   // descending: the list is in name order already
                double ms = nowMs() - t0;
                keyMs = std::max(keyMs, ms);
                selfTest_->note += std::wstring(L" ") + name + L" " + std::to_wstring(int(ms));
            }
            selfTest_->note += L" ms";
            list_.setSort(SortKey::Name, true);
        },
        [=, this] { return list_.count() == 10000 && keyMs < 200; });   // 4.7: each under 0.1 s, with a margin
    add(L"sorts 10,000 files with all of them selected, and they stay selected (4.7, 5.4)",
        [=, this] {
            list_.selectAll();
            keyMs = 0;
            selfTest_->note = L"sort";
            for (auto [key, name] : {std::pair(SortKey::Name, L"name"), std::pair(SortKey::Size, L"size")}) {
                t0 = nowMs();
                list_.setSort(key, false);
                double ms = nowMs() - t0;
                keyMs = std::max(keyMs, ms);
                selfTest_->note += std::wstring(L" ") + name + L" " + std::to_wstring(int(ms));
            }
            selfTest_->note += L" ms";
            list_.setSort(SortKey::Name, true);
        },
        [=, this] { return list_.selectedNames().size() == 10000 && keyMs < 200; });
    add(L"a refresh that asks for an item brings it on screen (as after a rename or a new folder)",
        [=, this] {
            list_.ensureVisible(9999);                       // scrolled to the bottom
            refresh(ViewState::selecting(L"item 0.dat"));    // the first row
        },
        [=, this] {
            int row = list_.focused(), first = list_.topRow();   // on screen: within the page that starts at the top row
            selfTest_->note = L"top row " + std::to_wstring(first);
            return idle() && list_.focusedName() == L"item 0.dat" && row >= first &&
                   row < first + ListView_GetCountPerPage(list_.hwnd());
        });
    add(L"Duplicate tab opens a second tab of the folder; the first keeps its selection and scroll position",
        [=, this] {
            focusRow(L"item 5000.dat");
            list_.scrollToRow(100);   // then scrolled away from it, as with the mouse wheel
            top = list_.topRow();
            newTab(tab().path, true);   // as the tab menu's Duplicate tab does
        },
        [=, this] { return at(path(L"big")) && tabs_.size() == 2 && active_ == 1; });
    add(L"Ctrl+Tab back restores the selection and the scroll position (4.6)", [=, this] { selfTestKey(VK_TAB, true); },
        [=, this] {
            return idle() && active_ == 0 && list_.focusedName() == L"item 5000.dat" &&
                   list_.selectedNames() == std::vector<std::wstring>{L"item 5000.dat"} && list_.topRow() == top;
        });
    add(L"(select an item in the second tab)", [=, this] { switchTab(1); },
        [=, this] {
            if (!at(path(L"big")) || active_ != 1) return false;
            list_.select({L"item 7000.dat"}, L"item 7000.dat");
            return true;
        });
    add(L"switching away from a tab before it has loaded keeps what both tabs remembered (4.6)",
        [=, this] {
            // Each switch leaves a tab before its folder loads: what it showed before must survive.
            switchTab(0);
            switchTab(1);
            switchTab(0);
        },
        [=, this] {
            return idle() && active_ == 0 && list_.focusedName() == L"item 5000.dat" && list_.topRow() == top;
        },
        10000);   // three loads of 10,000 files: not a false alarm when something else keeps the machine busy
    add(L"(and the second tab keeps its selection too)", [=, this] { switchTab(1); },
        [=, this] { return idle() && active_ == 1 && list_.focusedName() == L"item 7000.dat"; });
    add(L"(back to the first tab)", [=, this] { switchTab(0); }, [=, this] { return idle() && active_ == 0; });
    auto loadsBefore = std::make_shared<std::pair<int, int>>();
    add(L"30 quick Ctrl+Tab presses read the folder to the end once, not 30 times (4.2: a new load replaces the old)",
        [=, this] {
            *loadsBefore = {loadsDone_, loadsWasted_};
            SetFocus(list_.hwnd());
            for (int i = 0; i < 30; ++i) selfTestKey(VK_TAB, true);
        },
        [=, this] {
            int done = loadsDone_ - loadsBefore->first, wasted = loadsWasted_ - loadsBefore->second;
            selfTest_->note =
                std::to_wstring(wasted) + L" of " + std::to_wstring(done) + L" reads ran to the end for nothing";
            // One read a press; a change another program makes in the folder meanwhile can add a refresh or two.
            return idle() && active_ == 0 && done >= 30 && done <= 32 && wasted <= 3;
        },
        30000);
    add(L"(filter the first tab down to its selected file, then switch tabs)",
        [=, this] {
            focusRow(L"item 5000.dat");
            selfTestType(L"5000");
            switchTab(1);
        },
        [=, this] { return idle() && active_ == 1; });
    add(L"coming back to a tab that was filtered shows its selected file (4.6)", [=, this] { switchTab(0); },
        [=, this] {
            int row = list_.focused(), first = list_.topRow();
            selfTest_->note = L"row " + std::to_wstring(row) + L", top row " + std::to_wstring(first);
            return idle() && active_ == 0 && list_.focusedName() == L"item 5000.dat" && row >= first &&
                   row < first + ListView_GetCountPerPage(list_.hwnd());
        });
    add(L"(close the other tab)", [=, this] { closeTab(1); }, [=, this] { return idle() && tabs_.size() == 1; });
    add(L"when another program removes the focused item, the focus moves to the item that took its place (4.5)",
        [=, this] {
            focusRow(L"item 5000.dat");
            list_.ensureVisible(list_.focused());
            top = list_.topRow();
            DeleteFileW(path(L"big\\item 5000.dat").c_str());
            selfTestKey(VK_F5);   // stands in for the change notification
        },
        [=, this] {
            return idle() && !listed(L"item 5000.dat") && list_.focusedName() == L"item 5001.dat" &&
                   list_.topRow() == top;
        });
    add(L"(put that file back)", [=, this] { writeFile(path(L"big\\item 5000.dat")); refresh(); },
        [=, this] { return idle() && listed(L"item 5000.dat"); });
    // A share can answer from Windows' cache for minutes after it told of a change (Samba's directory leases): a read
    // after a notice about an item that shows nothing new is done again, from 2 s on, till one shows a change (4.5).
    auto noticeReads = std::make_shared<int>(0);
    add(L"a notice about an item in the folder whose read shows nothing new reads the folder again 2 s later, as a "
        L"share can answer from Windows' cache for minutes after it told of a change (4.5)",
        [=, this] {
            changedAt_ = 0;   // no read showed a change just before
            *noticeReads = loadsDone_;
            onFolderChanged(joinPath(list_.dir(), L"late.txt"));
        },
        [=, this] {   // the notice's read and the one 2 s later each showed nothing new: a further one waits
            selfTest_->note = std::to_wstring(loadsDone_ - *noticeReads) + L" read(s), " +
                              std::to_wstring(staleReads_) + L" with nothing new";
            return idle() && staleReads_ >= 2 && noticedAt_;
        },
        8000);
    add(L"...till a read shows the change", [=, this] { writeFile(joinPath(list_.dir(), L"late.txt")); },
        [=, this] { return idle() && listed(L"late.txt") && !noticedAt_; }, kNoticeMs);
    add(L"a notice about the folder's parent (another folder there gone) has no read done again (4.5)",
        [=, this] {
            changedAt_ = 0;
            *noticeReads = loadsDone_;
            onFolderChanged(joinPath(parentPath(list_.dir()), L"gone"));
        },
        [=, this] { return idle() && loadsDone_ > *noticeReads && !noticedAt_; });
    add(L"...nor one within 2 s of a read that showed a change: it came after the read that showed its change (4.5)",
        [=, this] {
            changedAt_ = GetTickCount64();
            *noticeReads = loadsDone_;
            onFolderChanged(joinPath(list_.dir(), L"late.txt"));
        },
        [=, this] { return idle() && loadsDone_ > *noticeReads && !noticedAt_; });
    add(L"(remove that file)", [=, this] { DeleteFileW(joinPath(list_.dir(), L"late.txt").c_str()); },
        [=, this] { return idle() && !listed(L"late.txt"); }, kNoticeMs);
    add(L"a scroll the program asks for, as when a tab comes back, jumps there instead of gliding (4.6)",
        [=, this] {
            list_.scrollToRow(5000);
            top = list_.topRow();
            t0 = nowMs();
            list_.scrollToRow(top + 5);   // within a page: Windows glides only that far
            keyMs = nowMs() - t0;
            selfTest_->note = L"took " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [=, this] { return list_.topRow() == top + 5 && keyMs < 25; });
    add(L"(scroll down, minimize the window, and let another program add a file)",
        [=, this] {
            list_.scrollToRow(5000);
            top = list_.topRow();
            selfTest_->minimizedHere = true;
            ShowWindow(wnd_, SW_SHOWMINNOACTIVE);
            writeFile(path(L"big\\zz minimized.dat"));   // the folder watch refreshes the list
        },
        [=, this] { return idle() && listed(L"zz minimized.dat"); }, kNoticeMs);
    add(L"a folder that changed while the window was minimized keeps its scroll position (4.5)",
        [=, this] {
            ShowWindow(wnd_, SW_SHOWNOACTIVATE);
            selfTest_->minimizedHere = false;
        },
        [=, this] {
            selfTest_->note = L"top row " + std::to_wstring(list_.topRow()) + L", was " + std::to_wstring(top);
            return list_.topRow() == top;
        });
    add(L"(remove that file)", [=, this] { DeleteFileW(path(L"big\\zz minimized.dat").c_str()); refresh(); },
        [=, this] { return idle() && !listed(L"zz minimized.dat"); });
    // Icons (5.4): Explorer's keys and the view button switch the list. Windows draws the icons, and the scroll place a
    // refresh keeps is counted in pixels there.
    auto drawsRows = [this] {   // whether the list has each row drawn here (drawRow)
        NMLVCUSTOMDRAW cd{};
        cd.nmcd.hdr = {list_.hwnd(), UINT_PTR(GetDlgCtrlID(list_.hwnd())), UINT(NM_CUSTOMDRAW)};
        cd.nmcd.dwDrawStage = CDDS_PREPAINT;
        LRESULT result = 0;
        list_.onNotify(&cd.nmcd.hdr, &result);
        return result == CDRF_NOTIFYITEMDRAW;
    };
    auto view = [this] { return ListView_GetView(list_.hwnd()); };
    auto widths = std::make_shared<std::vector<int>>();   // the details' column widths, which icons keep for them
    add(L"Ctrl+Shift+3 shows Windows' large icons, drawn by Windows, the focused file still focused (5.4)",
        [=, this] {
            *widths = list_.columnWidths();
            focusRow(L"item 5000.dat");
            list_.ensureVisible(list_.focused());
            SetFocus(list_.hwnd());
            selfTestKey('3', true, true);
        },
        [=, this] {
            return view() == LV_VIEW_ICON && ListView_GetImageList(list_.hwnd(), LVSIL_NORMAL) && !drawsRows() &&
                   list_.focusedName() == L"item 5000.dat" && windowText(view_) == L"\uE8FD" &&
                   list_.columnWidths() == *widths &&
                   message() == L"Icons; Ctrl+Shift+6 shows details";
        });
    add(L"...where a refresh keeps the scroll place (4.5)",
        [=, this] {
            ListView_Scroll(list_.hwnd(), 0, 2000);
            top = list_.topRow();
            refresh();
        },
        [=, this] {
            selfTest_->note = L"at " + std::to_wstring(list_.topRow()) + L", was " + std::to_wstring(top);
            return idle() && top > 0 && list_.topRow() == top;
        });
    add(L"the view button shows the details again, drawn here, and then the icons (5.1, 5.4)",
        [=, this] { SendMessageW(wnd_, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(view_), BN_CLICKED), LPARAM(view_)); },
        [=, this] {
            if (view() != LV_VIEW_DETAILS || !drawsRows() || windowText(view_) != L"\uE8A9") return false;
            SendMessageW(wnd_, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(view_), BN_CLICKED), LPARAM(view_));
            return view() == LV_VIEW_ICON && windowText(view_) == L"\uE8FD";
        });
    add(L"Ctrl+Shift+6 shows the details again (5.4)", [=, this] { selfTestKey('6', true, true); },
        [=, this] {
            return view() == LV_VIEW_DETAILS && drawsRows() && windowText(view_) == L"\uE8A9" &&
                   message() == L"Details; Ctrl+Shift+3 shows icons";
        });
    // From This PC: from a folder nearby, the old watch would still see the change through a parent's timestamp.
    add(L"(open This PC, so the next folder is not watched yet)", [=, this] { open(L"", Nav::New); }, [=, this] { return at(L""); });
    auto bigRead = std::make_shared<bool>(false);   // the read was in before the file came
    add(L"a file created while the folder is still being read shows up by itself",
        [=, this] {
            open(path(L"big"), Nav::New);   // 10,000 files: read on a worker thread, to the end
            MSG m;
            ULONGLONG start = GetTickCount64();   // its result waits in the queue: this thread doesn't take it yet
            while (!(*bigRead = PeekMessageW(&m, wnd_, WM_APP_LOADED, WM_APP_LOADED, PM_NOREMOVE)) &&
                   GetTickCount64() - start < 5000)
                Sleep(5);
            if (!*bigRead) selfTest_->note = L"the read was not in after 5 s: nothing to test";
            writeFile(path(L"big\\aaa late.dat"));   // too late for the read, too early for the folder watch
            Sleep(600);                              // and Windows reports the file to no one meanwhile
        },
        [=, this] { return *bigRead && at(path(L"big")) && listed(L"aaa late.dat"); });
    add(L"(remove that file too)", [=, this] { DeleteFileW(path(L"big\\aaa late.dat").c_str()); refresh(); },
        [=, this] { return idle() && !listed(L"aaa late.dat"); });
    // Windows still told the watch of that file, made just before it was set up. Without a notice, the folder's own
    // time compared once the watch is there tells of a change during the read (4.5). Played by the test: a read of the
    // folder shown that says it began before the folder's last change. Another read follows it, asked for by that read
    // itself: first the folder is quiet, the notice of the file just removed read.
    add(L"(the folder quiet: no refresh asked for in a second)", nullptr,
        [=, this] { return GetTickCount64() - selfTest_->startTick >= 1000 && idle() && !refreshQueued_; });
    auto readsAfter = std::make_shared<std::pair<int, bool>>();   // reads by then, and whether one was asked for
    add(L"a read that began before the folder's last change is followed by another (4.5)",
        [=, this] {
            Listing olderRead = listFolder(tab().path, true);
            olderRead.written = {};   // the folder's time as the read began: older than it is now
            sortItems(olderRead.items, list_.sortKey(), list_.sortAscending());
            olderRead.sorted = {list_.sortKey(), list_.sortAscending()};
            pending_ = {++generation_, Nav::Refresh, {}, tab().id, {}, {}};
            onLoaded(std::move(olderRead), pending_.generation);
            *readsAfter = {loadsDone_, refreshQueued_};
        },
        [=, this] { return readsAfter->second && idle() && loadsDone_ > readsAfter->first; });
    // Shown by a tab switch, This PC must get its own watch and the folder shown before must lose its, with a refresh
    // only that watch asked for: a change there would reload This PC for nothing, and This PC's own changes would go
    // unseen (4.5).
    auto tabLoads = std::make_shared<int>(0);   // loads done before the step's act
    add(L"a refresh only the old folder's watch asked for goes with that watch: This PC loads once (4.5)",
        [=, this] {
            *tabLoads = loadsDone_;
            onFolderChanged({});   // stands in for a change reported just before the switch
            newTab(L"", true);
        },
        [=, this] {
            selfTest_->note = std::to_wstring(loadsDone_ - *tabLoads) + L" load(s)";
            return at(L"") && !refreshQueued_ && loadsDone_ == *tabLoads + 1 && tabs_.size() == 2 && active_ == 1;
        });
    auto unwatched = std::make_shared<int>(0);   // loads done before the change
    add(L"switching to a This PC tab drops the other tab's watch: a change in that folder reloads nothing (4.5)",
        [=, this] { *unwatched = loadsDone_; writeFile(path(L"big\\zz unwatched.dat")); },
        [=, this] {
            selfTest_->note = std::to_wstring(loadsDone_ - *unwatched) + L" reload(s)";
            // The watch itself, as 0.8 s of nothing alone would pass a watch kept by mistake: Windows can take over a
            // second to report the change.
            return GetTickCount64() - selfTest_->startTick >= 800 && loadsDone_ == *unwatched && !refreshQueued_ &&
                   watch_.watches(L"") && !watch_.watches(path(L"big"));
        });
    add(L"(remove that file and close the tab)",
        [=, this] { DeleteFileW(path(L"big\\zz unwatched.dat").c_str()); closeTab(1); },
        [=, this] { return at(path(L"big")) && tabs_.size() == 1 && !listed(L"zz unwatched.dat"); });
    // Any other refresh stays: This PC lists the drives.
    add(L"a drive that comes while This PC is being read gets This PC read again (4.5)",
        [=, this] {
            *tabLoads = loadsDone_;
            onFolderChanged({});   // a change the old watch reported first: the drive's refresh is still kept
            newTab(L"", true);
            volumeChange(DBT_DEVICEARRIVAL);   // before it lands
        },
        [=, this] {
            selfTest_->note = std::to_wstring(loadsDone_ - *tabLoads) + L" load(s)";
            return at(L"") && !refreshQueued_ && loadsDone_ == *tabLoads + 2 && tabs_.size() == 2 && active_ == 1;
        });
    add(L"(close that tab)", [=, this] { closeTab(1); }, [=, this] { return at(path(L"big")) && tabs_.size() == 1; });
    // A switch empties the list, so the list can't say which folder the watch is on: the watch says it.
    add(L"a tab switch that another move overtakes still moves the watch to the folder shown (4.5)",
        [=, this] {
            newTab(path(L"big"), true);   // the move below overtakes its read
            open(L"", Nav::New);
        },
        [=, this] { return at(L"") && tabs_.size() == 2 && active_ == 1 && watch_.watches(L""); });
    add(L"(close that tab too)", [=, this] { closeTab(1); },
        [=, this] { return at(path(L"big")) && tabs_.size() == 1; });
    // The old watch also watched the folder above its own, for that folder going: what it saw there still counts.
    add(L"going up keeps a refresh the old watch asked for: it watched the folder above too (4.5)",
        [=, this] {
            *tabLoads = loadsDone_;
            onFolderChanged({});   // stands in for a folder next to big going, which big's watch reports
            open(dir, Nav::New);
        },
        [=, this] {   // the move's read and the kept refresh; a refresh asked for before, late on a busy PC, may add one
            selfTest_->note = std::to_wstring(loadsDone_ - *tabLoads) + L" load(s)";
            return at(dir) && !refreshQueued_ && loadsDone_ >= *tabLoads + 2;
        });
    add(L"(back into big)", [=, this] { open(path(L"big"), Nav::New); }, [=, this] { return at(path(L"big")); });
    // The switch emptied the list at once: a move that takes over and fails must not leave it empty.
    add(L"a tab switch overtaken by a move that fails still shows the tab's folder, and why the move failed (4.2)",
        [=, this] {
            newTab(path(L"sub"), true);   // the move below overtakes its read
            open(path(L"no such folder"), Nav::New);
        },
        [=, this] {
            return idle() && tabs_.size() == 2 && active_ == 1 && samePath(list_.dir(), path(L"sub")) &&
                   watch_.watches(path(L"sub")) && statusHas(L"no such folder");
        });
    add(L"(close that tab)", [=, this] { closeTab(1); }, [=, this] { return at(path(L"big")) && tabs_.size() == 1; });
    // The tab comes back as the switch would have shown it: the scroll exactly, not moved to the focused file.
    add(L"(a second tab on big)", [=, this] { newTab(path(L"big"), true); },
        [=, this] { return at(path(L"big")) && tabs_.size() == 2 && active_ == 1; });
    add(L"(it focuses a file, is scrolled away from it, and is left for the first tab)",
        [=, this] {
            focusRow(L"item 5000.dat");
            list_.scrollToRow(100);   // as with the mouse wheel
            top = list_.topRow();
            switchTab(0);
        },
        [=, this] { return idle() && active_ == 0; });
    add(L"a tab whose switch a failed move overtakes comes back with its selection and scroll position (4.6)",
        [=, this] {
            switchTab(1);
            open(path(L"no such folder"), Nav::New);
        },
        [=, this] {
            return idle() && active_ == 1 && list_.shows(path(L"big")) && list_.focusedName() == L"item 5000.dat" &&
                   list_.topRow() == top;
        });
    add(L"(close that tab)", [=, this] { closeTab(1); }, [=, this] { return at(path(L"big")) && tabs_.size() == 1; });
    // An emptied list shows no folder, not This PC: a This PC tab left meanwhile keeps what it remembered.
    auto drive = std::make_shared<std::wstring>();
    add(L"(a This PC tab)", [=, this] { newTab(L"", true); },
        [=, this] { return at(L"") && active_ == 1 && list_.count() > 0; });
    add(L"(its last drive selected, remembered as the tab is left and shown again)",
        [=, this] {
            SetFocus(list_.hwnd());
            *drive = list_.at(list_.count() - 1).name;   // not the first row, which takes the focus by itself
            list_.select({*drive}, *drive);
            switchTab(0);
            switchTab(1);
        },
        [=, this] { return at(L"") && active_ == 1 && list_.focusedName() == *drive; });
    add(L"a This PC tab left while its list is emptied keeps its selection (4.6)",
        [=, this] {
            list_.clear();   // as while a tab switch's read is out
            switchTab(0);
            switchTab(1);
        },
        [=, this] { return at(L"") && active_ == 1 && list_.focusedName() == *drive; });
    add(L"(close that tab too)", [=, this] { closeTab(1); },
        [=, this] { return at(path(L"big")) && tabs_.size() == 1; });
    // On a share that is off, a read of the tab's folder waits 20-40 s. A move that overtakes a tab switch lets the
    // switch's read go on, and the tab shows what it finds as soon as it is back: the folder is not read a second time
    // (4.2). A read still out is stood in for by its number, so the test needs no network.
    constexpr UINT kStuckRead = 0xFFFFFFFF;   // no real read gets this number
    auto reads = std::make_shared<UINT>(0);
    auto saidAgain = std::make_shared<bool>(false);   // the move's error, back in the status bar with the folder
    // To the second tab, and at once on to another folder (most often one that is not there), while the switch's read
    // is still out.
    auto overtake = [=, this](const wchar_t* to) {
        switchTab(1);
        open(path(to), Nav::New);
        // The real read comes back as one replaced, and is dropped.
        if (kept_.generation) kept_.generation = kStuckRead;
    };
    // The stuck read comes back: sub, or the error it ran into; `changed`: sub changed while it was read.
    auto readBack = [=, this](DWORD error, bool changed = false) {
        Listing found;
        found.path = path(L"sub");
        found.written = changed ? FILETIME{} : folderWritten(found.path);
        found.error = error;
        onLoaded(std::move(found), kStuckRead);
    };
    auto moveDone = [this] { return !pending_.generation; };   // the move failed: only the switch's read is out
    // The first tab, which the steps switch away from and back to, shows the test folder: quick to read each time.
    backHome(L"(the first tab on the test folder)");
    add(L"(a second tab on sub)", [=, this] { newTab(path(L"sub"), true); },
        [=, this] { return at(path(L"sub")) && tabs_.size() == 2 && active_ == 1; });
    firstTab();
    add(L"a failed move after a tab switch reads the tab's folder no second time: the switch's read is shown (4.2)",
        [=, this] {
            *reads = generation_;
            switchTab(1);
            open(path(L"missing zero"), Nav::New);
        },
        [=, this] {
            selfTest_->note = std::to_wstring(generation_ - *reads) + L" read(s)";
            return idle() && active_ == 1 && list_.shows(path(L"sub")) && statusHas(L"missing zero") &&
                   generation_ == *reads + 2;
        });
    firstTab();
    add(L"a switch's read that is back while the move is still out shows the tab's folder at once (4.2)",
        [=, this] {
            *reads = generation_;
            overtake(L"missing one");
            readBack(0);
            selfTest_->note = list_.shows(path(L"sub")) && loading() ? L"shown at once" : L"held back";
        },
        [=, this] {
            return selfTest_->note == L"shown at once" && idle() && active_ == 1 && list_.shows(path(L"sub")) &&
                   statusHas(L"missing one") && generation_ == *reads + 2;
        });
    firstTab();
    // A chosen Home whose start read fails while a move is still out gives way to the move, not to the user folder,
    // which would drop it (5.10).
    add(L"a chosen Home that can't be read as the window starts leaves a move made meanwhile to go on (5.10)",
        [=, this] {
            chosenHome_ = path(L"sub");
            homeStarting_ = true;
            overtake(L"sub");
            readBack(ERROR_BAD_NETPATH);
            chosenHome_ = dir;   // the test folder Home again
        },
        [=, this] { return at(path(L"sub")) && active_ == 1 && !tab().unavailable; });
    firstTab();
    add(L"a failed move while the switch's read is still out leaves the tab waiting for it, reading no more (4.2)",
        [=, this] {
            *reads = generation_;
            overtake(L"missing two");
        },
        [=, this] {
            selfTest_->note = std::to_wstring(generation_ - *reads) + L" read(s)";
            return loading() && moveDone() && statusHas(L"Loading") && !list_.shows(path(L"sub")) &&
                   generation_ == *reads + 2;
        });
    add(L"...and a refresh asked for meanwhile waits for it, reading nothing beside it (4.2)",
        [=, this] {
            *reads = generation_;
            queueRefresh(std::nullopt);   // a drive came or went: for whichever folder the tab comes to show
        },
        [=, this] {
            selfTest_->note = std::to_wstring(generation_ - *reads) + L" read(s)";
            // 0.8 s of nothing (the refresh tries every 400 ms).
            return GetTickCount64() - selfTest_->startTick >= 800 && refreshQueued_ && generation_ == *reads &&
                   statusHas(L"Loading");
        }).whileLoading = true;
    add(L"...and once that read is back, the tab shows it with the move's error, then the refresh reads it (4.2)",
        [=, this] {
            SetWindowTextW(address_, L"missing tw");   // as if the user were fixing what they typed (5.3)
            readBack(0);
            *saidAgain = statusHas(L"missing two");   // now: a slow refresh's "Loading..." may take its place
        },
        [=, this] {
            selfTest_->note = std::to_wstring(generation_ - *reads) + L" read(s)";
            return *saidAgain && idle() && list_.shows(path(L"sub")) && !refreshQueued_ && generation_ == *reads + 1 &&
                   windowText(address_) == L"missing tw";
        }).whileLoading = true;
    // What the status bar says after the error stays: "Loading..." gives back what it took the place of.
    firstTab();
    add(L"(a failed move overtakes the switch while its read is still out)", [=, this] { overtake(L"missing three"); },
        [=, this] { return loading() && moveDone() && statusHas(L"Loading"); });
    add(L"a message shown while the tab waits for its switch's read stays once the folder is back (4.2)",
        [=, this] {
            setMessage(L"a newer message");
            readBack(0);
        },
        [=, this] { return idle() && list_.shows(path(L"sub")) && statusHas(L"a newer message"); })
        .whileLoading = true;
    firstTab();
    add(L"(a failed move overtakes the switch while its read is still out, again)",
        [=, this] { overtake(L"missing four"); }, [=, this] { return loading() && moveDone(); });
    add(L"...and a message \"Loading...\" took the place of while it waited comes back with the folder (4.2)",
        [=, this] {
            setMessage(L"a newer message");
            SendMessageW(wnd_, WM_TIMER, kLoadingTimer, 0);   // as if the read took 250 ms more
            readBack(0);
        },
        [=, this] { return idle() && list_.shows(path(L"sub")) && statusHas(L"a newer message"); })
        .whileLoading = true;
    // A read that comes back with an error has its answer: the folder is not available (4.3), no second read.
    firstTab();
    add(L"(a failed move overtakes the switch while its read is still out, once more)",
        [=, this] { overtake(L"missing five"); }, [=, this] { return loading() && moveDone(); });
    add(L"...and if that read comes back with an error, the tab is not available at once (4.3)",
        [=, this] {
            *reads = generation_;
            SetWindowTextW(address_, L"missing fiv");   // as if the user were fixing what they typed (5.3)
            readBack(ERROR_BAD_NETPATH);   // what a share that is off answers in the end
        },
        [=, this] {
            selfTest_->note = std::to_wstring(generation_ - *reads) + L" read(s)";
            return !loading() && generation_ == *reads && tab().unavailable && statusHas(L"is not available") &&
                   windowText(address_) == L"missing fiv";
        }).whileLoading = true;
    add(L"(F5 shows it again)", [=, this] { refresh(); }, [=, this] { return idle() && list_.shows(path(L"sub")); });
    // A move that lands after the switch's read was shown goes on from the tab's folder, as from any other.
    firstTab();
    add(L"a move that lands after the switch's read was shown goes on from the tab's folder (4.2)",
        [=, this] {
            overtake(L"big");
            readBack(0);   // the move is still out
        },
        [=, this] {
            const std::vector<std::wstring>& back = tab().back;
            return at(path(L"big")) && active_ == 1 && !back.empty() && samePath(back.back(), path(L"sub"));
        });
    // A change the switch's read saw is about the tab's folder, as one the watch sees: the move's folder is not read
    // again for it (4.5).
    firstTab();
    add(L"...and a change seen by the switch's read is not read again in the move's folder (4.5)",
        [=, this] {
            *reads = generation_;
            overtake(L"big");
            readBack(0, true);
        },
        [=, this] { return at(path(L"big")) && active_ == 1 && !refreshQueued_ && generation_ == *reads + 2; });
    // The move's own hint, said once it lands (5.3), is still to come when the switch's read fails before it.
    firstTab();
    add(L"a hint of the move waits for it when the switch's read fails first (5.4)",
        [=, this] {
            overtake(L"sub");
            lateHint_ = L"the move's own hint";
            readBack(ERROR_BAD_NETPATH);   // the move is still out
        },
        [=, this] { return at(path(L"sub")) && active_ == 1 && statusHas(L"the move's own hint"); });
    // A tab made on a file shows the file's folder (5.10), unless a move took over from its read: the move decides.
    firstTab();
    add(L"a tab made on a file goes where a move that overtook its read goes, not to the file's folder (4.2)",
        [=, this] {
            tabs_[1].path = path(L"file1.txt");   // as qoqdir with a file makes it
            overtake(L"big");
            Listing found;
            found.path = dir;   // what its read brings back: the file's folder
            found.written = folderWritten(dir);
            found.file = L"file1.txt";
            onLoaded(std::move(found), kStuckRead);   // the move is still out
        },
        [=, this] { return at(path(L"big")) && active_ == 1; });
    add(L"(close that tab)", [=, this] { closeTab(1); }, oneTabHome);
    // A refresh a move replaced goes with the move: if the move fails, the refresh is asked for again (4.5).
    add(L"a refresh that a failed move replaced is asked for again",
        [=, this] {
            *reads = generation_;
            refresh();
            open(path(L"missing six"), Nav::New);
        },
        [=, this] { return idle() && !refreshQueued_ && generation_ == *reads + 3; });
    // Another program can replace the tab's folder with a file. The folder that file is in is another folder, so it
    // starts unfiltered (5.4). Stood in for by what the read would bring back: a folder that is shown can't be removed
    // and made again at once while its watch holds it.
    add(L"(on to sub)", [=, this] { open(path(L"sub"), Nav::New); }, [=, this] { return at(path(L"sub")); });
    add(L"a refresh that finds a file in its folder's place shows the folder that file is in, unfiltered (4.3)",
        [=, this] {
            SetWindowTextW(filter_, L"nothing like it");
            refresh();
            pending_.generation = kStuckRead;   // the real read comes back as one replaced, and is dropped
            onLoaded(listTabFolder(path(L"file1.txt"), true), kStuckRead);
        },
        [=, this] {
            selfTest_->note = L"filter \"" + windowText(filter_) + L"\"";
            return at(dir) && windowText(filter_).empty() &&
                   list_.selectedNames() == std::vector<std::wstring>{L"file1.txt"};
        });
    add(L"(back into big)", [=, this] { open(path(L"big"), Nav::New); }, [=, this] { return at(path(L"big")); });

    // Timed the first time only: copied again (another program took the clipboard meanwhile), the files are warm.
    auto copyTimed = std::make_shared<bool>(false);
    add(L"copies 10,000 selected files to the clipboard",
        [=, this] {
            list_.selectAll();
            t0 = nowMs();
            copyToClipboard(wnd_, list_.dir(), list_.selectedItems(), false);
            if (!std::exchange(*copyTimed, true)) keyMs = nowMs() - t0;
            selfTest_->note = L"copy " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [=, this] { return clipboardFiles().size() == 10000 && keyMs < 6000; }).copies = true;   // 4.7: under 3 s, margin
    // Files that exist only in the list, all selected: a copy that asked the disk about each one would find nothing.
    auto showGhosts = [=, this] {
        Listing l;
        l.path = path(L"big");
        for (int i = 0; i < 3; ++i) {
            Item it;
            it.name = L"ghost " + std::to_wstring(i) + L".dat";
            it.attrs = FILE_ATTRIBUTE_ARCHIVE;   // as FindFirstFile reports a plain file
            l.items.push_back(it);
        }
        list_.setListing(std::move(l));
        list_.selectAll();
    };
    add(L"copying takes the files from the list, not from the disk",
        [=, this] {
            showGhosts();
            copyToClipboard(wnd_, list_.dir(), list_.selectedItems(), false);
        },
        [=, this] { return clipboardFiles().size() == 3; }).copies = true;
    // Another thread holds the clipboard open, as a clipboard manager or a remote desktop can. It waits its turn:
    // other programs read the clipboard after each copy, and the files copied above come from this window, so it
    // tries again until it has the clipboard, while the window goes on answering between steps. It opens it with
    // a window of its own: held with no window, the clipboard also opens for any program that asks with none, and
    // that program's close frees it.
    struct ClipboardHolder {
        std::atomic<HWND> window = nullptr;   // its window, while it holds the clipboard
        std::atomic<int> tries = 0;
        HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ~ClipboardHolder() { CloseHandle(release); }
    };
    auto holder = std::make_shared<ClipboardHolder>();
    auto holdClipboard = [holder] {
        ResetEvent(holder->release);
        holder->tries = 0;
        std::thread([holder] {   // its own reference: the thread can outlast the steps
            // A message-only window: never shown, and destroyed with the thread.
            HWND w = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
            if (!w) return;
            for (ULONGLONG end = GetTickCount64() + 4000;; Sleep(10)) {
                ++holder->tries;
                if (OpenClipboard(w)) break;
                if (GetTickCount64() > end) return;
            }
            holder->window = w;
            WaitForSingleObject(holder->release, 10000);
            CloseClipboard();
            holder->window = nullptr;
        }).detach();
    };
    auto heldNow = [=, this] {
        selfTest_->note = std::to_wstring(holder->tries.load()) + L" try(s)";
        return holder->window.load() != nullptr;
    };
    add(L"(another thread takes the clipboard and keeps it open)", holdClipboard, heldNow);
    add(L"a Ctrl+C that cannot reach the clipboard says so, not \"copied\" (another program holds it open)",
        [=, this] {
            // Selected again and read at once: a refresh in between would replace the files or clear the message.
            showGhosts();
            setMessage(L"");
            SetFocus(list_.hwnd());
            HWND w = holder->window;
            if (w && GetOpenClipboardWindow() == w) {
                selfTestKey('C', true);
                selfTest_->note = L"status: " + statusMessage();
            } else {
                selfTest_->note = L"the test's hold was gone before the key press";   // no status: the check fails
            }
            SetEvent(holder->release);
            while (holder->window) Sleep(1);   // free again for the steps after this one
        },
        [=, this] {
            return selfTest_->note.find(L"copied") == std::wstring::npos &&
                   selfTest_->note.find(L"clipboard") != std::wstring::npos;
        });
    // The other keys that use the clipboard, held again: each answers at once and says why, Ctrl+V too, which hands
    // Windows' paste nothing then: it would try to open the clipboard for a good part of a second, on the window's
    // thread, and then do nothing without a word (4.1, 4.4). The folder shown keeps exactly what it had on disk.
    add(L"(it takes the clipboard again)", holdClipboard, heldNow);
    auto heldKeys = std::make_shared<bool>(false);   // every key said why, at once, with the clipboard still held
    auto bigBefore = std::make_shared<size_t>(0);     // what the folder shown holds on disk
    add(L"Ctrl+V, Ctrl+X and Ctrl+Shift+C with the clipboard held each answer at once and say why, and Ctrl+V pastes "
        L"nothing (4.1, 4.4)",
        [=, this] {
            *heldKeys = true;
            *bigBefore = listFolder(path(L"big"), true).items.size();
            selfTest_->note.clear();
            struct Press { const wchar_t* name; WPARAM vk; bool shift; };
            for (Press k : {Press{L"Ctrl+V", 'V', false}, Press{L"Ctrl+X", 'X', false},
                            Press{L"Ctrl+Shift+C", 'C', true}}) {
                showGhosts();
                setMessage(L"");
                SetFocus(list_.hwnd());
                HWND w = holder->window;
                bool held = w && GetOpenClipboardWindow() == w;
                if (!held) {   // a paste could then reach the clipboard, which holds files that exist only in the list
                    *heldKeys = false;
                    selfTest_->note += std::wstring(selfTest_->note.empty() ? L"" : L"; ") + k.name + L" not pressed: "
                                       L"the test's hold was gone";
                    continue;
                }
                double start = nowMs();
                selfTestKey(k.vk, true, k.shift);
                int ms = int(nowMs() - start);
                std::wstring said = statusMessage();
                *heldKeys = *heldKeys && ms < 100 && said.find(L"clipboard") != std::wstring::npos;
                selfTest_->note += std::wstring(selfTest_->note.empty() ? L"" : L"; ") + k.name + L" " +
                                   std::to_wstring(ms) + L" ms, '" + said + L"'";
            }
            SetEvent(holder->release);
            while (holder->window) Sleep(1);   // free again for the steps after this one
        },
        [=, this] { return *heldKeys && listFolder(path(L"big"), true).items.size() == *bigBefore; });
    // 5.8: Open in new window starts this exe on the folder, a title bar down and right of this window. A start would
    // show a window, which the self-test never does: it checks what would be started.
    add(L"Open in new window starts Qoqdir on the folder, a title bar down and right of this window (5.8)", nullptr,
        [=, this] {
            NewWindow w = newWindow(dir);
            std::vector<std::wstring> args = commandLineWords(w.commandLine);
            std::wstring exe = exePath();
            bool started = args.size() == 2 && samePath(args[0], exe) && samePath(w.exe, exe) &&
                           parseCommandLine({args[1]}).folders == std::vector<std::wstring>{dir};
            RECT r{};
            GetWindowRect(wnd_, &r);
            MONITORINFO mi{};
            mi.cbSize = sizeof mi;
            GetMonitorInfoW(MonitorFromWindow(wnd_, MONITOR_DEFAULTTONEAREST), &mi);
            int dx = w.place.left - r.left, dy = w.place.top - r.top;
            bool moved = (dx > 0 && dx == dy) || (w.place.left == mi.rcWork.left && w.place.top == mi.rcWork.top);
            bool sameSize = w.place.right - w.place.left == r.right - r.left &&
                            w.place.bottom - w.place.top == r.bottom - r.top;
            return started && moved && sameSize && !w.maximized;
        });
    // The same for Ctrl+` (5.3): what it would start, and in which folder. The key itself is checked by hand.
    add(L"Ctrl+` would start Windows Terminal (or cmd where it isn't installed) in the folder shown (5.3)",
        [=, this] { open(dir, Nav::New); },
        [=, this] {
            if (!at(dir)) return false;
            std::optional<Terminal> term = terminalProgram();
            std::optional<std::wstring> wt = commandProgram(L"wt");
            // The name only: the path of wt.exe has the user name in it.
            selfTest_->note = term ? leafName(term->program) : L"(none)";
            auto isCmd = [](const std::wstring& exe) {
                return exe.size() > 8 && _wcsicmp(exe.substr(exe.size() - 8).c_str(), L"\\cmd.exe") == 0;
            };
            bool program = term && (wt ? term->program == *wt && term->args == L"-d ."
                                       : isCmd(term->program) && term->args.empty());
            return program && samePath(terminalFolder(), dir);
        });
    add(L"(on This PC, in the home folder)", [=, this] { open(L"", Nav::New); },
        [=, this] { return at(L"") && samePath(terminalFolder(), knownFolder(FOLDERID_Profile)); });
    backHome(L"(back to the test folder)");
    // What Windows really starts, with no window to show: this exe under another name (launchProbe).
    std::wstring said = path(kProbe) + L".said";
    add(L"(a program to start)",
        [=, this] {
            CopyFileW(exePath().c_str(), path(kProbe).c_str(), FALSE);
            refresh();
        },
        [=, this] { return idle() && listed(kProbe); });
    add(L"Enter on a program starts it, in its own folder",
        [=, this] {
            focusRow(kProbe);
            selfTestKey(VK_RETURN);
        },
        [=, this] { return fileText(said).starts_with(toUtf8(dir) + "\n"); }, 20000);
    // Windows' menu starts a program in the working folder it is told, else in Qoqdir's own, System32 (main): told the
    // items' folder, the program works there, as one Enter starts does and as in Explorer (5.8).
    add(L"Open on a program's menu starts it in its own folder too, as Enter does (5.8)",
        [=, this] {
            DeleteFileW(said.c_str());
            invokeVerb(wnd_, itemMenu(wnd_, path(kProbe)).get(), "open", dir);
        },
        [=, this] {
            std::string text = fileText(said), first = text.substr(0, text.find('\n'));
            selfTest_->note = text.empty() ? L"" : L"started in " + std::wstring(first.begin(), first.end());
            return text.starts_with(toUtf8(dir) + "\n");
        }, 20000);
    // A program's bookmark: arrowing onto it in the tree starts nothing, so Enter has to (5.5).
    add(L"(a bookmark of that program)", [=, this] { makeShortcut(path(L"Bookmarks\\probe.lnk"), path(kProbe)); },
        [=] { return bookmarkNodes() == L"one,two,probe,sub"; });
    auto probeNode = [=, this] {
        HWND tv = tree_.hwnd();
        return TreeView_GetNextSibling(tv, TreeView_GetNextSibling(tv, one()));
    };
    // Arrowing onto it starts nothing and opens nothing: a program's bookmark needs Enter, a click or the menu. Shown
    // from `sub`, as the program's own folder is the test folder.
    add(L"(sub)", [=, this] { open(path(L"sub"), Nav::New); }, [=, this] { return at(path(L"sub")); });
    add(L"arrowing onto a program's bookmark in the tree starts nothing and leaves the folder shown (5.6)",
        [=, this] {
            DeleteFileW(said.c_str());
            HWND tv = tree_.hwnd();
            TreeView_SelectItem(tv, TreeView_GetNextSibling(tv, probeNode()));   // the one after it, chosen in code
            SendMessageW(tv, WM_KEYDOWN, VK_UP, 0);   // onto it, as the user would
        },
        [=, this] {
            return GetTickCount64() - selfTest_->startTick >= 3000 && fileText(said).empty() && at(path(L"sub")) &&
                   TreeView_GetSelection(tree_.hwnd()) == probeNode();
        }, 10000);
    backHome(L"(back to the test folder)");
    // A drag held over a closed folder in the tree opens it after 0.7 s. A bookmark shortcut has no subfolders: its
    // .lnk is not read as a folder (5.5). Asked again and again, as Windows asks during a drag; held a second there.
    auto litAt = std::make_shared<ULONGLONG>(0);
    auto sawRead = std::make_shared<bool>(false);
    add(L"a drag held over a program's bookmark in the tree reads nothing there (5.5)",
        [=] {
            *litAt = 0;
            *sawRead = false;
        },
        [=, this] {
            HWND tv = tree_.hwnd();
            RECT r{};
            TreeView_EnsureVisible(tv, probeNode());
            TreeView_GetItemRect(tv, probeNode(), &r, TRUE);
            POINT pt{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
            ClientToScreen(tv, &pt);
            tree_.dropTarget(&pt);
            if (TreeView_GetDropHilight(tv) != probeNode()) return false;   // not over it yet: Bookmarks were refreshed
            if (!*litAt) *litAt = GetTickCount64();
            *sawRead = *sawRead || tree_.nodes_.at(probeNode()).read != 0;
            if (GetTickCount64() - *litAt < 1000) return false;
            tree_.dropTarget(nullptr);
            selfTest_->note = *sawRead ? L"read" : L"no read";
            return !*sawRead;
        });
    // A middle-click opens a folder in a new tab, as in the list; it is no way to start a program (5.5).
    auto tabsThen = std::make_shared<size_t>(0);
    add(L"a middle-click on a program's bookmark in the tree starts nothing and opens no tab (5.6)",
        [=, this] {
            DeleteFileW(said.c_str());
            *tabsThen = tabs_.size();
            HWND tv = tree_.hwnd();
            HTREEITEM probe = TreeView_GetNextSibling(tv, TreeView_GetNextSibling(tv, one()));
            TreeView_EnsureVisible(tv, probe);
            RECT r{};
            if (!probe || !TreeView_GetItemRect(tv, probe, &r, TRUE)) *tabsThen = 0;   // no row to click: a fail
            SendMessageW(tv, WM_MBUTTONUP, 0, MAKELPARAM((r.left + r.right) / 2, (r.top + r.bottom) / 2));
        },
        [=, this] {
            return GetTickCount64() - selfTest_->startTick >= 3000 && tabs_.size() == *tabsThen && at(dir) &&
                   !exists(said);
        },
        10000);
    add(L"Enter on a program's bookmark in the tree starts it (5.5)",
        [=, this] {
            DeleteFileW(said.c_str());
            HWND tv = tree_.hwnd();
            TreeView_SelectItem(tv, TreeView_GetNextSibling(tv, TreeView_GetNextSibling(tv, one())));
            SetFocus(tv);
            selfTestKey(VK_RETURN);
        },
        [=, this] { return !fileText(said).empty(); }, 20000);
    add(L"(remove that bookmark)", [=, this] { DeleteFileW(path(L"Bookmarks\\probe.lnk").c_str()); },
        [=] { return bookmarkNodes() == L"one,two,sub"; });
    // A program's bookmark starts here, not by Windows, and gets what Windows gives it (5.6): the folder (the
    // shortcut's own when it names none, not the program's: so they are in sub), the arguments and Start in with their
    // %VARS%, the window state (an odd one as a normal one), hotkey, monitor, error mode, environment and the shortcut.
    // What Windows gives it is asked of Windows first, as openFile asks it.
    const std::wstring sub = path(L"sub"), lnkA = path(L"sub\\args probe.lnk"), lnkB = path(L"sub\\in probe.lnk");
    auto windowsSaid = std::make_shared<std::string>();
    auto started = std::make_shared<bool>(false);
    auto startsAsWindows = [&](const std::wstring& lnk, const LinkFields& fields, const std::wstring& what) {
        add(L"(a shortcut to the program " + what + L", started by Windows)",
            [=, this] {
                DeleteFileW(said.c_str());
                makeShortcut(lnk, path(kProbe), fields);
                SHELLEXECUTEINFOW sei{};
                sei.cbSize = sizeof sei;
                sei.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
                sei.hwnd = wnd_;
                sei.lpFile = lnk.c_str();
                sei.lpDirectory = sub.c_str();
                sei.nShow = SW_SHOWNORMAL;
                ShellExecuteExW(&sei);
            },
            [=] { return !(*windowsSaid = fileText(said)).empty(); }, 20000);   // written whole, unshared
        add(L"a program's shortcut " + what + L" starts as Windows starts it (5.6)",
            [=, this] {
                DeleteFileW(said.c_str());
                *started = startProgram(wnd_, lnk);
            },
            [=, this] {
                std::string text = fileText(said);
                bool same = !text.empty() && text == *windowsSaid;
                auto differs = std::mismatch(text.begin(), text.end(), windowsSaid->begin(), windowsSaid->end()).first;
                std::wstring line = L"line " + std::to_wstring(1 + std::count(text.begin(), differs, '\n'));
                selfTest_->note = !*started ? L"not started here" : same || text.empty() ? L"" : line + L" differs";
                return *started && same;
            }, 20000);
    };
    startsAsWindows(lnkA,
                    {.args = L"a \"b c\" %OS% 100%", .show = SW_SHOWMINNOACTIVE,
                     .hotkey = MAKEWORD('Q', HOTKEYF_CONTROL | HOTKEYF_ALT | HOTKEYF_SHIFT)},
                    L"with arguments, a hotkey and Run minimized");
    startsAsWindows(lnkB, {.in = L"%SystemRoot%", .show = SW_SHOWMINIMIZED},
                    L"with a Start in and an odd window state");
    // Windows checks a shortcut or program marked as downloaded before it opens it, and asks before it starts one as
    // administrator: none is started here. Each mark goes at once (and again, should anything have held it), as Windows
    // would ask about it at any later start.
    add(L"a program's shortcut is left to Windows when it or its program is marked as downloaded, or it runs as "
        L"administrator (5.6)",
        [=, this] {
            DeleteFileW(said.c_str());
            *started = false;
            for (const std::wstring& file : {lnkA, path(kProbe)}) {
                std::wstring mark = file + L":Zone.Identifier";
                writeFile(mark, "[ZoneTransfer]\r\nZoneId=3\r\n");
                *started = startProgram(wnd_, lnkA) || *started;
                DeleteFileW(mark.c_str());
            }
            makeShortcut(lnkA, path(kProbe), {.flags = SLDF_RUNAS_USER});
            *started = startProgram(wnd_, lnkA) || *started;
        },
        [=] {
            bool marked = false;
            for (const std::wstring& file : {lnkA, path(kProbe)}) {
                DeleteFileW((file + L":Zone.Identifier").c_str());
                marked = marked || exists(file + L":Zone.Identifier");
            }
            return !marked && !*started && fileText(said).empty();
        });
    add(L"(remove those shortcuts)",
        [=] {
            DeleteFileW(lnkA.c_str());
            DeleteFileW(lnkB.c_str());
        },
        [=] {   // again, while Windows still held one it opened
            DeleteFileW(lnkA.c_str());
            DeleteFileW(lnkB.c_str());
            return !exists(lnkA) && !exists(lnkB);
        });
    add(L"a terminal starts with its arguments, in the folder asked for (5.3)",
        [=, this] {
            DeleteFileW(said.c_str());
            startTerminal(wnd_, Terminal{path(kProbe), L"-d ."}, path(L"sub"));
        },
        [=, this] {
            std::string text = fileText(said);
            return text.starts_with(toUtf8(path(L"sub")) + "\n") && text.ends_with(" -d .");
        }, 20000);
    // Windows reads each of these as the program's plain name, and looks in the folder first.
    auto strayRan = std::make_shared<bool>(false);
    add(L"a program's name typed in quotes, or with a space or a period after it, is not taken from the folder shown "
        L"(5.3)",
        [=, this] {
            DeleteFileW(said.c_str());
            std::wstring name = kProbe;
            for (const std::wstring& typed : {name + L" ", name + L".", name + L" .", L'"' + name + L'"'})
                *strayRan = runCommand(wnd_, typed, dir) || *strayRan;
        },
        [=, this] { return !*strayRan && fileText(said).empty(); });
    // A shortcut to that program is a document, and one that opens with no window to show.
    add(L"a document's name of two words, typed with a space after it, still opens (5.3)",
        [=, this] {
            makeShortcut(path(L"my probe.lnk"), path(kProbe));
            *strayRan = runCommand(wnd_, L"my probe.lnk ", dir);
        },
        [=, this] { return *strayRan && !fileText(said).empty(); }, 20000);
    add(L"...and in quotes, with blanks around them, as a path is taken (5.3)",
        [=, this] {
            DeleteFileW(said.c_str());
            *strayRan = runCommand(wnd_, L" \"my probe.lnk\" ", dir);
        },
        [=, this] { return *strayRan && !fileText(said).empty(); }, 20000);
    // Its first word looks like a document's name, but there is none of that name: all of it is the name then.
    add(L"...and so does one whose first word has a period in it (5.3)",
        [=, this] {
            DeleteFileW(said.c_str());
            makeShortcut(path(L"v1.2 probe.lnk"), path(kProbe));
            *strayRan = runCommand(wnd_, L"v1.2 probe.lnk", dir);
        },
        [=, this] { return *strayRan && !fileText(said).empty(); }, 20000);
    removeListed(L"(remove that shortcut)", L"v1.2 probe.lnk");
    // Given a folder's name, or a shortcut's to a folder, Windows would open it in Explorer (4.4). Beside the test
    // folder: no later step reads its removal.
    const std::wstring named = dir + L"-named";
    add(L"(a folder beside the test folder, with a folder v1.2, a shortcut to it and one to the program)",
        [=] {
            CreateDirectoryW(named.c_str(), nullptr);
            CreateDirectoryW((named + L"\\v1.2").c_str(), nullptr);
            makeShortcut(named + L"\\v1.2.lnk", named + L"\\v1.2");
            makeShortcut(named + L"\\v1.2 probe.lnk", path(kProbe));
        },
        [=] { return exists(named + L"\\v1.2.lnk") && exists(named + L"\\v1.2 probe.lnk"); });
    add(L"a line whose first word names a folder there opens what all of it names, not that folder (4.4)",
        [=, this] {
            DeleteFileW(said.c_str());
            *strayRan = runCommand(wnd_, L"v1.2 probe.lnk", named);
        },
        [=, this] { return *strayRan && !fileText(said).empty(); }, 20000);
    add(L"a folder there, or a shortcut there to one, is never run by its name, alone or with arguments (4.4)",
        [=, this] {
            *strayRan = runCommand(wnd_, L"v1.2", named) || runCommand(wnd_, L"v1.2.lnk", named) ||
                        runCommand(wnd_, L"v1.2.lnk x", named) || runFilled(wnd_, L"v1.2 x", named, 2) != Ran::no;
        },
        [=, this] { return !*strayRan; });
    add(L"(remove that folder)", [=] { deleteTree(named); },
        [=] {
            if (exists(named)) deleteTree(named);   // again, while Windows still held a shortcut it opened
            return !exists(named);
        });
    // Here a file: one, which opens the shortcut, and so the program with no window to show.
    add(L"a web address with a blank in it goes to Windows whole (5.3)",
        [=, this] {
            DeleteFileW(said.c_str());
            std::wstring url = L"file:///" + path(L"my probe.lnk");
            std::replace(url.begin(), url.end(), L'\\', L'/');
            *strayRan = runCommand(wnd_, url, dir);
        },
        [=, this] { return *strayRan && !fileText(said).empty(); }, 20000);
    // A line of the notes asks before it runs a command or opens a file (5.12). A test answers in the user's place:
    // 0 no, 1 yes, 2 yes with "Don't ask again".
    auto asked = std::make_shared<std::vector<std::wstring>>();
    auto notesHold = [=, this](const std::wstring& text, int answer) {   // with that answer ready for the next question
        asked->clear();
        *commandsBefore = commands_;
        answers_ = [=](const std::wstring& what) {
            asked->push_back(what);
            return answer;
        };
        DeleteFileW(said.c_str());
        SetWindowTextW(notes_, text.c_str());
        SendMessageW(notes_, EM_SETMODIFY, FALSE, 0);
    };
    auto noteLine = [=, this](const std::wstring& line, int answer) {   // Ctrl+Enter on it, the notes' first line
        notesHold(line, answer);
        SetFocus(notes_);
        SendMessageW(notes_, EM_SETSEL, 0, 0);
        selfTestKey(VK_RETURN, true);
    };
    // Its read back, and nothing started: a line that names a file asks once that read is in, and "Not opened" is
    // said exactly when nothing is opened.
    auto quiet = [=, this] { return idle() && fileText(said).empty(); };
    // A line refused before it could run: no command was started for it. Known at once, without a read to wait for.
    auto turnedAway = [=, this] { return commands_ == *commandsBefore && fileText(said).empty(); };
    // Asked once: that question, about that line.
    auto askedOf = [=](const std::wstring& question, const std::wstring& line) {
        return *asked == std::vector<std::wstring>{question + L"\n" + line};
    };
    const std::wstring runIt = L"Run this line from the notes?", openIt = L"Open this file from the notes?";
    // The name of a shortcut in the folder shown is its path there, a file to open (5.3).
    add(L"Ctrl+Enter on a notes line that names a shortcut asks first, and with a no nothing runs (5.12)",
        [=] { noteLine(L"my probe.lnk", 0); },
        [=, this] {
            return quiet() && askedOf(openIt, path(L"my probe.lnk")) && message() == L"Not opened" &&
                   windowText(address_) == locationText(tab().path);
        });
    // A rename box opened while that line is out is on a row of the folder shown: the question (or a program that
    // starts) would take the focus and so give the name typed so far to the file. The line's reply drops it (4.2).
    add(L"a half-typed rename is dropped when a line of the notes turns out to name a file (4.2)",
        [=, this] {
            noteLine(L"my probe.lnk", 0);
            focusRow(L"file1.txt");
            selfTestKey(VK_F2);
            *boxOpen = list_.renaming();
            if (*boxOpen) SetWindowTextW(ListView_GetEditControl(list_.hwnd()), L"halfway.txt");
        },
        [=, this] {
            return quiet() && *boxOpen && !list_.renaming() && message() == L"Not opened" &&
                   exists(path(L"file1.txt")) && !exists(path(L"halfway.txt"));
        });
    add(L"(that box closed, and the name it had put back)",
        [=, this] {
            cancelRename();
            if (exists(path(L"halfway.txt"))) MoveFileW(path(L"halfway.txt").c_str(), path(L"file1.txt").c_str());
        },
        [=, this] { return idle() && !list_.renaming() && exists(path(L"file1.txt")); });
    add(L"...and with a yes it runs", [=] { noteLine(L"my probe.lnk", 1); },
        [=, this] { return asked->size() == 1 && !fileText(said).empty(); }, 20000);
    add(L"a line too long for the question to show whole is not run (5.12)",
        [=] { noteLine(L"my probe.lnk " + std::wstring(500, L'x'), 1); },
        [=, this] { return turnedAway() && asked->empty() && message() == L"Too long to run from the notes"; });
    // U+202E turns the writing round from there on: the question would show "my probe.lnk exe.txt".
    add(L"nor is a line with a character that does not show, which the question could not show either (5.12)",
        [=] { noteLine(std::wstring(L"my probe.lnk ") + wchar_t(0x202E) + L"txt.exe", 1); },
        [=, this] {
            return turnedAway() && asked->empty() && message() == L"A character in it does not show: not run from the notes";
        });
    // Left in the address bar, Enter there would open it unasked once it can be read.
    add(L"a line of the notes is not left in the address bar: here a path that can't be read (5.12)",
        [=, this] { noteLine(path(L"no such folder\\setup.exe"), 1); },
        [=, this] {
            return quiet() && asked->empty() && windowText(address_) == locationText(tab().path) && GetFocus() != address_;
        });
    // Each repeat of a held key is a key-down of its own. After a folder's line the list has the focus, where Ctrl+Enter
    // opens the first row; a command's line would start again.
    add(L"a held Ctrl+Enter does what it does once: its repeats go nowhere (5.9)",
        [=, this] {
            notesHold(path(L"sub"), 1);
            SetFocus(notes_);
            SendMessageW(notes_, EM_SETSEL, 0, 0);
            onKey({WM_KEYDOWN, VK_RETURN, notes_, true, false, false, true});   // a repeat, as Windows sends one
        },
        [=, this] { return at(dir) && asked->empty(); });
    add(L"a line that is a file's path asks before the file is opened, and with a no it is not (5.12)",
        [=, this] { noteLine(path(kProbe), 0); },
        [=, this] { return quiet() && askedOf(openIt, path(kProbe)) && message() == L"Not opened"; });
    add(L"a yes with \"Don't ask again\" opens it, and the next line runs unasked (5.12)",
        [=, this] { noteLine(path(kProbe), 2); },
        [=, this] { return asked->size() == 1 && !askNotes_ && !fileText(said).empty(); }, 20000);
    add(L"(that next line)", [=] { noteLine(L"my probe.lnk", 0); },
        [=, this] { return asked->empty() && !fileText(said).empty(); }, 20000);
    // Not asked does not mean not looked at: what the notes show must still be what runs.
    add(L"...but a line with a character that does not show still does not run, asked or not (5.12)",
        [=] { noteLine(std::wstring(L"my probe.lnk ") + wchar_t(0x202E) + L"txt.exe", 1); },
        [=, this] {
            return turnedAway() && !askNotes_ && message() == L"A character in it does not show: not run from the notes";
        });
    add(L"(the notes ask again, and are empty)",
        [=, this] {
            askNotes_ = true;
            notesHold(L"", 0);
        },
        [=, this] { return at(dir); });
    // A program is named without its folder, and found on the PATH: for these steps the test folder is on it.
    const std::wstring probe = kProbe;
    auto pathBefore = std::make_shared<std::wstring>();
    add(L"(the test folder on the PATH, where a program is found by its name)",
        [=] {
            pathBefore->resize(GetEnvironmentVariableW(L"PATH", nullptr, 0));
            pathBefore->resize(GetEnvironmentVariableW(L"PATH", pathBefore->data(), DWORD(pathBefore->size())));
            SetEnvironmentVariableW(L"PATH", (dir + L";" + *pathBefore).c_str());
        },
        [=] { return commandProgram(probe).has_value(); });
    // A command's codes (5.12), filled in with the list's selection: here files with a blank, a "-" and an "&" in their
    // names, and 16 in all. The probe writes a row for each start while its .runs file is there (launchProbe).
    const std::wstring runs = path(kProbe) + L".runs";
    const std::wstring codeA = L"code a.txt", codeB = L"code-b.txt";
    std::vector<std::wstring> sixteen{codeA, codeB, L"code&c.txt"};
    for (int i = 4; i <= 16; ++i) sixteen.push_back(L"code " + std::to_wstring(i) + L".txt");
    auto arg = [](const std::wstring& word) { return word.find(L' ') != word.npos ? L"\"" + word + L"\"" : word; };
    // Whether the probe's rows end as wanted, one each, in any order: its starts run side by side.
    auto rowsEnd = [=](std::vector<std::wstring> ends) {
        std::vector<std::string> got;
        std::string text = fileText(runs);
        for (size_t from = 0, end; (end = text.find('\n', from)) != text.npos; from = end + 1)
            got.push_back(text.substr(from, end - from));
        for (const std::string& row : got) {
            auto it = std::find_if(ends.begin(), ends.end(), [&](const std::wstring& e) { return row.ends_with(toUtf8(e)); });
            if (it == ends.end()) return false;
            ends.erase(it);
        }
        return ends.empty();
    };
    add(L"(16 files to give a line)",
        [=, this] {
            for (const std::wstring& name : sixteen) writeFile(path(name), "code");
            refresh();
        },
        [=, this] { return idle() && listed(codeA) && listed(L"code 16.txt"); });
    add(L"a notes line with %f runs once for each of the two selected files, a path with a blank in quotes, after one "
        L"question that says how many times (5.12)",
        [=, this] {
            list_.select({codeA, codeB}, codeA);
            writeFile(runs, "");
            noteLine(probe + L" %f", 1);
        },
        [=, this] {
            std::vector<std::wstring> names = list_.selectedNames();   // in the list's order
            std::wstring first = names.empty() ? L"" : probe + L" " + arg(path(names[0]));
            return names.size() == 2 &&
                   askedOf(L"Run this line 2 times, once for each selected item?", first + L"\n(the first of 2)") &&
                   rowsEnd({L" " + arg(path(codeA)), L" " + arg(path(codeB))});
        }, 20000);
    add(L"typed in the address bar, %N --x runs once with the selected names, in the folder shown, and asks nothing (5.12)",
        [=, this] {
            notesHold(L"", 0);
            writeFile(runs, "");
            goTo(probe + L" %N --x");
        },
        [=, this] {
            std::wstring names;
            for (const std::wstring& name : list_.selectedNames()) names += L" " + arg(name);
            return asked->empty() && rowsEnd({names + L" --x"}) && fileText(said).starts_with(toUtf8(dir) + "\n");
        }, 20000);
    // With a no, or a line that can't be filled in, what was typed stays in the address bar, selected, to be put right
    // (5.3).
    auto typedStays = [this](const std::wstring& typed) {
        DWORD from = 1, to = 0;
        SendMessageW(address_, EM_GETSEL, reinterpret_cast<WPARAM>(&from), reinterpret_cast<LPARAM>(&to));
        return windowText(address_) == typed && GetFocus() == address_ && from == 0 && to == typed.size();
    };
    add(L"a line that would run more than 15 times asks first, typed too, and with a no runs nothing (5.12)",
        [=, this] {
            list_.select(sixteen, codeA);
            notesHold(L"", 0);
            goTo(probe + L" %n");
        },
        [=, this] {
            return turnedAway() && asked->size() == 1 && asked->at(0).starts_with(L"Run this line 16 times, once for each") &&
                   message() == L"Not run" && typedStays(probe + L" %n");
        });
    // Typed, the line that asks must still show whole in the question, but it isn't the notes' (5.12).
    const std::wstring hidden = probe + L" %n " + wchar_t(0x202E) + L"txt.exe";
    add(L"typed, a line that would run more than 15 times with a character that does not show is not run, and the "
        L"status bar doesn't blame the notes (5.12)",
        [=, this] {
            list_.select(sixteen, codeA);
            notesHold(L"", 1);
            goTo(hidden);
        },
        [=, this] {
            return turnedAway() && asked->empty() && message() == L"A character in it does not show: not run" &&
                   typedStays(hidden);
        });
    add(L"with nothing selected, a line with %b runs nothing, and the status bar says why (5.12)",
        [=, this] {
            list_.select({}, L"");
            notesHold(L"", 1);
            goTo(probe + L" %b.mp4");
        },
        [=, this] {
            return turnedAway() && asked->empty() && message() == L"%b needs a selected item" && typedStays(probe + L" %b.mp4");
        });
    add(L"a shell is not given a name that is more than plain words (5.12)",
        [=, this] {
            list_.select({L"code&c.txt"}, L"code&c.txt");
            noteLine(L"cmd /c rem %n", 1);
        },
        [=, this] {
            return commandsDone_ == commands_ && asked->size() == 1 &&
                   message() == L"Not run: a shell gets only plain names from a code";
        });
    add(L"(those files gone)",
        [=, this] {
            for (const std::wstring& name : sixteen) DeleteFileW(path(name).c_str());
            DeleteFileW(runs.c_str());
            refresh();
        },
        [=, this] { return idle() && !listed(codeA) && !listed(L"code 16.txt") && !exists(runs); });
    // A typed line whose later word holds a folder: Windows would take all of it as a file's name in the folder shown,
    // and add .exe ("qoqdir-probe.exe sub\qoqdir-probe" is "<folder>\qoqdir-probe.exe sub\qoqdir-probe.exe").
    const std::wstring decoyDir = path(probe + L" sub"), decoy = joinPath(decoyDir, kProbe);
    add(L"(a folder named after a typed line's first words, with a program in it)",
        [=] {
            CreateDirectoryW(decoyDir.c_str(), nullptr);
            CopyFileW(path(kProbe).c_str(), decoy.c_str(), FALSE);
        },
        [=] { return exists(decoy); });
    add(L"a typed program on the PATH runs with the rest as its arguments, never a file all of the line names in the "
        L"folder shown (5.3)",
        [=, this] {
            DeleteFileW(said.c_str());
            goTo(probe + L" sub\\qoqdir-probe");
        },
        [=] { return fileText(said).ends_with(" sub\\qoqdir-probe") && !exists(decoy + L".said"); }, 20000);
    add(L"(remove that folder)",
        [=, this] {
            deleteTree(decoyDir);
            refresh();
        },
        [=, this] { return !exists(decoyDir) && idle() && !listed(probe + L" sub"); });
    // A name can hold a lone surrogate (Ctrl+Shift+C copies one as it is): typed after a program's name, it reaches the
    // program as it is. The second line of what the probe says has its command line's units.
    const std::wstring loneArg = std::wstring(L" a") + wchar_t(0xD800) + L"b";
    add(L"a typed program on the PATH gets its arguments as typed, a lone surrogate too (5.3)",
        [=, this] {
            DeleteFileW(said.c_str());
            goTo(probe + loneArg);
        },
        [=, this] {
            std::string text = fileText(said);
            size_t from = text.find('\n') + 1, to = text.find('\n', from);
            std::string units = to == text.npos ? "" : text.substr(from, to - from);
            selfTest_->note = L"units " + std::wstring(units.end() - std::min<size_t>(units.size(), 16), units.end());
            return units.ends_with(unitsInHex(loneArg));
        },
        20000);
    // A program on the PATH that does not start (here no program at all; a no to Windows' question for one is the same)
    // ends it there: a file all of the line names in the folder shown would open in its place.
    add(L"a typed program on the PATH that does not start is not looked for as a file in the folder shown (5.3)",
        [=, this] {
            writeFile(path(L"bad.exe"));   // "x": found by its name, and Windows starts nothing of it
            makeShortcut(path(L"bad.exe probe.lnk"), path(kProbe));
            DeleteFileW(said.c_str());
            *strayRan = runCommand(wnd_, L"bad.exe probe.lnk", dir);
        },
        [=, this] { return !*strayRan && fileText(said).empty(); });
    removeListed(L"(remove that program)", L"bad.exe");
    removeListed(L"(and that shortcut)", L"bad.exe probe.lnk");
    // A command runs in the folder shown, and with none shown in the home folder, as Ctrl+` opens there: Windows would
    // give it Qoqdir's own working folder, System32 (5.3).
    add(L"(This PC)", [=, this] { open(L"", Nav::New); }, [=, this] { return at(L""); });
    add(L"a command typed on This PC runs in the home folder, as Ctrl+` opens there (5.3)",
        [=, this] {
            DeleteFileW(said.c_str());
            goTo(probe + L" home");
        },
        [=] { return fileText(said).starts_with(toUtf8(knownFolder(FOLDERID_Profile)) + "\n"); }, 20000);
    backHome(L"(back to the test folder)");
    // A reply that comes while the question is up (the saved tabs Ctrl+O read, say) may show another tab: the line goes
    // on from the folder and the tab it was taken in all the same (5.12).
    add(L"(a second tab, on sub)", [=, this] { newTab(path(L"sub"), false); },
        [=, this] { return tabs_.size() == 2 && at(dir); });
    auto switching = [=, this](const std::wstring& line) {   // Ctrl+Enter on it; the second tab comes up as it asks
        notesHold(line, 1);
        answers_ = [=, this](const std::wstring& what) {
            asked->push_back(what);
            switchTab(1);   // as the reply would
            return 1;
        };
        SetFocus(notes_);
        SendMessageW(notes_, EM_SETSEL, 0, 0);
        selfTestKey(VK_RETURN, true);
    };
    add(L"a notes line that runs a command runs in the folder shown when it was taken, though another tab came up "
        L"while it asked (5.12)",
        [=] { switching(probe + L" taken"); },
        [=, this] {
            return askedOf(runIt, probe + L" taken") && active_ == 1 && fileText(said).starts_with(toUtf8(dir) + "\n");
        },
        20000);
    firstTab();
    const std::wstring linked = dir + L"-linked";   // beside the test folder: no later step reads its removal
    add(L"(a folder beside the test folder, and a shortcut to it)",
        [=] {
            CreateDirectoryW(linked.c_str(), nullptr);
            makeShortcut(linked + L".lnk", linked);
        },
        [=] { return exists(linked + L".lnk"); });
    add(L"a notes line that names a shortcut to a folder opens it in a background tab when another tab came up while "
        L"it asked (5.12)",
        [=] { switching(linked + L".lnk"); },
        [=, this] {
            bool apart = tabs_.size() == 3 && samePath(tabs_[2].path, linked);
            return askedOf(openIt, linked + L".lnk") && apart && active_ == 1 && at(path(L"sub"));
        });
    add(L"(close those tabs, and remove that folder and its shortcut)",
        [=, this] {
            closeOtherTabs(0);
            DeleteFileW((linked + L".lnk").c_str());
            RemoveDirectoryW(linked.c_str());
        },
        [=, this] {
            RemoveDirectoryW(linked.c_str());   // again, while a tab that showed it still held it
            return tabs_.size() == 1 && at(dir) && !exists(linked) && !exists(linked + L".lnk");
        });
    // Run this line on the notes' menu (5.12), sent as the menu sends it: the self-test opens no menu.
    add(L"Run this line on the notes' menu does what Ctrl+Enter does: here it goes to the folder on the caret's line "
        L"(5.12)",
        [=, this] {
            notesHold(L"x\r\n" + path(L"sub"), 1);
            SendMessageW(notes_, EM_SETSEL, 2, 2);
            SendMessageW(wnd_, WM_COMMAND, kRunNoteLine, 0);
        },
        [=, this] { return idle() && at(path(L"sub")) && asked->empty(); });
    add(L"(back)", [=, this] { goBack(); }, [=, this] { return idle() && at(dir); });
    add(L"(the PATH as it was, and the notes empty)",
        [=, this] {
            SetEnvironmentVariableW(L"PATH", pathBefore->c_str());
            notesHold(L"", 0);
            answers_ = nullptr;
        },
        [=, this] { return at(dir); });
    // A name that ends in a period (WSL can make one): typed with "\\?\" in front, that folder opens, not "data".
    const std::wstring dotted = L"\\\\?\\" + path(L"data.");
    add(L"(a folder whose name ends in a period, with a file in it)",
        [=] {
            CreateDirectoryW(dotted.c_str(), nullptr);
            writeFile(dotted + L"\\inside.txt");
        },
        [=] { return exists(dotted + L"\\inside.txt"); });
    add(L"a folder whose name ends in a period opens when typed with \\\\?\\ in front (5.3)",
        [=, this] { goTo(dotted); },
        [=, this] { return at(dotted) && listed(L"inside.txt"); });
    add(L"(back, and remove that folder)",
        [=, this] {
            DeleteFileW((dotted + L"\\inside.txt").c_str());
            RemoveDirectoryW(dotted.c_str());
            open(dir, Nav::New);
        },
        [=, this] { return !exists(dotted) && at(dir) && !listed(L"data.") && !refreshQueued_; });
    // Opened from the list, such a name is itself too, though Windows reads a plain path without that end ("data." as
    // "data") and its shell takes the name for the other item (5.4). Beside the test folder: made and removed through
    // "\\?\", and no later step reads its removal.
    const std::wstring ends = dir + L"-ends", endsNamed = L"\\\\?\\" + ends;
    // Names some Windows take for devices, and names like them (5.4): which ones it takes depends on the version.
    const std::vector<std::wstring> deviceLike = {L"CON", L"com1", L"AUX", L"NUL", L"PRN", L"LPT1", L"aux.log",
                                                  L"nul.txt", L"con.txt", L"CONx", L"COM0", L"LPT0"};
    auto removeEnds = [=] {
        for (const wchar_t* name : {L"\\report.", L"\\report", L"\\data.\\in_data_period.txt", L"\\data\\in_data.txt",
                                    L"\\console"})
            DeleteFileW((endsNamed + name).c_str());
        for (const std::wstring& name : deviceLike) DeleteFileW((endsNamed + L"\\" + name).c_str());
        for (const wchar_t* name : {L"\\data.", L"\\data", L""}) RemoveDirectoryW((endsNamed + name).c_str());
        return !exists(ends);
    };
    add(L"(a folder beside the test folder, with data, data., report and report. in it)",
        [=, this] {
            CreateDirectoryW(ends.c_str(), nullptr);
            CreateDirectoryW((ends + L"\\data").c_str(), nullptr);
            writeFile(ends + L"\\data\\in_data.txt");
            CreateDirectoryW((endsNamed + L"\\data.").c_str(), nullptr);
            writeFile(endsNamed + L"\\data.\\in_data_period.txt");
            writeFile(ends + L"\\report");
            writeFile(endsNamed + L"\\report.");
            open(ends, Nav::New);
        },
        [=, this] { return at(ends) && list_.count() == 4; });
    // A dropped file's path keeps the period its name ends in: without it, it is the other file's (5.4).
    auto notesBefore = std::make_shared<std::wstring>();
    add(L"a file whose name ends in a period, dropped on the notes, is written there as itself (5.4, 5.12)",
        [=, this] {
            *notesBefore = windowText(notes_);
            SetWindowTextW(notes_, L"");
            std::wstring list = ends + L"\\report.";
            list.push_back(L'\0');   // and the zero after it ends the list
            std::string files(sizeof(DROPFILES) + (list.size() + 1) * sizeof(wchar_t), '\0');
            DROPFILES head{};
            head.pFiles = sizeof head;
            head.fWide = TRUE;
            memcpy(files.data(), &head, sizeof head);
            memcpy(files.data() + sizeof head, list.data(), list.size() * sizeof(wchar_t));
            Com<IDataObject> data;
            if (SUCCEEDED(SHCreateDataObject(nullptr, 0, nullptr, nullptr, IID_PPV_ARGS(data.put()))) &&
                setData(data.get(), CF_HDROP, files.data(), files.size()))
                dropOnNotes(data, MK_LBUTTON);
        },
        [=, this] {
            std::wstring text = windowText(notes_);
            selfTest_->note = text;
            return text.starts_with(ends + L"\\report.") || text.starts_with(endsNamed + L"\\report.");
        });
    add(L"(the notes as they were)",
        [=, this] {
            SetWindowTextW(notes_, notesBefore->c_str());
            SendMessageW(notes_, EM_SETMODIFY, FALSE, 0);
        },
        [=, this] { return windowText(notes_) == *notesBefore; });
    add(L"a folder whose name ends in a period opens from the list as itself, not the folder without the period (5.4)",
        [=, this] {
            focusRow(L"data.");
            selfTestKey(VK_RETURN);
        },
        [=, this] { return at(ends + L"\\data.") && listed(L"in_data_period.txt") && !listed(L"in_data.txt"); });
    // Typed, such a name is itself too: GetFullPathName would drop its period on the way, there or in the folder it
    // is in, and the folder without it would open (5.3, 5.4).
    add(L"...and \".\" typed there is that folder still, not the one without the period (5.3)",
        [=, this] { goTo(L"."); },
        [=, this] { return idle() && samePath(tab().path, endsNamed + L"\\data.") && listed(L"in_data_period.txt"); });
    add(L"(back to that folder)", [=, this] { open(ends, Nav::New); }, [=, this] { return at(ends); });
    add(L"a subfolder's name that ends in a period, typed, opens that folder, not the one without the period (5.3)",
        [=, this] { goTo(L"data."); },
        [=, this] { return idle() && samePath(tab().path, endsNamed + L"\\data.") && listed(L"in_data_period.txt"); });
    add(L"(back to that folder)", [=, this] { open(ends, Nav::New); }, [=, this] { return at(ends); });
    // A name Windows can't take is turned away before a worker starts (deleteSelection) or anything is renamed
    // (WM_APP_RENAME): once the status bar says why, nothing follows, so these steps need not wait to see.
    auto deletesThen = std::make_shared<int>(0);
    add(L"Delete on a file whose name ends in a period leaves both it and the file without the period, and the status "
        L"bar says why (5.4)",
        [=, this] {
            setMessage(L"");
            focusRow(L"report.");
            *deletesThen = deletesStarted_;
            selfTestKey(VK_DELETE);
        },
        [=, this] {
            bool both = exists(ends + L"\\report") && exists(endsNamed + L"\\report.");
            return deletesStarted_ == *deletesThen && both &&
                   message() == L"Windows can't take a name that ends in a period or a blank";
        });
    // Rename and Cut go through Windows too, which would act on "report", or fail halfway.
    add(L"...and so does a new name typed for it, with Enter (5.4)",
        [=, this] {
            setMessage(L"");
            focusRow(L"report.");
            selfTestKey(VK_F2);
            renameTo(L"renamed");
        },
        [=, this] {
            bool both = exists(ends + L"\\report") && exists(endsNamed + L"\\report.");
            return both && !exists(ends + L"\\renamed") &&
                   !list_.renaming() && message() == L"Windows can't take a name that ends in a period or a blank";
        });
    add(L"...and Ctrl+X on it cuts nothing (5.4)",
        [=, this] {
            setMessage(L"");
            focusRow(L"report.");
            selfTestKey('X', true);
        },
        [=, this] {
            bool cut = std::ranges::any_of(clipboardFiles(),
                                           [&](const std::wstring& f) { return f.find(ends + L"\\") != std::wstring::npos; });
            return !cut && message() == L"Windows can't take a name that ends in a period or a blank";
        });
    // A name Windows takes for a device (CON, com1; on older Windows COM0 too), which WSL or a checkout made on
    // Linux can give a file: Windows' shell has no item for it either. One item was handed on by its path, which the
    // shell refuses, and the command did nothing without a word; with another item it went by name, and was done.
    // Now each of them does nothing, and the status bar says why (5.4).
    add(L"(files named CON and com1 there, as WSL can make them)",
        [=, this] {
            for (const wchar_t* name : {L"\\CON", L"\\com1"}) writeFile(endsNamed + name);
            refresh();
        },
        [=, this] { return idle() && listed(L"CON") && listed(L"com1"); });
    auto deviceSaid = [this](const wchar_t* name) {
        return message() == L"Windows can't take \"" + std::wstring(name) + L"\", a device's name";
    };
    add(L"Delete on a file named CON, a device's name to Windows, leaves it, and the status bar says why (5.4)",
        [=, this] {
            setMessage(L"");
            focusRow(L"CON");
            *deletesThen = deletesStarted_;
            selfTestKey(VK_DELETE);
        },
        [=, this] {
            selfTest_->note = message();
            return deletesStarted_ == *deletesThen && exists(endsNamed + L"\\CON") && deviceSaid(L"CON");
        });
    add(L"...and Delete on it with another file deletes neither (5.4)",
        [=, this] {
            setMessage(L"");
            SetFocus(list_.hwnd());
            list_.select({L"CON", L"report"}, L"report");
            *deletesThen = deletesStarted_;
            selfTestKey(VK_DELETE);
        },
        [=, this] {
            selfTest_->note = message();
            return deletesStarted_ == *deletesThen && exists(endsNamed + L"\\CON") &&
                   exists(ends + L"\\report") && deviceSaid(L"CON");
        });
    add(L"...and a new name typed for CON, with Enter, renames nothing (5.4)",
        [=, this] {
            setMessage(L"");
            focusRow(L"CON");
            selfTestKey(VK_F2);
            renameTo(L"console");
        },
        [=, this] {
            selfTest_->note = message();
            return exists(endsNamed + L"\\CON") && !exists(ends + L"\\console") && !list_.renaming() &&
                   deviceSaid(L"CON");
        });
    add(L"...and Ctrl+X on com1 cuts nothing (5.4)",
        [=, this] {
            setMessage(L"");
            focusRow(L"com1");
            selfTestKey('X', true);
        },
        [=, this] {
            selfTest_->note = message();
            bool cut = std::ranges::any_of(clipboardFiles(),
                                           [&](const std::wstring& f) { return f.find(ends + L"\\") != std::wstring::npos; });
            return !cut && deviceSaid(L"com1");
        });
    add(L"...and Enter on CON hands Windows nothing to open (5.4)",
        [=, this] {
            setMessage(L"");
            focusRow(L"CON");
            selfTestKey(VK_RETURN);
        },
        [=, this] {
            selfTest_->note = message();
            return at(ends) && deviceSaid(L"CON");
        });
    // The shell refuses the path of an item whose name is a device's (ERROR_BAD_DEVICE) on the Windows this runs on
    // for exactly the names Qoqdir refuses: those it asks the shell about in the root of Windows' drive. Which they
    // are differs (Windows Server 2022's shell refuses "COM0", Windows 11's takes it).
    add(L"Windows' shell refuses an item by its path for exactly the names Qoqdir takes for devices' (5.4)",
        [=] {
            for (const std::wstring& name : deviceLike) writeFile(endsNamed + L"\\" + name);
        },
        [=, this] {
            std::wstring wrong;
            for (const std::wstring& name : deviceLike) {
                PIDLIST_ABSOLUTE id = nullptr;
                HRESULT hr = SHParseDisplayName((ends + L"\\" + name).c_str(), nullptr, &id, 0, nullptr);
                CoTaskMemFree(id);
                std::vector<std::wstring> likely = deviceLikeNames(name);
                bool shellRefuses = hr == HRESULT_FROM_WIN32(ERROR_BAD_DEVICE),
                     ours = !likely.empty() && takenForDevice(likely[0]);
                if (shellRefuses != ours)
                    wrong += name + (shellRefuses ? L": the shell refuses it, Qoqdir doesn't; "
                                                  : L": Qoqdir refuses it, the shell doesn't; ");
            }
            selfTest_->note = wrong.empty() ? L"they agree on all " + std::to_wstring(deviceLike.size()) : wrong;
            return wrong.empty();
        });
    add(L"(back, and remove that folder)",
        [=, this] {
            open(dir, Nav::New);
            removeEnds();
        },
        [=, this] { return removeEnds() && at(dir); });   // again, while the folder's watch still held it
    // Shortcuts opened with other items, to files that are gone: Windows would look for each on the window's thread
    // and ask about it in its "Problem with Shortcut" box (4.4). Beside the test folder, as above.
    const std::wstring deadLinks = dir + L"-gone";
    add(L"(a folder beside the test folder, with two shortcuts to files that are gone)",
        [=, this] {
            CreateDirectoryW(deadLinks.c_str(), nullptr);
            for (const wchar_t* name : {L"\\a", L"\\b"}) {
                writeFile(deadLinks + name + L".txt");
                makeShortcut(deadLinks + name + L".lnk", deadLinks + name + L".txt");
                DeleteFileW((deadLinks + name + L".txt").c_str());
            }
            open(deadLinks, Nav::New);
        },
        [=, this] { return at(deadLinks) && list_.count() == 2; });
    add(L"Enter on two shortcuts whose files are gone shows no box and returns at once, and the status bar says why "
        L"(4.4)",
        [=, this] {
            setMessage(L"");
            SetFocus(list_.hwnd());
            list_.selectAll();
            t0 = nowMs();
            selfTestKey(VK_RETURN);
            keyMs = nowMs() - t0;
        },
        [=, this] {
            selfTest_->note = L"Enter took " + std::to_wstring(int(keyMs)) + L" ms";
            return keyMs < 100 && message() == L"a.txt: " + errorText(ERROR_FILE_NOT_FOUND);
        });
    add(L"(back, and remove that folder)", [=, this] { open(dir, Nav::New); },
        [=, this] {
            if (exists(deadLinks)) deleteTree(deadLinks);
            return at(dir) && !exists(deadLinks);
        });
    // A shortcut made while its folder was missing keeps saying "file", as Windows found it then: opened with other
    // items, Windows would open that folder in Explorer (4.4). What is there decides: folders go to background tabs.
    const std::wstring lateLinks = dir + L"-late";
    add(L"(a folder beside the test folder, with two shortcuts to folders made while those were missing)",
        [=, this] {
            CreateDirectoryW(lateLinks.c_str(), nullptr);
            CreateDirectoryW((lateLinks + L"\\later").c_str(), nullptr);
            for (const wchar_t* name : {L"\\a", L"\\b"}) {
                makeShortcut(lateLinks + name + L".lnk", lateLinks + L"\\later" + name);   // not there yet
                CreateDirectoryW((lateLinks + L"\\later" + name).c_str(), nullptr);
            }
            open(lateLinks, Nav::New);
        },
        [=, this] { return at(lateLinks) && listed(L"a.lnk") && listed(L"b.lnk"); });
    add(L"Enter on two shortcuts to folders that said \"file\" when they were made opens those folders in background "
        L"tabs, not in Explorer (4.4)",
        [=, this] {
            SetFocus(list_.hwnd());
            list_.select({L"a.lnk", L"b.lnk"}, L"a.lnk");
            selfTestKey(VK_RETURN);
        },
        [=, this] {
            return tabs_.size() == 3 && samePath(tabs_[1].path, lateLinks + L"\\later\\a") &&
                   samePath(tabs_[2].path, lateLinks + L"\\later\\b");
        });
    add(L"(back, those tabs closed, and that folder removed)",
        [=, this] {
            while (tabs_.size() > 1) closeTab(int(tabs_.size()) - 1);
            open(dir, Nav::New);
        },
        [=, this] {
            if (exists(lateLinks)) deleteTree(lateLinks);
            return oneTabHome() && !exists(lateLinks);
        });
    // A file on a server is looked for on a worker as well before Windows opens it: one whose server stopped answering
    // since its folder was read would hold the window, and Windows would ask about it in a box (4.1, 4.4). The list
    // shows a share of this PC's that isn't there, which answers at once.
    auto fileReplies = std::make_shared<int>(0);
    add(L"Enter on a file on a server opens it only once a worker found it there: one that isn't shows no box, and the "
        L"status bar says why (4.1, 4.4)",
        [=, this] {
            Item file;
            file.name = L"x.txt";
            list_.setListing(Listing{L"\\\\localhost\\qoqdir-no-such-share", {file}});   // as read before it went
            focusRow(L"x.txt");
            setMessage(L"");
            *fileReplies = linksDone_;
            t0 = nowMs();
            selfTestKey(VK_RETURN);
            keyMs = nowMs() - t0;
        },
        [=, this] {   // the reply waits on Windows' answer about the share, which a busy PC can make slow
            selfTest_->note = L"Enter took " + std::to_wstring(int(keyMs)) + L" ms; " + message();
            return keyMs < 100 && linksDone_ > *fileReplies && statusHas(L"x.txt: ");
        },
        180000);
    add(L"(the test folder shown again)", [=, this] { showTab(); }, [=, this] { return at(dir) && list_.shows(dir); });
    // A reply that comes while "Open N files?" is up (the saved tabs Ctrl+O read, say) may show another tab: the folder
    // chosen with the files then opens in a background tab, not over the folder of the tab shown (5.4). The files are
    // shortcuts to the probe, which opens no window.
    const std::wstring manyFiles = path(L"many files");
    add(L"(16 shortcuts to the probe and a folder, and a tab beside them)",
        [=, this] {
            CreateDirectoryW(manyFiles.c_str(), nullptr);
            CreateDirectoryW(joinPath(manyFiles, L"folder").c_str(), nullptr);
            for (int i = 0; i < 16; ++i) makeShortcut(joinPath(manyFiles, std::to_wstring(i) + L".lnk"), path(kProbe));
            newTab(path(L"sub"), false);
            open(manyFiles, Nav::New);
        },
        [=, this] { return tabs_.size() == 2 && at(manyFiles) && list_.count() == 17; }, 20000);
    // The shortcuts open when a worker has found their files, and Windows opens each in a loop of its own, in which the
    // steps after this one would run and remove them: this one waits until all 16 programs ran (each starts in that
    // folder, and Windows Server starts one after its open has returned), each a row in the probe's .runs.
    auto linksBefore = std::make_shared<int>(0);
    auto ranRows = [=] { return std::ranges::count(fileText(runs), '\n'); };
    add(L"a folder chosen with many files opens in a background tab when another tab came up meanwhile (5.4)",
        [=, this] {
            *linksBefore = linksDone_;
            writeFile(runs, "");
            if (!exists(path(kProbe))) return;   // the shortcuts would lead nowhere, and Windows would ask about them
            auto answersBefore = std::exchange(answers_, [this](const std::wstring&) {
                switchTab(1);   // as the reply would
                return IDOK;
            });
            SetFocus(list_.hwnd());
            list_.selectAll();
            selfTestKey(VK_RETURN);
            answers_ = answersBefore;
        },
        [=, this] {
            bool apart = tabs_.size() == 3 && samePath(tabs_[2].path, joinPath(manyFiles, L"folder"));
            selfTest_->note = std::to_wstring(ranRows()) + L" of 16 ran";
            return apart && active_ == 1 && at(path(L"sub")) && linksDone_ > *linksBefore && ranRows() == 16;
        }, 20000);
    add(L"(close those tabs, and remove those files)",
        [=, this] {
            DeleteFileW(runs.c_str());
            closeOtherTabs(active_);
            open(dir, Nav::New);
        },
        [=, this] {
            if (at(dir) && exists(manyFiles)) deleteTree(manyFiles);
            // Removed while a program started there was still ending (Windows Server ends them later), the folder stays
            // in a listing until its last handle goes, and no notice comes then: it is read again until it is gone.
            if (at(dir) && !exists(manyFiles) && listed(L"many files") && idle() && !refreshQueued_) refresh();
            bool gone = !exists(manyFiles) && !listed(L"many files");
            selfTest_->note = std::to_wstring(tabs_.size()) + L" tab(s)" + (at(dir) ? L"" : L", not at the test folder") +
                              (exists(manyFiles) ? L", the folder still there" : L"") +
                              (listed(L"many files") ? L", still listed" : L"") + (refreshQueued_ ? L", a refresh due" : L"");
            return tabs_.size() == 1 && at(dir) && gone && !refreshQueued_;
        },
        20000);
    // 4.10: a fault inside a DLL on the window thread (a shell extension's, say) is logged as one in the exe is. The
    // probe faults so in a folder of its own, where it keeps its crash log, apart from this run's.
    const std::wstring faultDir = path(L"fault");
    add(L"a fault inside a DLL on the window thread leaves a line in the crash log (4.10)",
        [=] {
            CreateDirectoryW(faultDir.c_str(), nullptr);
            std::wstring line = L"\"" + path(kProbe) + L"\" fault-in-a-dll";
            STARTUPINFOW si{};
            si.cb = sizeof si;
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, faultDir.c_str(), &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
        },
        [=] {
            std::string log = fileText(joinPath(faultDir, L"qoqdir-crash.log"));
            return log.find("Exception 0xC0000005  [0x") != log.npos && log.find("(outside the exe)]") != log.npos;
        },
        10000);
    add(L"(remove the fault's folder)",
        [=, this] {
            deleteTree(faultDir);
            refresh();
        },
        [=, this] { return !exists(faultDir) && idle() && !listed(L"fault"); });
    removeListed(L"(remove the shortcut)", L"my probe.lnk");
    removeListed(L"(remove what it said)", std::wstring(kProbe) + L".said");
    removeListed(L"(remove the program)", kProbe);
    // Long use leaves nothing behind (4.10): opening folders and tabs again and again doesn't pile up handles, GDI or
    // USER objects. A first round fills what is meant to stay (the system image list, the type names).
    auto usage = [] {
        DWORD handles = 0;
        GetProcessHandleCount(GetCurrentProcess(), &handles);
        return std::array<DWORD, 3>{handles, GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS),
                                    GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS)};
    };
    auto moves = std::make_shared<int>(0);
    auto before = std::make_shared<std::array<DWORD, 3>>();
    // Rounds of four moves: to sub, back to the test folder, a tab on made, closed again. Each waits for the one
    // before to land; true once that many rounds are done.
    auto rounds = [=, this](int n) {
        size_t tabsNow = (*moves + 3) % 4 == 2 ? 2 : 1;   // after the newest move
        if (!idle() || tabs_.size() != tabsNow) return false;
        if (*moves == n * 4) return true;
        switch ((*moves)++ % 4) {
        case 0: open(path(L"sub"), Nav::New); break;
        case 1: open(dir, Nav::New); break;
        case 2: newTab(path(L"made"), true); break;
        default: closeTab(active_); break;
        }
        return false;
    };
    add(L"(a first round of folders and a tab)", [=] { *moves = 0; }, [=] { return rounds(1); }, 20000);
    add(L"(what the process holds then, once its workers are done)", nullptr, [=, this] {
        *before = usage();
        return GetTickCount64() - selfTest_->startTick >= 1000;
    });
    add(L"(25 rounds more)", [=] { *moves = 0; }, [=] { return rounds(25); }, 120000);
    add(L"opening folders and tabs again and again leaves no handles, GDI or USER objects behind (4.10)", nullptr,
        [=, this] {
            std::array<DWORD, 3> now = usage();
            selfTest_->note = L"handles " + std::to_wstring((*before)[0]) + L" -> " + std::to_wstring(now[0]) +
                              L", GDI " + std::to_wstring((*before)[1]) + L" -> " + std::to_wstring(now[1]) +
                              L", USER " + std::to_wstring((*before)[2]) + L" -> " + std::to_wstring(now[2]);
            // A leak of one a round would be 25 more; the margin is for workers still ending.
            return GetTickCount64() - selfTest_->startTick >= 1000 && now[0] <= (*before)[0] + 15 &&
                   now[1] <= (*before)[1] + 4 && now[2] <= (*before)[2] + 4;
        });
    // The leak run (SPEC 7.5), with QOQDIR_SOAK_MINUTES set: the rounds above go on for that many minutes, with the
    // filter typed and cleared, and every tenth round through System32 (thousands of icons and types). What the process
    // holds is logged each minute. From the fifth minute on nothing may keep growing: a leak of one handle or object a
    // round would be over a thousand.
    wchar_t soakText[8] = {};
    DWORD soakLength = GetEnvironmentVariableW(L"QOQDIR_SOAK_MINUTES", soakText, 8);
    if (int minutes = soakLength > 0 && soakLength < 8 ? _wtoi(soakText) : 0; minutes > 5) {
        struct Soak {
            ULONGLONG start = 0, sampleAt = 0;
            int step = 0;
            std::vector<std::array<DWORD, 4>> held;   // a minute's handles, GDI and USER objects, private MB
        };
        auto soak = std::make_shared<Soak>();
        auto holds = [=] {
            std::array<DWORD, 3> u = usage();
            PROCESS_MEMORY_COUNTERS_EX m{};
            GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof m);
            return std::array<DWORD, 4>{u[0], u[1], u[2], DWORD(m.PrivateUsage >> 20)};
        };
        wchar_t sys[MAX_PATH];
        GetSystemDirectoryW(sys, MAX_PATH);
        const std::wstring system32 = sys;
        add(L"(the leak run: " + std::to_wstring(minutes) + L" minutes of folders, tabs and filtering)",
            [=] { soak->start = soak->sampleAt = GetTickCount64(); },
            [=, this] {
                ULONGLONG now = GetTickCount64();
                if (now >= soak->sampleAt && idle()) {
                    std::array<DWORD, 4> h = holds();
                    soak->held.push_back(h);
                    selfTestLog(L"      leak run, minute " + std::to_wstring(soak->held.size() - 1) + L": handles " +
                                std::to_wstring(h[0]) + L", GDI " + std::to_wstring(h[1]) + L", USER " +
                                std::to_wstring(h[2]) + L", private " + std::to_wstring(h[3]) + L" MB, moves " +
                                std::to_wstring(soak->step) + L"\n");
                    soak->sampleAt += 60000;
                }
                size_t tabsNow = soak->step % 6 == 4 ? 2 : 1;   // after the newest move
                if (!idle() || tabs_.size() != tabsNow) return false;
                if (now - soak->start >= ULONGLONG(minutes) * 60000 && soak->step % 6 == 0) {
                    SetWindowTextW(filter_, L"");   // as the steps after it expect the test folder
                    return true;
                }
                int round = soak->step / 6;
                switch (soak->step++ % 6) {
                case 0: open(path(L"sub"), Nav::New); break;
                case 1: open(round % 10 == 0 ? system32 : dir, Nav::New); break;
                case 2: open(dir, Nav::New); break;
                case 3: newTab(path(L"made"), true); break;
                case 4: closeTab(active_); break;
                default: SetWindowTextW(filter_, round % 2 ? L"file" : L""); break;
                }
                return false;
            },
            ULONGLONG(minutes + 2) * 60000);
        add(L"a leak run leaves nothing growing from its fifth minute on: handles, GDI and USER objects, memory (7.5)",
            nullptr, [=, this] {
                const std::array<DWORD, 4>& from = soak->held[5];
                const std::array<DWORD, 4>& to = soak->held.back();
                selfTest_->note = L"handles " + std::to_wstring(from[0]) + L" -> " + std::to_wstring(to[0]) + L", GDI " +
                                  std::to_wstring(from[1]) + L" -> " + std::to_wstring(to[1]) + L", USER " +
                                  std::to_wstring(from[2]) + L" -> " + std::to_wstring(to[2]) + L", private " +
                                  std::to_wstring(from[3]) + L" -> " + std::to_wstring(to[3]) + L" MB";
                return to[0] <= from[0] + 50 && to[1] <= from[1] + 20 && to[2] <= from[2] + 20 && to[3] <= from[3] + 16;
            });
    }
    // The notes in a window that hasn't got them to write (5.12). Another window's hold on their file is played by a
    // handle of the test's own.
    auto other = std::make_shared<HANDLE>(INVALID_HANDLE_VALUE);
    const std::wstring notesAt = dir + L"-notes.txt";
    const std::wstring another = L"These notes are another Qoqdir window's: here they can only be read";
    const std::string odd("\xFF\xFEm\0i\0l\0k\0", 10);   // "milk" as Notepad saves it as UTF-16
    auto readOnly = [this] { return (GetWindowLongPtrW(notes_, GWL_STYLE) & ES_READONLY) != 0; };
    add(L"(another window has the notes: this one only reads them)",
        [=, this] {
            saveNotes();
            CloseHandle(std::exchange(notesFile_, INVALID_HANDLE_VALUE));
            *other = CreateFileW(notesAt.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0,
                                 nullptr);
            SendMessageW(notes_, EM_SETREADONLY, TRUE, 0);
        },
        [=] { return *other != INVALID_HANDLE_VALUE; });
    // The notes' steps below need the keyboard focus in them. Once, after a long leak run, they all failed and the
    // same run then passed: should it come again, this one says where the focus was and what the status bar said.
    auto focusWas = std::make_shared<bool>(true);
    add(L"Ctrl+S in notes that can only be read says why (5.12)",
        [=, this] {
            SetFocus(notes_);
            setMessage(L"");
            *focusWas = GetFocus() == notes_;
            selfTestKey('S', true);
        },
        [=, this] {
            bool toldWhy = message() == another;
            selfTest_->note.clear();
            if (!toldWhy)
                selfTest_->note = std::wstring(*focusWas ? L"" : L"the focus was not in the notes; ") + L"status: " + message();
            return toldWhy;
        });
    // With text in the note shown: on an empty last note "+" shows that one, and would make none either way.
    add(L"there \"+\" over the notes makes no new note, and says why (5.12)",
        [=, this] {
            DWORD n = 0;   // the other window writes them, as through its own handle
            SetFilePointer(*other, 0, nullptr, FILE_BEGIN);
            WriteFile(*other, "milk", 4, &n, nullptr);
            SetEndOfFile(*other);
            followNotes(false);   // read again, as the window coming to the front reads them
            setMessage(L"");
            chooseNote(1);
        },
        [=, this] { return message() == another && strip(1, 0) && windowText(notes_) == L"milk"; });
    // Their file written as by the window that has them (here through the test's handle), twice: the second time just
    // after another note is shown, before the read that the window coming to the front asks for a moment later.
    auto writeOther = [=](const std::string& bytes) {
        DWORD n = 0;
        SetFilePointer(*other, 0, nullptr, FILE_BEGIN);
        WriteFile(*other, bytes.data(), DWORD(bytes.size()), &n, nullptr);
        SetEndOfFile(*other);
    };
    add(L"there another note shown leaves the second read, two and a half seconds after the window came to the front "
        L"(5.12)",
        [=, this] {
            writeOther("milk\ftea");
            SetFocus(list_.hwnd());
            SetFocus(notes_);   // read again: two notes, the first shown
            SetTimer(wnd_, kNotesTimer, 2500, nullptr);   // as the window coming to the front sets it
            chooseNote(1);
            writeOther("milk\ftea pot");
        },
        [=, this] { return windowText(notes_) == L"tea pot"; });
    add(L"notes that another editor saved as UTF-16 are not taken to write, and the status bar says why (5.12)",
        [=, this] {
            DWORD n = 0;
            SetFilePointer(*other, 0, nullptr, FILE_BEGIN);
            WriteFile(*other, odd.data(), DWORD(odd.size()), &n, nullptr);
            SetEndOfFile(*other);
            CloseHandle(std::exchange(*other, INVALID_HANDLE_VALUE));   // and that window is gone
            SetFocus(list_.hwnd());
            SetFocus(notes_);
        },
        [=, this] {
            return notesFile_ == INVALID_HANDLE_VALUE && readOnly() && notesFile() == odd &&
                   message() == L"The notes' file is not UTF-8 text: here it can only be read";
        });
    // The box changes a few characters as it takes them: U+2028 into a line end, a bell into a blank. Saved, the change
    // would be the file's.
    const std::string unkept = "milk\xE2\x80\xA8tea\x07";   // UTF-8 text all the same
    add(L"notes whose file holds characters the box would change (U+2028, a bell) are not taken to write either, and "
        L"the status bar says why (5.12)",
        [=, this] {
            writeFile(notesAt, unkept);
            SetFocus(list_.hwnd());
            SetFocus(notes_);
        },
        [=, this] {
            return notesFile_ == INVALID_HANDLE_VALUE && readOnly() && notesFile() == unkept &&
                   message() == L"The notes' file has characters the notes can't keep: here it can only be read";
        });
    add(L"...and their file is as it was after a change tried there and the focus coming back (5.12)",
        [=, this] {
            SetWindowTextW(notes_, L"changed");   // by a message: nothing can be typed there
            SendMessageW(notes_, EM_SETMODIFY, TRUE, 0);
            saveNotes();
            SetFocus(list_.hwnd());
            SetFocus(notes_);
        },
        [=, this] { return notesFile_ == INVALID_HANDLE_VALUE && readOnly() && notesFile() == unkept; });
    add(L"saved as UTF-8 again, they are taken over to write when they get the focus, and the status bar says so (5.12)",
        [=, this] {
            HANDLE f = CreateFileW(notesAt.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            DWORD n = 0;
            WriteFile(f, "tea", 3, &n, nullptr);
            CloseHandle(f);
            SetFocus(list_.hwnd());
            SetFocus(notes_);
        },
        [=, this] {
            return notesFile_ != INVALID_HANDLE_VALUE && !readOnly() && windowText(notes_) == L"tea" &&
                   message() == L"The notes are this window's to write now";
        });
    // Some editors put one in front of UTF-8 text: unseen, it would be the start of the first line.
    add(L"a byte order mark at the start of their file is no part of the notes (5.12)",
        [=, this] {
            CloseHandle(std::exchange(notesFile_, INVALID_HANDLE_VALUE));
            writeFile(notesAt, "\xEF\xBB\xBFmilk");
            SetFocus(list_.hwnd());
            SetFocus(notes_);
        },
        [=, this] { return notesFile_ != INVALID_HANDLE_VALUE && windowText(notes_) == L"milk"; });
    // A program that sends "\r\n" through a text-mode stream writes CR CR LF: the box would drop such a line end.
    add(L"a line end of CR CR LF in their file is no less a line end in the notes (5.12)",
        [=, this] {
            CloseHandle(std::exchange(notesFile_, INVALID_HANDLE_VALUE));
            writeFile(notesAt, "milk\r\r\ntea\rcoffee\njuice");
            SetFocus(list_.hwnd());
            SetFocus(notes_);
        },
        [=, this] {
            return notesFile_ != INVALID_HANDLE_VALUE && windowText(notes_) == L"milk\r\n\r\ntea\r\ncoffee\r\njuice";
        });
    // A note shown that their file has no more, read again: the last one there is shown.
    auto readAgain = [=, this](const std::string& bytes) {
        CloseHandle(std::exchange(notesFile_, INVALID_HANDLE_VALUE));
        writeFile(notesAt, bytes);
        SetFocus(list_.hwnd());
        SetFocus(notes_);
    };
    add(L"a page break in their file starts another note, and a note shown that is gone gives way to the last (5.12)",
        [=, this] {
            readAgain("milk\fte\na\fjuice");
            selfTestKey(VK_NEXT, true);
            *noteSeen = windowText(notes_);
            selfTestKey(VK_NEXT, true);
            readAgain("milk\ftea");
        },
        [=, this] {
            return *noteSeen == L"te\r\na" && windowText(notes_) == L"tea" && strip(2, 1) && notesFile() == "milk\ftea";
        });
    // Their strip once laid itself out again at each tab put in: reading 1000 notes held the window for 8 s (4.1).
    auto full = std::make_shared<bool>(false);   // 1000 notes took no new one
    auto held = std::make_shared<ULONGLONG>(0);   // how long reading them and "+" held the window
    add(L"of 1000 notes \"+\" makes no 1001st, and a file of more is only read, its first 1000 shown; reading 1000 "
        L"holds the window well under 2 s (4.1, 5.12)",
        [=, this] {
            std::string many;
            for (int i = 1; i < 1000; ++i) many += "x\f";
            ULONGLONG start = GetTickCount64();
            readAgain(many + "x");
            chooseNote(1000);
            *held = GetTickCount64() - start;
            *full = notesFile_ != INVALID_HANDLE_VALUE && strip(1000, 1);
            selfTest_->note = L"read and \"+\" " + std::to_wstring(*held) + L" ms";
            readAgain(many + "x\fx");
        },
        [=, this] {
            return *full && *held < 2000 && notesFile_ == INVALID_HANDLE_VALUE && readOnly() && strip(1000, 1) &&
                   message() == L"The notes' file has characters the notes can't keep: here it can only be read";
        });
    add(L"(one note again)", [=] { readAgain("milk"); },
        [=, this] { return notesFile_ != INVALID_HANDLE_VALUE && strip(1, 0) && windowText(notes_) == L"milk"; });
    // Their file opens, but can't be read: another program locked all of it, or a stick failed.
    add(L"notes whose file opens but can't be read are not taken to write, and the status bar says why (5.12)",
        [=, this] {
            CloseHandle(std::exchange(notesFile_, INVALID_HANDLE_VALUE));
            *other = CreateFileW(notesAt.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                 OPEN_EXISTING, 0, nullptr);
            OVERLAPPED all{};
            LockFileEx(*other, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &all);
            SetFocus(list_.hwnd());
            SetFocus(notes_);
        },
        [=, this] {
            return notesFile_ == INVALID_HANDLE_VALUE && readOnly() &&
                   message() == L"The notes' file can't be read: here they can't be changed";
        });
    add(L"(their file unlocked, and taken again)",
        [=, this] {
            CloseHandle(std::exchange(*other, INVALID_HANDLE_VALUE));
            SetFocus(list_.hwnd());
            SetFocus(notes_);
        },
        [=, this] { return notesFile_ != INVALID_HANDLE_VALUE && !readOnly(); });
    // Their file can't be written any more, as a share's that went and came back: it is swapped for one that only reads.
    auto unwritable = [=, this] {
        CloseHandle(notesFile_);
        notesFile_ = CreateFileW(notesAt.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                                 nullptr);
    };
    add(L"notes whose file can't be written any more are saved once it is opened afresh (5.12)",
        [=, this] {
            unwritable();
            SetWindowTextW(notes_, L"kept");
            SendMessageW(notes_, EM_SETMODIFY, TRUE, 0);
            saveNotes();
        },
        [=, this] { return notesFile() == "kept" && !SendMessageW(notes_, EM_GETMODIFY, 0, 0); });
    // A close that can't save them: the file is held elsewhere as well, and can't be opened afresh. A rename box open
    // in the list then is closed as Esc closes it, before anything else (4.2): whatever follows, no question can give
    // its half-typed name to the file.
    auto closingBox = std::make_shared<bool>(false);
    add(L"a window whose notes can't be saved stays when it is closed, once, and says so, and a rename box open then "
        L"is closed with its name dropped (5.12, 4.2)",
        [=, this] {
            unwritable();
            *other = CreateFileW(notesAt.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0,
                                 nullptr);
            SetWindowTextW(notes_, L"unsaved");
            SendMessageW(notes_, EM_SETMODIFY, TRUE, 0);
            focusRow(L"file1.txt");
            selfTestKey(VK_F2);
            *closingBox = list_.renaming();
            if (*closingBox) SetWindowTextW(ListView_GetEditControl(list_.hwnd()), L"closing.txt");
            SendMessageW(wnd_, WM_CLOSE, 0, 0);
        },
        [=, this] {
            bool dropped = *closingBox && !list_.renaming() && !exists(path(L"closing.txt"));
            return IsWindow(wnd_) && dropped && exists(path(L"file1.txt")) &&
                   message() == L"Can't save the notes: closing again loses what was typed in them";
        });
    add(L"(their file back, and the notes empty)",
        [=, this] {
            CloseHandle(std::exchange(*other, INVALID_HANDLE_VALUE));
            CloseHandle(std::exchange(notesFile_, INVALID_HANDLE_VALUE));
            SetFocus(list_.hwnd());
            SetFocus(notes_);   // which takes them again
            SetWindowTextW(notes_, L"");
            SendMessageW(notes_, EM_SETMODIFY, TRUE, 0);
            saveNotes();
        },
        [=] { return notesFile().empty(); });
    // 4.10: a window that answers nothing for 5 s gets a line in the crash log saying where its thread is. Last: a
    // hung window gets a ghost window from Windows meanwhile, which can take the focus from the steps after it.
    // The test's own long steps (removing 10,000 files) can leave such lines too: a new one must appear.
    static std::string crashLog;   // as it was before the stall
    auto readCrashLog = [=] { return fileText(joinPath(dir, L"qoqdir-crash.log")); };
    // The status bar holds a text of any length (a long typed line, a notes value): read back whole, not by a length
    // that counts only to 65,535.
    // A day's work, checked on disk: files copied and moved between tabs keep their bytes and the time they were last
    // written, a rename keeps them too, and Delete puts the file in the Recycle Bin, as Windows' own record there says.
    // The names are in other scripts, one with an emoji (two UTF-16 units). Pastes are guarded as the first one is: a
    // mark beside the test folder stays until only the test's own files have come (7.2).
    const std::wstring daily = path(L"daily"), dayA = daily + L"\\a", dayB = daily + L"\\b", dayC = daily + L"\\c";
    const std::wstring dayBig = L"report.bin", dayUni = L"日記 ✓ \U0001F600.txt",
                       dayRenamed = L"Größe 報告 ✓.bin";
    auto dayBytes = std::make_shared<std::pair<std::string, std::string>>();   // the big file's and the other's
    auto dayTimes = std::make_shared<std::pair<FILETIME, FILETIME>>();
    auto tabOn = [this](const std::wstring& p) {   // the index of the tab on that folder, or -1
        for (size_t i = 0; i < tabs_.size(); ++i)
            if (samePath(tabs_[i].path, p)) return int(i);
        return -1;
    };
    // Only the test's own files are in the folder (any other came with a paste of someone's clipboard), each with its
    // bytes and time: then the mark goes.
    auto pastedHere = [=, this](const std::wstring& folder, const std::vector<std::wstring>& names) {
        std::wstring others;
        for (const Item& it : listFolder(folder, true).items)
            if (std::find(names.begin(), names.end(), it.name) == names.end())
                others += (others.empty() ? L"" : L", ") + it.name;
        if (!others.empty()) selfTest_->note = L"not the test's: " + others;
        bool all = others.empty();
        for (const std::wstring& name : names)
            all = all && listed(name) &&
                  (name == dayUni ? sameOnDisk(joinPath(folder, name), dayBytes->second, dayTimes->second)
                                  : sameOnDisk(joinPath(folder, name), dayBytes->first, dayTimes->first));
        if (all) DeleteFileW(pasteMark(dir).c_str());
        return all;
    };
    add(L"(a folder of the day's work: a file of 70,000 bytes and one named in other scripts, and tabs on its b and c)",
        [=, this] {
            for (const std::wstring& d : {daily, dayA, dayB, dayC}) CreateDirectoryW(d.c_str(), nullptr);
            dayBytes->first.resize(70000);
            for (size_t i = 0; i < dayBytes->first.size(); ++i) dayBytes->first[i] = char(i % 251);
            dayBytes->second = std::string(1234, 'u') + "\xE6\x97\xA5";
            SYSTEMTIME big{2021, 3, 0, 4, 5, 6, 7, 0}, uni{2020, 1, 0, 2, 3, 4, 5, 0};
            SystemTimeToFileTime(&big, &dayTimes->first);
            SystemTimeToFileTime(&uni, &dayTimes->second);
            writeDated(joinPath(dayA, dayBig), dayBytes->first, dayTimes->first);
            writeDated(joinPath(dayA, dayUni), dayBytes->second, dayTimes->second);
            open(dayA, Nav::New);
            newTab(dayB, false);
            newTab(dayC, false);
        },
        [=, this] { return at(dayA) && listed(dayBig) && listed(dayUni) && tabOn(dayB) >= 0 && tabOn(dayC) >= 0; });
    add(L"(both files copied there with Ctrl+C)",
        [=, this] {
            SetFocus(list_.hwnd());
            list_.select({dayBig, dayUni}, dayBig);
            selfTestKey('C', true);
        },
        [=] {
            std::vector<std::wstring> files = clipboardFiles();
            std::sort(files.begin(), files.end());
            std::vector<std::wstring> mine{joinPath(dayA, dayBig), joinPath(dayA, dayUni)};
            std::sort(mine.begin(), mine.end());
            return files == mine;
        }).copies = true;
    add(L"(the tab on b)", [=, this] { switchTab(tabOn(dayB)); }, [=, this] { return at(dayB); });
    add(L"Ctrl+V in another tab copies both files there, each with its bytes and the time it was last written, and "
        L"leaves them where they were (5.8)",
        [=, this] {
            writeFile(pasteMark(dir));
            SetFocus(list_.hwnd());
            selfTestKey('V', true);
        },
        [=, this] {
            return pastedHere(dayB, {dayBig, dayUni}) &&
                   sameOnDisk(joinPath(dayA, dayBig), dayBytes->first, dayTimes->first) &&
                   sameOnDisk(joinPath(dayA, dayUni), dayBytes->second, dayTimes->second);
        },
        15000);
    add(L"(the big copy cut there with Ctrl+X)",
        [=, this] {
            focusRow(dayBig);
            selfTestKey('X', true);
        },
        [=] { return clipboardFiles() == std::vector<std::wstring>{joinPath(dayB, dayBig)}; }).copies = true;
    add(L"(the tab on c)", [=, this] { switchTab(tabOn(dayC)); }, [=, this] { return at(dayC); });
    add(L"Ctrl+V in a third tab moves the file: gone from the second tab's folder, in the third with its bytes and "
        L"time (5.8)",
        [=, this] {
            writeFile(pasteMark(dir));
            SetFocus(list_.hwnd());
            selfTestKey('V', true);
        },
        [=, this] { return pastedHere(dayC, {dayBig}) && !exists(joinPath(dayB, dayBig)) && exists(joinPath(dayB, dayUni)); },
        15000);
    add(L"a new name in other scripts, typed with F2 and Enter, renames the file on disk: the old name is gone, the new "
        L"one has its bytes and time, and is selected (4.6, 5.8)",
        [=, this] {
            focusRow(dayBig);
            selfTestKey(VK_F2);
            renameTo(dayRenamed);
        },
        [=, this] {
            return idle() && !exists(joinPath(dayC, dayBig)) &&
                   sameOnDisk(joinPath(dayC, dayRenamed), dayBytes->first, dayTimes->first) &&
                   list_.selectedNames() == std::vector<std::wstring>{dayRenamed};
        });
    auto deletedSince = std::make_shared<FILETIME>();
    // The bin's record, read on a thread of the test's own as the count above is: -3 not read, -2 reading, -1 none.
    auto dayRecord = std::make_shared<std::atomic<long long>>(-3);
    add(L"Delete puts it in the Recycle Bin: gone from its folder, and Windows' record in the bin has its path, the "
        L"time just now and its size (4.8)",
        [=, this] {
            ULARGE_INTEGER now;
            GetSystemTimeAsFileTime(deletedSince.get());
            now.LowPart = deletedSince->dwLowDateTime;
            now.HighPart = deletedSince->dwHighDateTime;
            now.QuadPart -= 20000000;   // 2 s, for a clock that rounds
            deletedSince->dwLowDateTime = now.LowPart;
            deletedSince->dwHighDateTime = now.HighPart;
            focusRow(dayRenamed);
            *dayRecord = -3;
            waitsFrom();
            selfTestKey(VK_DELETE);
        },
        [=, this] {
            int stall = waitedMs();
            long long binned = *dayRecord;
            selfTest_->note = L"the bin's record: " + (binned < 0 ? std::wstring(L"none") : std::to_wstring(binned) + L" bytes") +
                              L", " + waitedNote(stall);
            if (!idle() || exists(joinPath(dayC, dayRenamed))) return false;
            if (binned == -3 || binned == -1) {   // again: Windows writes the record as it moves the file
                *dayRecord = -2;
                std::thread([dayRecord, gone = joinPath(dayC, dayRenamed), since = *deletedSince] {
                    *dayRecord = binnedSize(gone, since);
                }).detach();
            }
            return binned == 70000 && stall < 100;
        },
        30000);
    add(L"(close those tabs, and remove that folder)",
        [=, this] {
            for (int k = int(tabs_.size()) - 1; k >= 1; --k) closeTab(k);
            open(dir, Nav::New);
            deleteTree(daily);
        },
        [=, this] { return oneTabHome() && !exists(daily); });

    // A drive letter for a folder of the test, as subst makes one, removed while the tab shows it. Made without telling
    // every window, so only this one hears of its removal, as from subst /d. The folder behind it keeps its file.
    const std::wstring substed = path(L"substed");
    auto substLetter = std::make_shared<std::wstring>();   // "Q:" while the test has one
    add(L"(a drive letter for a folder of the test, as subst makes one, shown in the tab)",
        [=, this] {
            CreateDirectoryW(substed.c_str(), nullptr);
            writeFile(joinPath(substed, L"kept.txt"), "kept");
            DWORD used = GetLogicalDrives();
            for (wchar_t d = L'Z'; d >= L'G' && substLetter->empty(); --d) {
                std::wstring letter{d, L':'};
                if (!(used & (1u << (d - L'A'))) && DefineDosDeviceW(DDD_NO_BROADCAST_SYSTEM, letter.c_str(), substed.c_str()))
                    *substLetter = letter;
            }
            if (!substLetter->empty()) open(*substLetter + L"\\", Nav::New);
        },
        [=, this] { return !substLetter->empty() && at(*substLetter + L"\\") && listed(L"kept.txt"); });
    // A code that makes a line work on all of a drive (5.12): asked about, typed too, whatever "Don't ask again" said.
    // The question comes before the program is looked for, so it needs none.
    auto rootAsked = std::make_shared<std::vector<std::wstring>>();
    add(L"a typed line whose %d makes it work on all of a drive asks first, and with a no runs nothing (5.12)",
        [=, this] {
            askNotes_ = false;
            answers_ = [=](const std::wstring& what) {
                rootAsked->push_back(what);
                return 0;
            };
            goTo(L"no-such-tool %d\\*");
        },
        [=, this] {
            std::wstring root = *substLetter + L"\\";
            return *rootAsked == std::vector<std::wstring>{L"This line works on all of " + root + L". Run it?\n" +
                                                           L"no-such-tool " + root + L"*"} &&
                   message() == L"Not run";
        });
    add(L"a subst drive removed while shown leaves the tab on it, not available, and the folder behind it as it was "
        L"(4.3, 4.5)",
        [=, this] {
            askNotes_ = true;
            answers_ = nullptr;
            DefineDosDeviceW(DDD_REMOVE_DEFINITION | DDD_NO_BROADCAST_SYSTEM, substLetter->c_str(), nullptr);
            volumeChange(DBT_DEVICEREMOVECOMPLETE);   // what subst /d tells every window
        },
        [=, this] {
            return at(*substLetter + L"\\") && list_.count() == 0 && statusHas(L"not available") &&
                   fileText(joinPath(substed, L"kept.txt")) == "kept";
        });
    add(L"(back to the test folder, and remove that folder)",
        [=, this] {
            reopenHome();
            deleteTree(substed);
        },
        [=, this] { return at(dir) && !exists(substed); });

    // Hostile cases: each ends as SPEC says, and the window waits no longer than SPEC 4.1's 100 ms meanwhile
    // (waitsFrom, waitedMs).
    // Names that end in a blank, as WSL can make them: listed and opened as themselves, and Delete refused (5.4).
    add(L"(a folder whose name ends in a blank, with a file in it, and a file named so too)",
        [=, this] {
            CreateDirectoryW((L"\\\\?\\" + path(L"trail ")).c_str(), nullptr);
            writeFile(L"\\\\?\\" + path(L"trail \\inside.txt"));
            writeFile(L"\\\\?\\" + path(L"end "));
            refresh();
        },
        [=, this] { return idle() && listed(L"trail ") && listed(L"end "); });
    add(L"a folder whose name ends in a blank opens from the list as itself (5.4)",
        [=, this] {
            focusRow(L"trail ");
            waitsFrom();
            selfTestKey(VK_RETURN);
        },
        [=, this] {
            int stall = noteWaited();
            return at(path(L"trail ")) && listed(L"inside.txt") && stall < 100;
        });
    add(L"(back)", [=, this] { open(dir, Nav::New); }, [=, this] { return at(dir); });
    auto blankDeletes = std::make_shared<int>(0);   // turned away before a worker starts, as for a period
    add(L"Delete on a file whose name ends in a blank leaves it, and the status bar says why (5.4)",
        [=, this] {
            setMessage(L"");
            focusRow(L"end ");
            *blankDeletes = deletesStarted_;
            selfTestKey(VK_DELETE);
        },
        [=, this] {
            return deletesStarted_ == *blankDeletes && exists(L"\\\\?\\" + path(L"end ")) &&
                   message() == L"Windows can't take a name that ends in a period or a blank";
        });
    add(L"(remove them)",
        [=, this] {
            DeleteFileW((L"\\\\?\\" + path(L"trail \\inside.txt")).c_str());
            RemoveDirectoryW((L"\\\\?\\" + path(L"trail ")).c_str());
            DeleteFileW((L"\\\\?\\" + path(L"end ")).c_str());
            refresh();
        },
        [=, this] { return idle() && !listed(L"trail ") && !listed(L"end "); });
    // A device's name typed in the address bar is no program's: nothing starts, and the status bar says so (5.3).
    auto typedBefore = std::make_shared<UINT>(0);
    add(L"\"nul\" typed in the address bar starts nothing, and the status bar says it can't find it (5.3)",
        [=, this] {
            *typedBefore = commandsDone_;
            setMessage(L"");
            goTo(L"nul");
        },
        [=, this] { return commandsDone_ > *typedBefore && message() == L"Can't find \"nul\"" && at(dir); });
    add(L"(Esc puts the path back)", [=, this] { selfTestKey(VK_ESCAPE); }, [=, this] { return at(dir); });
    // Junctions, as mklink /J makes them: one that leads back to the folder it is in, opened again and again, and one
    // that leads to itself, which Windows can't follow (4.3).
    add(L"(a folder with a junction in it back to itself, and a junction that leads to itself)",
        [=, this] {
            CreateDirectoryW(path(L"loop").c_str(), nullptr);
            writeFile(path(L"loop\\in.txt"));
            makeJunction(path(L"loop\\again"), path(L"loop"));
            makeJunction(path(L"self"), path(L"self"));
            refresh();
        },
        [=, this] {
            DWORD a = GetFileAttributesW(path(L"loop\\again").c_str()), b = GetFileAttributesW(path(L"self").c_str());
            return idle() && listed(L"self") && a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT) &&
                   b != INVALID_FILE_ATTRIBUTES && (b & FILE_ATTRIBUTE_REPARSE_POINT);
        });
    add(L"a junction back to its own folder opens three deep, as itself, the window answering (4.1)",
        [=, this] {
            waitsFrom();
            open(path(L"loop\\again\\again\\again"), Nav::New);
        },
        [=, this] {
            int stall = noteWaited();
            return at(path(L"loop\\again\\again\\again")) && listed(L"in.txt") && stall < 100;
        });
    add(L"...and Enter on it there goes one deeper (4.1)",
        [=, this] {
            focusRow(L"again");
            waitsFrom();
            selfTestKey(VK_RETURN);
        },
        [=, this] {
            int stall = noteWaited();
            return at(path(L"loop\\again\\again\\again\\again")) && listed(L"in.txt") && stall < 100;
        });
    auto selfBeeps = std::make_shared<int>(0);
    add(L"Enter on a junction that leads to itself leaves the tab where it was, and the status bar says why, with a "
        L"beep (4.3)",
        [=, this] { open(dir, Nav::New); },
        [=, this] { return at(dir) && listed(L"self"); });
    add(L"(...Enter)",
        [=, this] {
            setMessage(L"");
            *selfBeeps = beeps_;
            focusRow(L"self");
            waitsFrom();
            selfTestKey(VK_RETURN);
        },
        [=, this] {
            int stall = noteWaited(L"; " + message());
            return idle() && at(dir) && message().starts_with(L"self: ") && beeps_ == *selfBeeps + 1 && stall < 100;
        });
    add(L"(remove them)",
        [=, this] {
            RemoveDirectoryW(path(L"self").c_str());
            deleteTree(path(L"loop"));
            refresh();
        },
        [=, this] { return idle() && !exists(path(L"loop")) && !exists(path(L"self")) && !listed(L"self"); });
    // A path over 260 characters (3): where Windows lets this program use long paths, it opens; where not (their
    // setting is off by default), the tab stays where it was and the status bar names the folder, with a beep (4.3).
    // Windows says which, as it decides for this process. Never a freeze.
    const std::wstring longBase = path(L"long"), longC = longBase + L"\\" + std::wstring(60, L'a') + L"\\" +
                                                         std::wstring(60, L'b') + L"\\" + std::wstring(60, L'c'),
                       longD = longC + L"\\" + std::wstring(60, L'd'), longE = longD + L"\\" + std::wstring(60, L'e');
    auto longPathsOn = [] {
        auto on = reinterpret_cast<BOOLEAN(WINAPI*)()>(
            reinterpret_cast<void (*)()>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlAreLongPathsEnabled")));
        return on && on();
    };
    auto longEnded = [=, this](const std::wstring& tried, const std::wstring& stayed, int beepsThen) {
        if (longPathsOn()) return idle() && at(tried) && listed(tried == longE ? L"deep.txt" : leafName(longE));
        return idle() && at(stayed) && message().starts_with(leafName(tried) + L": ") && beeps_ == beepsThen + 1;
    };
    auto longBeeps = std::make_shared<int>(0);
    add(L"(a folder five levels down whose path is over 260 characters, with a file in it)",
        [=] {
            CreateDirectoryW(longBase.c_str(), nullptr);
            for (const std::wstring& level : {longBase + L"\\" + std::wstring(60, L'a'),
                                               longBase + L"\\" + std::wstring(60, L'a') + L"\\" + std::wstring(60, L'b'),
                                               longC, longD, longE})
                CreateDirectoryW((L"\\\\?\\" + level).c_str(), nullptr);
            writeFile(L"\\\\?\\" + longE + L"\\deep.txt");
        },
        [=] { return exists(L"\\\\?\\" + longE + L"\\deep.txt"); });
    add(L"a path over 260 characters typed in the address bar opens where Windows lets it, and elsewhere leaves the "
        L"tab where it was and says why, the window answering (3, 4.3)",
        [=, this] {
            setMessage(L"");
            *longBeeps = beeps_;
            waitsFrom();
            goTo(longE);
        },
        [=, this] {
            int stall = waitedMs();
            selfTest_->note = std::wstring(longPathsOn() ? L"long paths on" : L"long paths off") + L", the window waited up "
                              L"to " + std::to_wstring(stall) + L" ms; " + message().substr(0, 70);
            return longEnded(longE, dir, *longBeeps) && stall < 100;
        });
    add(L"(Esc puts the path back, and the folder three levels down, under 260 characters, shown)",
        [=, this] {
            selfTestKey(VK_ESCAPE);
            open(longC, Nav::New);
        },
        [=, this] { return at(longC) && listed(leafName(longD)); });
    add(L"...and so does Enter on a folder whose path goes over 260 there (3, 4.3)",
        [=, this] {
            setMessage(L"");
            *longBeeps = beeps_;
            focusRow(leafName(longD));
            waitsFrom();
            selfTestKey(VK_RETURN);
        },
        [=, this] {
            int stall = noteWaited(L"; " + message().substr(0, 70));
            return longEnded(longD, longC, *longBeeps) && stall < 100;
        });
    add(L"(back, and remove that folder)",
        [=, this] {
            open(dir, Nav::New);
            deleteTree(L"\\\\?\\" + longBase);
        },
        [=, this] { return at(dir) && !exists(longBase); });
    // Files another program holds: a program opened with no sharing, and a file under a byte-range lock. They are
    // listed with their sizes, the program's own icon is given up on, and F5 reads them again (4.1).
    auto locks = std::make_shared<std::pair<HANDLE, HANDLE>>(INVALID_HANDLE_VALUE, INVALID_HANDLE_VALUE);
    auto lockedSize = std::make_shared<uint64_t>(0);
    add(L"(a folder with a program another program holds with no sharing, and a file under a byte-range lock)",
        [=] {
            wchar_t sys[MAX_PATH] = {};
            GetSystemDirectoryW(sys, MAX_PATH);
            CreateDirectoryW(path(L"locked").c_str(), nullptr);
            CopyFileW(joinPath(sys, L"cmd.exe").c_str(), path(L"locked\\tool.exe").c_str(), FALSE);
            writeFile(path(L"locked\\data.txt"), std::string(5000, 'd'));
            WIN32_FILE_ATTRIBUTE_DATA a{};
            GetFileAttributesExW(path(L"locked\\tool.exe").c_str(), GetFileExInfoStandard, &a);
            *lockedSize = (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
            locks->first = CreateFileW(path(L"locked\\tool.exe").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0,
                                       nullptr);
            locks->second = CreateFileW(path(L"locked\\data.txt").c_str(), GENERIC_READ | GENERIC_WRITE,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            LockFile(locks->second, 0, 0, 5000, 0);
        },
        [=] { return locks->first != INVALID_HANDLE_VALUE && locks->second != INVALID_HANDLE_VALUE; });
    auto sizesShown = [this](uint64_t tool) {
        bool toolShown = false, dataShown = false;
        for (int row = 0; row < list_.count(); ++row) {
            toolShown = toolShown || (list_.at(row).name == L"tool.exe" && list_.at(row).size == tool);
            dataShown = dataShown || (list_.at(row).name == L"data.txt" && list_.at(row).size == 5000);
        }
        return toolShown && dataShown;
    };
    add(L"files another program holds are listed with their sizes, and the held program's own icon is given up on, "
        L"the window answering (4.1)",
        [=, this] {
            waitsFrom();
            open(path(L"locked"), Nav::New);
        },
        [=, this] {
            int stall = noteWaited();
            return at(path(L"locked")) && sizesShown(*lockedSize) && list_.ownIconKnown(L"tool.exe") && stall < 100;
        });
    auto readsThen = std::make_shared<int>(0);
    add(L"...and F5 reads them again, the window answering (4.1)",
        [=, this] {
            *readsThen = loadsDone_;
            waitsFrom();
            selfTestKey(VK_F5);
        },
        [=, this] {
            int stall = noteWaited();
            return idle() && loadsDone_ > *readsThen && sizesShown(*lockedSize) && stall < 100;
        });
    add(L"(let them go, back, and remove that folder)",
        [=, this] {
            CloseHandle(std::exchange(locks->first, INVALID_HANDLE_VALUE));
            UnlockFile(locks->second, 0, 0, 5000, 0);
            CloseHandle(std::exchange(locks->second, INVALID_HANDLE_VALUE));
            open(dir, Nav::New);
            deleteTree(path(L"locked"));
        },
        [=, this] { return at(dir) && !exists(path(L"locked")); });
    // A file another program writes every 10 ms for 3 s while its folder is shown: the folder is read again a few
    // times a second meanwhile (4.5), the selection stays, and the size shown at the end is the one on disk. Windows
    // gathers the changes into a few notices a second, so a read at every notice can't show here: the burst does. A
    // read waits 400 ms after a change, so a burst of some seconds (longer on a busy PC) has at most one per 400 ms.
    auto churned = std::make_shared<std::atomic<bool>>(false);
    auto churnMs = std::make_shared<double>(0);   // how long the burst took, set before `churned`
    auto churnReads = std::make_shared<std::pair<int, int>>();   // reads before, and while it was written
    add(L"(a folder with a file in it that another thread will write)",
        [=, this] {
            CreateDirectoryW(path(L"churn").c_str(), nullptr);
            writeFile(path(L"churn\\keep.txt"));
            writeFile(path(L"churn\\busy.log"));
            open(path(L"churn"), Nav::New);
        },
        [=, this] { return at(path(L"churn")) && list_.count() == 2; });
    add(L"a file written every 10 ms while shown has its folder read again a few times a second, the selection kept, "
        L"the window answering, and its size on disk shown at the end (4.5)",
        [=, this] {
            focusRow(L"keep.txt");
            *churned = false;
            *churnReads = {loadsDone_, -1};
            waitsFrom();
            std::thread([churned, churnMs, busy = path(L"churn\\busy.log")] {
                double began = nowMs();
                for (size_t i = 1; i <= 300; ++i) {
                    writeFile(busy, std::string(i * 10, 'x'));
                    Sleep(10);
                }
                *churnMs = nowMs() - began;
                *churned = true;
            }).detach();
        },
        [=, this] {
            int stall = waitedMs();
            if (*churned && churnReads->second < 0) churnReads->second = loadsDone_ - churnReads->first;
            uint64_t shown = 0;
            for (int row = 0; row < list_.count(); ++row)
                if (list_.at(row).name == L"busy.log") shown = list_.at(row).size;
            int most = *churned ? int(*churnMs / 400) + 1 : 0;
            selfTest_->note = waitedNote(stall) + L", " + std::to_wstring(churnReads->second) + L" read(s) in " +
                              std::to_wstring(int(*churnMs)) + L" ms of writing (" + std::to_wstring(most) +
                              L" at most), size shown " + std::to_wstring(shown);
            return *churned && idle() && !refreshQueued_ && shown == 3000 && fileText(path(L"churn\\busy.log")).size() == 3000 &&
                   churnReads->second >= 3 && churnReads->second <= most &&
                   list_.selectedNames() == std::vector<std::wstring>{L"keep.txt"} && stall < 100;
        },
        15000);
    add(L"(back, and remove that folder)",
        [=, this] {
            open(dir, Nav::New);
            deleteTree(path(L"churn"));
        },
        [=, this] { return at(dir) && !exists(path(L"churn")); });
    // 100,000 files, as a read of a folder hands them in: played into a tab on an empty folder, through the same code a
    // read's reply runs (a real folder of them took over a minute to make). The window takes them in within twice
    // 4.1's 100 ms; a filter and a sort there are ten times SPEC's 10,000 (4.7), and only must not freeze it.
    // Windows tells of the folder's making a second or so late, and the read that notice asks for would replace the
    // played one: it is let in first.
    // The 100,000 are made, typed and sorted on a thread of the test's own meanwhile, as a read's worker does.
    auto hugeFirst = std::make_shared<int>(-1);   // reads done once the folder was first shown
    auto hugeRead = std::make_shared<std::pair<Listing, std::atomic<bool>>>();   // the read, and whether it is made
    add(L"(an empty folder, to show 100,000 files in, and the read its making asks for)",
        [=, this] {
            *hugeFirst = -1;
            CreateDirectoryW(path(L"huge").c_str(), nullptr);
            open(path(L"huge"), Nav::New);
            hugeRead->second = false;
            std::thread([hugeRead, key = list_.sortKey(), ascending = list_.sortAscending()] {
                CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);   // as a worker is, for the shell's type names
                std::vector<Item>& items = hugeRead->first.items;
                items.resize(100000);
                for (size_t i = 0; i < items.size(); ++i) {
                    items[i].name = L"item " + std::to_wstring(i) + L".dat";
                    items[i].size = i;
                    items[i].attrs = FILE_ATTRIBUTE_ARCHIVE;
                    items[i].modified = {DWORD(i * 10000000), 0x01D70000};
                }
                fillTypes(items);
                sortItems(items, key, ascending);
                hugeRead->first.sorted = {key, ascending};
                CoUninitialize();
                hugeRead->second = true;
            }).detach();
        },
        [=, this] {
            if (*hugeFirst < 0 && at(path(L"huge"))) *hugeFirst = loadsDone_;
            selfTest_->note = std::to_wstring(*hugeFirst < 0 ? 0 : loadsDone_ - *hugeFirst) + L" read(s) after the first";
            return at(path(L"huge")) && list_.count() == 0 && !refreshQueued_ && hugeRead->second &&
                   GetTickCount64() - selfTest_->startTick >= 3000;
        },
        30000);
    auto hugeReads = std::make_shared<int>(0);   // reads done as they were shown: none may come after
    add(L"100,000 files, read in, are shown, the window taking them in within 0.2 s (4.1, 4.7)",
        [=, this] {
            Listing huge = std::move(hugeRead->first);
            huge.path = tab().path;
            huge.written = folderWritten(huge.path);   // as it is: no change seen, so no read after
            pending_ = {++generation_, Nav::Refresh, {}, tab().id, {}, {}};
            t0 = nowMs();
            onLoaded(std::move(huge), pending_.generation);
            keyMs = nowMs() - t0;
            *hugeReads = loadsDone_;
            selfTest_->note = L"taken in in " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [=, this] { return list_.count() == 100000 && keyMs < 200; });
    add(L"filtering 100,000 files finds every match, without freezing the window (4.7)",
        [=, this] {
            t0 = nowMs();
            SetWindowTextW(filter_, L"99");
            keyMs = nowMs() - t0;
            selfTest_->note = L"filter " + std::to_wstring(int(keyMs)) + L" ms";
        },
        [=, this] {
            int expected = 0;
            for (int i = 0; i < 100000; ++i) expected += std::to_wstring(i).find(L"99") != std::wstring::npos;
            return list_.count() == expected && list_.topRow() == 0 && keyMs < 1000;
        });
    add(L"all 100,000 selected and sorted by size stay selected, the largest first, without freezing the window (4.7)",
        [=, this] {
            SetWindowTextW(filter_, L"");
            int rowsBefore = list_.count();
            list_.selectAll();
            t0 = nowMs();
            list_.setSort(SortKey::Size, false);
            keyMs = nowMs() - t0;
            selfTest_->note = L"sort " + std::to_wstring(int(keyMs)) + L" ms, " + std::to_wstring(rowsBefore) +
                              L" rows before it, " + std::to_wstring(loadsDone_ - *hugeReads) + L" read(s) since shown";
        },
        [=, this] {
            return list_.count() == 100000 && list_.selectedNames().size() == 100000 &&
                   list_.at(0).name == L"item 99999.dat" && keyMs < 1000;
        });
    add(L"(sorted by name again, back, and remove that folder)",
        [=, this] {
            list_.setSort(SortKey::Name, true);
            open(dir, Nav::New);
            RemoveDirectoryW(path(L"huge").c_str());
        },
        [=, this] { return at(dir) && !exists(path(L"huge")); });

    add(L"a status text of 70,000 characters is read back whole",
        [=, this] { setMessage(std::wstring(70000, L'x')); },
        [=, this] {
            bool whole = message() == std::wstring(70000, L'x');
            setMessage(L"");
            return whole;
        });
    // Windows makes the item of Create shortcut, Send to's zip or New's file, and Explorer's own window selects it:
    // here the one new item is selected once it shows up, unless the selection changed meanwhile (5.8). The command
    // runs as the menu runs it.
    auto shortcutsHere = [=] {
        std::vector<std::wstring> names;
        for (const Item& it : listFolder(dir, true).items)
            if (it.name.ends_with(L".lnk")) names.push_back(it.name);
        return names;
    };
    auto makeShortcutOfSelection = [=, this] {
        ranCommand();
        invokeVerb(wnd_, itemMenu(wnd_, dir, list_.selectedItems()).get(), "link", dir);
    };
    auto rowsBefore = std::make_shared<int>(0);
    auto shortcutsBefore = std::make_shared<std::vector<std::wstring>>();
    add(L"(file1.txt selected)",
        [=, this] {
            *shortcutsBefore = shortcutsHere();
            *rowsBefore = list_.count();
            focusRow(L"file1.txt");
        },
        [=, this] { return at(dir) && selectedExactly({L"file1.txt"}); });
    add(L"the one item a command of Windows' menu makes, as Create shortcut does, is selected once it shows up (5.8)",
        makeShortcutOfSelection,
        [=, this] {
            std::vector<std::wstring> chosen = list_.selectedNames();
            selfTest_->note = chosen.empty() ? L"" : L"selected " + chosen[0];
            return chosen.size() == 1 && chosen[0].starts_with(L"file1") && chosen[0].ends_with(L".lnk");
        }, 10000);
    add(L"...but not when the selection changed before it showed up (5.8)",
        [=, this] {
            focusRow(L"file1.txt");
            makeShortcutOfSelection();
            focusRow(L"sub");
        },
        [=, this] {
            std::vector<std::wstring> chosen = list_.selectedNames();
            selfTest_->note = std::to_wstring(list_.count() - *rowsBefore) + L" new, selected " +
                              (chosen.empty() ? L"none" : chosen[0]);
            return idle() && list_.count() == *rowsBefore + 2 && selectedExactly({L"sub"});
        });
    add(L"(remove those shortcuts)",
        [=, this] {
            for (const std::wstring& name : shortcutsHere())
                if (std::ranges::find(*shortcutsBefore, name) == shortcutsBefore->end()) DeleteFileW(path(name).c_str());
        },
        [=, this] { return idle() && list_.count() == *rowsBefore && shortcutsHere() == *shortcutsBefore; });
    // On an ARM64 PC, where the x64 exe runs under emulation, the thread waits in Windows' own code there, which the
    // walk can't unwind past: the line names that code alone (4.10).
    USHORT processMachine = 0, nativeMachine = 0;
    bool onArm = IsWow64Process2(GetCurrentProcess(), &processMachine, &nativeMachine) &&
                 nativeMachine == IMAGE_FILE_MACHINE_ARM64;
    add(L"a window thread stuck for 7 s leaves a line in the crash log naming where it is",
        [=] { crashLog = readCrashLog(); Sleep(7000); },
        [=, this] {
            std::string added = readCrashLog().substr(crashLog.size());
            selfTest_->note.assign(added.begin(), added.begin() + std::min<ptrdiff_t>(ptrdiff_t(added.size()), 300));
            std::replace_if(selfTest_->note.begin(), selfTest_->note.end(), [](wchar_t c) { return c < L' '; }, L' ');
            return added.find("Not responding") != std::string::npos &&
                   (onArm || added.find("exe+0x") != std::string::npos);
        }, 15000);

    // Its own timer callback, so the app's code doesn't mention the self-test (qoqdir.exe has none).
    SetTimer(wnd_, kSelfTestTimer, kTickMs, [](HWND w, UINT, UINT_PTR, DWORD) {
        reinterpret_cast<App*>(GetWindowLongPtrW(w, GWLP_USERDATA))->selfTestTick();
    });
}

// One line of the log, written at once (7.2): a hang or a crash later still leaves the steps so far.
void App::selfTestLog(const std::wstring& line) {
    HANDLE f = CreateFileW(selfTest_->logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    std::string utf8 = toUtf8(line);
    DWORD written = 0;
    WriteFile(f, utf8.data(), DWORD(utf8.size()), &written, nullptr);
    CloseHandle(f);
}

void App::selfTestTick() {
    SelfTest& t = *selfTest_;
    if (t.busy) return;   // an action is running a modal loop (e.g. a progress dialog)
    if (t.index < t.steps.size()) {
        SelfTest::Step& s = t.steps[t.index];
        if (!t.started) {
            if (loading() && !s.whileLoading) {   // let the previous load finish first
                // A load that never ends would hold back every step after it: after a minute the run fails instead.
                if (!t.heldTick) t.heldTick = GetTickCount64();
                if (GetTickCount64() - t.heldTick < 60000) return;
                ++t.failures;
                selfTestLog(L"FAIL  " + s.name + L"   (not started: a folder load never ended)\n");
                t.index = t.steps.size();
                return;
            }
            // A failed step can leave the list on the folder the test folder is in (a Backspace from it): the steps
            // after it would make, rename and paste there, among the user's own files. The run stops instead.
            if (list_.shows(parentPath(t.dir))) {
                ++t.failures;
                selfTestLog(L"FAIL  " + s.name + L"   (not started: the list shows the folder the test folder is in)\n");
                t.index = t.steps.size();
                return;
            }
            // Minimized by someone at the PC, the window shows no rows and takes no keys: every step after this would
            // fail for that alone. The run stops instead, and says why.
            if (IsIconic(wnd_) && !t.minimizedHere) {
                ++t.failures;
                selfTestLog(L"FAIL  " + s.name + L"   (not started: the test window was minimized; run the test again "
                                                 L"and leave its window be)\n");
                t.index = t.steps.size();
                return;
            }
            t.heldTick = 0;
            t.started = true;
            t.note.clear();
            SYSTEMTIME now;
            FILETIME when{};
            GetLocalTime(&now);
            SystemTimeToFileTime(&now, &when);
            t.began.emplace_back((ULONGLONG(when.dwHighDateTime) << 32) | when.dwLowDateTime, s.name);
            t.busy = true;
            if (s.act) s.act();
            t.busy = false;
            t.startTick = GetTickCount64();   // after the act: its own setup (10,000 files) is not part of the wait
        }
        // Checked at once, not on the next tick: a step that is done right away costs no wait.
        bool ok = !s.done || s.done();
        ULONGLONG elapsed = GetTickCount64() - t.startTick;
        // A folder read still out gets the minute a load gets above: a mapped drive that doesn't answer holds This PC's
        // read for 20 s or more each time Windows tries it again.
        if (!ok && (elapsed < s.timeoutMs || (loading() && elapsed < 60000))) {
            // The clipboard is shared with every program: the user's own copying may have taken it since. Copy again.
            if (s.copies) s.act();
            return;
        }
        if (!ok) ++t.failures;
        std::wstring line = (ok ? L"ok    " : L"FAIL  ") + s.name + (t.note.empty() ? L"" : L"   [" + t.note + L"]");
        if (elapsed > 500) line += L"   (slow step: " + std::to_wstring(elapsed) + L" ms)";
        selfTestLog(line + L"\n");
        ++t.index;
        t.started = false;
        return;
    }

    KillTimer(wnd_, kSelfTestTimer);
    // What the run's crash log holds goes into its log before the folder goes: a hang of 5 s names where the window's
    // thread was (4.10). The steps that remove 10,000 files can make one on a busy PC, and the 7 s hang step makes one.
    std::string logged = fileText(joinPath(t.dir, L"qoqdir-crash.log"));   // UTF-8: a DLL's name may hold any letters
    for (size_t from = 0, end; from < logged.size(); from = end + 1) {
        end = std::min(logged.find('\n', from), logged.size());
        std::string line = logged.substr(from, end - from);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        // The step it was in: the last one to begin 5 s before the line or earlier. The line comes 5 s into the wait,
        // and no step begins while the window waits; the time is in whole seconds.
        SYSTEMTIME at{};
        FILETIME lineTime{};
        sscanf(line.c_str(), "%4hu-%2hu-%2hu %2hu:%2hu:%2hu", &at.wYear, &at.wMonth, &at.wDay, &at.wHour, &at.wMinute,
               &at.wSecond);
        SystemTimeToFileTime(&at, &lineTime);
        ULONGLONG cutoff = ((ULONGLONG(lineTime.dwHighDateTime) << 32) | lineTime.dwLowDateTime) - 50000000;
        std::wstring during;
        for (const auto& [when, name] : t.began)
            if (when <= cutoff + 9999999) during = name;   // the line's second is cut down: a step in that second counts
        std::wstring wide(line.size(), L'\0');
        wide.resize(size_t(MultiByteToWideChar(CP_UTF8, 0, line.data(), int(line.size()), wide.data(), int(wide.size()))));
        selfTestLog(L"logged: " + wide + L"\n        (during: " + during + L")\n");
    }
    selfTestLog(t.failures ? std::to_wstring(t.failures) + L" step(s) FAILED\n" : L"all steps passed\n");
    if (exists(pasteMark(t.dir)))
        selfTestLog(L"its paste may have brought in files that aren't the test's: the test folder stays, and the next "
                    L"run moves it aside, to a folder of its name plus \" kept\"\n");
    else {
        CloseHandle(std::exchange(notesFile_, INVALID_HANDLE_VALUE));   // the notes' file goes with the folder
        DeleteFileW((t.dir + L"-notes.txt").c_str());
        deleteTree(t.dir);
    }
    exitCode_ = t.failures ? 1 : 0;
    PostMessageW(wnd_, WM_CLOSE, 0, 0);
}
