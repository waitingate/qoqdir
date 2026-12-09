// The settings in qoqdir.ini (5.11), read at the start and written as the window closes, and Home (5.1), kept there too.
#include "parts.h"

#include "shell.h"

#include <algorithm>

Placement placementOf(HWND wnd) {
    Placement p{};
    p.window.length = sizeof p.window;
    GetWindowPlacement(wnd, &p.window);
    p.monitor.cbSize = sizeof p.monitor;
    GetMonitorInfoW(MonitorFromWindow(wnd, MONITOR_DEFAULTTONEAREST), &p.monitor);
    p.normal = p.window.rcNormalPosition;
    OffsetRect(&p.normal, p.monitor.rcWork.left - p.monitor.rcMonitor.left,
               p.monitor.rcWork.top - p.monitor.rcMonitor.top);
    return p;
}

// qoqdir.ini's [Window] section in one read: each GetPrivateProfileStringW opens and reads the whole file again, and
// each WritePrivateProfileStringW writes it all again, which on a USB stick or a share adds up.
std::map<std::wstring, std::wstring> readIniSection(const std::wstring& ini) {
    for (DWORD size = 1024;; size = std::min<DWORD>(size * 4, 32767)) {
        std::wstring text(size, L'\0');
        DWORD n = GetPrivateProfileSectionW(L"Window", text.data(), size, ini.c_str());
        if (n + 2 < size || size == 32767) return parseIniSection(std::wstring_view(text.data(), n));   // else cut short
    }
}

// qoqdir.ini as UTF-16, which Windows then keeps: written into a file in the system's code page, a folder name with
// letters outside that page would come back as question marks (Home, 5.11). A file in the code page is turned, all its
// keys kept, by way of a new file beside it that then takes its place; none yet starts as an empty UTF-16 one.
static bool unicodeIni(const std::wstring& ini) {
    std::string bytes;
    if (HANDLE f = CreateFileW(ini.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                               0, nullptr);
        f != INVALID_HANDLE_VALUE) {
        DWORD size = GetFileSize(f, nullptr), n = 0;
        if (size != INVALID_FILE_SIZE) bytes.resize(size);
        bool read = size != INVALID_FILE_SIZE && ReadFile(f, bytes.data(), size, &n, nullptr) && n == size;
        CloseHandle(f);
        if (!read) return false;
    }
    if (bytes.starts_with("\xFF\xFE")) return true;
    std::wstring text = std::wstring(1, L'\xFEFF') + iniText(bytes);   // the mark that says UTF-16
    std::wstring temp = ini + L".new";
    HANDLE f = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0, size = DWORD(text.size() * sizeof(wchar_t));
    bool written = WriteFile(f, text.data(), size, &n, nullptr) && n == size;
    CloseHandle(f);
    if (written && MoveFileExW(temp.c_str(), ini.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    DeleteFileW(temp.c_str());
    return false;
}

// Saved at once, not as the window closes: the next start opens it (5.10); another window open now keeps the Home it
// has. A file that can't be written leaves it this window's only, and says so.
void App::setHome(const std::wstring& path) {
    chosenHome_ = path;
    setMessage(path.empty() ? std::wstring(L"Home is your user folder again")
                            : L"Home is now \"" + locationText(path) + L"\"");
    if (selfTest_) return;   // a self-test has no settings file
    if (!unicodeIni(ini_) ||
        !WritePrivateProfileStringW(L"Window", L"Home", path.empty() ? nullptr : path.c_str(), ini_.c_str()))
        warn(L"Can't save Home in " + displayName(ini_) + L": " + errorText(GetLastError()) +
             L"   (this window keeps it)");
}

// Right-click on Home: this tab's folder as Home, or the user folder again (5.1). This PC, or a tab whose folder is
// not available, can't be Home.
void App::onHomeMenu(POINT screenPt) {
    const std::wstring here = tab().path;   // the folder shown as the menu opens: a load can land while it is up
    Menu menu(CreatePopupMenu());
    bool folder = !here.empty() && !tab().unavailable;
    AppendMenuW(menu.get(), MF_STRING | (folder ? 0 : MF_GRAYED), 1, L"Make this folder Home");
    AppendMenuW(menu.get(), MF_STRING | (chosenHome_.empty() ? MF_GRAYED : 0), 2, L"Reset Home to user folder");
    homeChoice(TrackPopupMenuEx(menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, wnd_, nullptr), here);
}

void App::homeChoice(int cmd, const std::wstring& here) {
    if (cmd == 1) setHome(here);
    if (cmd == 2) setHome(L"");
}

// Missing, not a number, or far off any screen (a damaged file: a value stays within +/-100000, so sums like x + w
// don't overflow): the fallback. The window numbers in qoqdir.ini.
int App::iniNumber(const std::wstring& key, int fallback) const {
    auto found = iniValues_.find(toLower(key));
    if (found == iniValues_.end()) return fallback;
    const wchar_t* text = found->second.c_str();
    wchar_t* end = nullptr;
    long value = wcstol(text, &end, 10);
    return end != text && *end == 0 && value >= -100000 && value <= 100000 ? int(value) : fallback;
}

std::pair<SortKey, bool> App::savedSort() const {
    int column = iniNumber(L"SortColumn", 0);   // out of range falls back to Name, the default (5.11)
    return {SortKey(column >= 0 && column <= 3 ? column : 0), iniNumber(L"SortAscending", 1) != 0};
}

void App::loadSettings(const CommandLine& cmd, const StartAsk& ask, bool quiet) {
    treeWidth_ = iniNumber(L"TreeWidth", 220);
    notesShown_ = iniNumber(L"NotesShown", 1) != 0;
    notesHeight_ = iniNumber(L"NotesHeight", 190);
    askNotes_ = iniNumber(L"AskNotes", 1) != 0;
    showTree(iniNumber(L"TreeShown", 1) != 0);
    list_.setShowHidden(iniNumber(L"ShowHidden", 0) != 0);
    auto [key, ascending] = savedSort();
    list_.setSort(key, ascending);
    const int defaults[] = {320, 150, 170, 90};
    std::vector<int> widths;
    for (int i = 0; i < 4; ++i) {
        // Below zero or wider than any screen, a width is a damaged file's (5.11): the list would take -1 as an
        // order to fit the column to its text, and has none yet. 0 too: 0.3.5 saved that after a close in icons.
        int width = iniNumber(L"Column" + digits(i), defaults[i]);
        widths.push_back(scale(width > 0 && width <= 10000 ? width : defaults[i], dpi_));
    }
    list_.setColumnWidths(widths);
    showIcons(iniNumber(L"IconView", 0) != 0);

    // Tabs are not remembered: the command line's folders, or Home (5.10), as chosen (read in create).
    for (const auto& folder : cmd.folders) tabs_.push_back(makeTab(folder));
    if (tabs_.empty()) {
        homeStarting_ = !chosenHome_.empty();
        tabs_.push_back(makeTab(home()));
    }
    active_ = 0;

    // The window is already at its place and size (create). Only show it now, maximized if asked (Open in new
    // window, 5.8) or saved. Windows maximizes a window only by giving it the focus, which a quiet start may not take:
    // it shows at its normal place then, and a close keeps Maximized=1 unless it was maximized meanwhile.
    bool maximized = ask.place ? ask.maximized : iniNumber(L"Maximized", 0) != 0;
    keepMaximized_ = quiet && maximized;
    ShowWindow(wnd_, quiet ? SW_SHOWNOACTIVATE : maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
}

void App::saveSettings() {
    if (selfTest_) return;   // only numbers are saved: a plain ini file is fine
    // Only what differs from the file as it is now, which another window may have written since this one started.
    std::map<std::wstring, std::wstring> onDisk = readIniSection(ini_);
    auto number = [&](const std::wstring& key, int value) {
        std::wstring text = digits(value);
        auto found = onDisk.find(toLower(key));
        if (found == onDisk.end() || found->second != text)
            WritePrivateProfileStringW(L"Window", key.c_str(), text.c_str(), ini_.c_str());
    };

    Placement p = placementOf(wnd_);
    const RECT& r = p.normal;
    number(L"X", r.left);
    number(L"Y", r.top);
    number(L"Width", r.right - r.left);
    number(L"Height", r.bottom - r.top);
    // Also when minimized.
    bool maximized =
        keepMaximized_ || p.window.showCmd == SW_SHOWMAXIMIZED || (p.window.flags & WPF_RESTORETOMAXIMIZED);
    number(L"Maximized", maximized ? 1 : 0);
    number(L"TreeWidth", treeWidth_);
    number(L"TreeShown", treeShown_ ? 1 : 0);
    number(L"IconView", list_.icons() ? 1 : 0);
    number(L"NotesShown", notesShown_ ? 1 : 0);
    number(L"NotesHeight", notesHeight_);
    number(L"NotesPage", notePage_ + 1);
    // Written when it is chosen (mayRun), and here only into a file that has none: a window that still asks would undo
    // another's "Don't ask again" as it closes, and one that no longer asks the AskNotes=1 the user wrote (5.11).
    if (!onDisk.contains(L"asknotes")) number(L"AskNotes", 1);
    number(L"ShowHidden", list_.showHidden() ? 1 : 0);
    number(L"SortColumn", int(list_.sortKey()));
    number(L"SortAscending", list_.sortAscending() ? 1 : 0);
    std::vector<int> widths = list_.columnWidths();
    for (size_t i = 0; i < widths.size(); ++i)
        number(L"Column" + digits(i), unscale(widths[i], dpi_));
}
