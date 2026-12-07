// The main window (app.h): what the user does in it, and how the folder loads come back to it.
#include "app.h"

#include "crashlog.h"
#include "shell.h"

#include <dbt.h>
#include <dwmapi.h>
#include <initguid.h>
#include <oleacc.h>
#include <richedit.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <optional>
#include <set>

namespace {

enum : int { ID_BACK = 100, ID_FORWARD, ID_UP, ID_ADDRESS, ID_FILTER, ID_TABS, ID_PLUS, ID_TREE, ID_LIST, ID_STATUS, ID_REFRESH, ID_NOTES, ID_NOTESBAR, ID_HOME };
// The numbers from WM_APP_CHANGED on are the folder watch's, a new one for each watch: a notice the old one sent before
// it went is told from the new one's, which it would otherwise look like.
constexpr UINT kWatchMessages = 16;
// The tab bar's own press and close carry this in lParam: their numbers are in the WM_APP range, which other
// programs broadcast in too. A drag along the bar comes only while the bar holds the mouse.
constexpr LPARAM kFromTabBar = 0x716F71;
// So do the workers' replies that carry no object, only how it went in wParam (4.10).
constexpr LPARAM kFromWorker = 0x716F72;
// And a press on the picked items at the status bar's right end (5.13): another program's broadcast would open their
// menu, or drag them out with no button down and drop them where the mouse is.
constexpr LPARAM kFromStatusBar = 0x716F73;

constexpr size_t kMaxHistory = 100;

// The newest load, for the load threads: a replaced one stops reading (4.2). Global: a thread can outlive the window.
std::atomic<UINT> g_newestLoad{0};
std::atomic<UINT> g_keptLoad{0};   // a tab switch's load a move took over: it reads on all the same (App::kept_)

// Explorer's colours (5.2): white where the files, folders and notes are, a light gray round them.
constexpr COLORREF kWindow = RGB(243, 243, 243);       // the toolbar, the gaps between the panels, the current tab
constexpr COLORREF kContent = RGB(255, 255, 255);      // the list, the tree and the notes
constexpr COLORREF kHint = RGB(160, 160, 160);         // the empty filter box's funnel: there, but quiet (5.1)
constexpr COLORREF kLine = RGB(229, 229, 229);         // the line under each row of the list: there, but quiet (5.2)
constexpr COLORREF kButtonHot = RGB(204, 232, 255);    // a button under the mouse, framed in kButtonFrame (5.1)
constexpr COLORREF kButtonFrame = RGB(153, 209, 255);  // and the whole of one pressed
constexpr COLORREF kTabBar = RGB(227, 227, 227);       // the tab bars, and the tabs on them that are not current (5.2)
constexpr COLORREF kTabText = RGB(96, 96, 96);         // their names: lighter than the current one's, still clear
constexpr COLORREF kTabEdge = RGB(209, 209, 209);      // the current tab's outline

bool highContrastOn() {
    HIGHCONTRASTW hc{sizeof hc, 0, nullptr};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON);
}

// dwmapi.dll is loaded, not imported, as uxtheme.dll is (setTheme): Windows looks for an imported DLL next to the exe
// first. Null where the function is missing.
template <typename F> F dwm(const char* name) {
    static HMODULE dll = nullptr;   // loaded once, here: an initializer that calls would need a guard
    if (!dll) dll = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return reinterpret_cast<F>(reinterpret_cast<void (*)()>(dll ? GetProcAddress(dll, name) : nullptr));
}
constexpr DWORD kCaptionColor = 35;               // DWMWA_CAPTION_COLOR, Windows 11's, not in MinGW's header
constexpr COLORREF kDefaultCaption = 0xFFFFFFFF;  // DWMWA_COLOR_DEFAULT: the caption Windows gives

// Draws with `paint` into a bitmap first, then all at once, so it never shows half drawn; every pixel opaque. In the
// title bar (5.1) Windows lays the window over its frame by each pixel's alpha, which GDI leaves at 0: what GDI drew
// there would not show.
template <typename Paint> void paintOpaque(HDC dc, int w, int h, Paint paint) {
    if (w <= 0 || h <= 0) return;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;   // top down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (mem && bitmap) {
        HGDIOBJ old = SelectObject(mem, bitmap);
        paint(mem);
        GdiFlush();
        for (size_t i = 3, n = size_t(w) * size_t(h) * 4; i < n; i += 4) static_cast<BYTE*>(bits)[i] = 255;
        BitBlt(dc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
    } else {
        paint(dc);   // no memory for the bitmap: drawn straight, which shows outside the title bar
    }
    if (bitmap) DeleteObject(bitmap);
    if (mem) DeleteDC(mem);
}

bool is(const std::wstring& verb, const wchar_t* name) { return _wcsicmp(verb.c_str(), name) == 0; }
// The menu verbs that open an item, here or in a new tab (or window): Qoqdir opens folders itself.
bool isOpenVerb(const std::wstring& verb) { return is(verb, L"open") || is(verb, L"explore"); }
// opennewprocess is Explorer's "Open in new process": like a new window, so a background tab here, not an Explorer
// window (4.4).
bool isNewTabVerb(const std::wstring& verb) {
    return is(verb, L"opennewtab") || is(verb, L"opennewwindow") || is(verb, L"opennewprocess");
}

// The text cut to fit 'width' pixels on 'dc', ending in "…" if it was longer. Windows counts the two halves of an
// emoji as one character, so the cut never splits one.
std::wstring fitText(HDC dc, const std::wstring& text, int width) {
    int fit = 0;
    SIZE size{};
    GetTextExtentExPointW(dc, text.c_str(), int(text.size()), width, &fit, nullptr, &size);
    if (fit >= int(text.size())) return text;
    GetTextExtentPoint32W(dc, L"…", 1, &size);
    GetTextExtentExPointW(dc, text.c_str(), int(text.size()), width - size.cx, &fit, nullptr, &size);
    return text.substr(0, size_t(fit)) + L"…";
}

void focusEdit(HWND edit) {   // with its text selected, ready to be typed over or corrected
    SetFocus(edit);
    SendMessageW(edit, EM_SETSEL, 0, -1);
}

// Ctrl+Backspace as in Explorer: deletes the selection or the word before the cursor (an edit box types a box).
void deleteWordBefore(HWND edit) {
    DWORD start = 0, end = 0;
    SendMessageW(edit, EM_GETSEL, WPARAM(&start), LPARAM(&end));
    std::wstring text = windowText(edit);
    if (start == end) {
        while (start > 0 && iswspace(text[start - 1])) --start;
        while (start > 0 && !iswspace(text[start - 1])) --start;
    }
    SendMessageW(edit, EM_SETSEL, start, end);
    SendMessageW(edit, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
}

// A shortcut's target that opens in a tab: a full path, of a folder or a file (the loader tells which, on its thread),
// or This PC (""). Anything else is for Windows.
bool opensInTab(const std::optional<ShortcutTarget>& target) {
    return target && (target->path.empty() || isAbsolutePath(target->path));
}

// The window's place and its monitor. `normal` is the place it goes back to when maximized or minimized, in screen
// coordinates, as a window is made at: Windows counts it from the work area's corner, which a taskbar at the top or
// left moves by its size.
struct Placement {
    WINDOWPLACEMENT window;
    MONITORINFO monitor;
    RECT normal;
};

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

int tabAt(HWND bar, POINT screenPt) {   // the tab under a point on the screen, or -1
    TCHITTESTINFO hit{};
    hit.pt = screenPt;
    ScreenToClient(bar, &hit.pt);
    return TabCtrl_HitTest(bar, &hit);
}

// The tab bar's colour, for what lies beside it in its row ("+").
HBRUSH tabRowBrush() {
    static HBRUSH bar = nullptr;   // made once, as applyColors makes its gray
    if (!bar) bar = CreateSolidBrush(kTabBar);
    return highContrastOn() ? GetSysColorBrush(COLOR_BTNFACE) : bar;
}

// Both tab bars, for folders and for notes, are drawn here, as Explorer's tabs look, rather than in Windows' plain
// look, where the current tab was hardly whiter than the others (5.2): the others on a darker bar, the current one
// outlined and joined to what is under it, in its colour (`toContent`: the notes' white; else the toolbar's gray). A
// high-contrast theme gives the colours.
void paintTabs(HWND bar, HDC dc, bool toContent) {
    UINT dpi = GetDpiForWindow(bar);
    bool hc = highContrastOn();
    RECT rc{};
    GetClientRect(bar, &rc);
    auto fill = [dc](RECT r, COLORREF color) {
        SetDCBrushColor(dc, color);
        FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    };
    fill(rc, hc ? GetSysColor(COLOR_BTNFACE) : kTabBar);
    HGDIOBJ old = SelectObject(dc, reinterpret_cast<HGDIOBJ>(SendMessageW(bar, WM_GETFONT, 0, 0)));
    SetBkMode(dc, TRANSPARENT);
    for (int i = 0, n = TabCtrl_GetItemCount(bar); i < n; ++i) {
        RECT r{};
        TabCtrl_GetItemRect(bar, i, &r);
        bool current = i == TabCtrl_GetCurSel(bar);
        if (current) {
            r.bottom = rc.bottom;
            COLORREF edge = hc ? GetSysColor(COLOR_GRAYTEXT) : kTabEdge;
            fill(r, edge);
            COLORREF inside = hc ? GetSysColor(COLOR_WINDOW) : toContent ? kContent : kWindow;
            fill({r.left + 1, r.top + 1, r.right - 1, r.bottom}, inside);
        }
        wchar_t text[MAX_PATH]{};
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = text;
        item.cchTextMax = MAX_PATH;
        TabCtrl_GetItem(bar, i, &item);
        SetTextColor(dc, current ? GetSysColor(COLOR_WINDOWTEXT) : hc ? GetSysColor(COLOR_BTNTEXT) : kTabText);
        RECT words{r.left + scale(6, dpi), r.top, r.right, r.bottom};
        DrawTextW(dc, text, -1, &words, DT_SINGLELINE | DT_VCENTER);   // && shows as &, as the control drew it
    }
    SelectObject(dc, old);
}

// Draws a tab bar (paintTabs) opaque (paintOpaque). All of it: as another tab becomes current the control asks only
// for the tabs again, while the current one reaches the bar's foot.
LRESULT CALLBACK tabPaintProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR toContent) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PRINTCLIENT) paintTabs(h, reinterpret_cast<HDC>(wp), toContent);
    if (msg != WM_PAINT) return msg == WM_PRINTCLIENT ? 0 : DefSubclassProc(h, msg, wp, lp);
    InvalidateRect(h, nullptr, FALSE);
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT rc{};
    GetClientRect(h, &rc);
    paintOpaque(dc, rc.right, rc.bottom, [&](HDC mem) { paintTabs(h, mem, toContent); });
    EndPaint(h, &ps);
    return 0;
}

// A control that Windows draws, in the title bar: "+" and the tabs' scroll arrows, drawn opaque (paintOpaque).
LRESULT CALLBACK opaqueProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (msg != WM_PAINT) return DefSubclassProc(h, msg, wp, lp);
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT rc{};
    GetClientRect(h, &rc);
    paintOpaque(dc, rc.right, rc.bottom, [&](HDC mem) {
        DefSubclassProc(h, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(mem), PRF_CLIENT | PRF_ERASEBKGND);
    });
    EndPaint(h, &ps);
    return 0;
}

// When a middle-click last closed a tab. One on the bar beside the tabs opens a tab, but not at once after that: it is
// a second click on the room the closed last tab leaves, as when closing tabs from the end (5.2).
DWORD middleClosedAt = 0;
bool middleOpens() { return DWORD(GetMessageTime()) - middleClosedAt > GetDoubleClickTime(); }

// The tab bar. A press is handled here, not by the control: it makes the tab current at once and starts a drag along
// the bar that moves it. A middle-click closes a tab, and on the empty part of the bar opens one, as a double-click
// there does: the "+" button (in the title bar that part is the title bar's, and the window answers a middle-click).
LRESULT CALLBACK tabBarProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR inTitleBar) {
    TCHITTESTINFO hit{};
    hit.pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    switch (msg) {
    case WM_NCHITTEST:   // off the tabs the control answers "not mine": there the title bar is (5.1), or else the bar
        return *reinterpret_cast<const bool*>(inTitleBar) ? DefSubclassProc(h, msg, wp, lp) : HTCLIENT;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        if (int index = TabCtrl_HitTest(h, &hit); index >= 0) {
            if (index != TabCtrl_GetCurSel(h)) SendMessageW(GetParent(h), WM_APP_PRESSTAB, WPARAM(index), kFromTabBar);
            SetCapture(h);   // the drag lasts until the button comes up, even outside the bar
        } else if (msg == WM_LBUTTONDBLCLK) {
            PostMessageW(GetParent(h), WM_COMMAND, MAKEWPARAM(ID_PLUS, BN_CLICKED), 0);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (int over = TabCtrl_HitTest(h, &hit); over >= 0 && GetCapture() == h && (wp & MK_LBUTTON))
            SendMessageW(GetParent(h), WM_APP_DRAGTAB, WPARAM(over), lp);
        break;
    case WM_LBUTTONUP:
        if (GetCapture() == h) ReleaseCapture();
        return 0;
    case WM_MBUTTONUP:
        if (int index = TabCtrl_HitTest(h, &hit); index >= 0) {
            middleClosedAt = DWORD(GetMessageTime());
            PostMessageW(GetParent(h), WM_APP_CLOSETAB, WPARAM(index), kFromTabBar);
        } else if (middleOpens()) {
            PostMessageW(GetParent(h), WM_COMMAND, MAKEWPARAM(ID_PLUS, BN_CLICKED), 0);
        }
        return 0;
    }
    return DefSubclassProc(h, msg, wp, lp);
}

// The status bar's right end, "3 items picked" while there are some (5.13): pressed and moved, it drags them out;
// clicked with either button, it shows their menu.
LRESULT CALLBACK statusProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    RECT end{};
    POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    if ((msg != WM_LBUTTONDOWN && msg != WM_RBUTTONUP) || SendMessageW(h, SB_GETPARTS, 0, 0) != 3 ||
        !SendMessageW(h, SB_GETRECT, 2, reinterpret_cast<LPARAM>(&end)) || !PtInRect(&end, pt))
        return DefSubclassProc(h, msg, wp, lp);
    ClientToScreen(h, &pt);
    bool drag = msg == WM_LBUTTONDOWN && DragDetect(h, pt);
    SendMessageW(GetParent(h), WM_APP_PICKED, drag, kFromStatusBar);
    return 0;
}

// Middle-click in the file list or the tree: tell the main window where (screen coordinates).
LRESULT CALLBACK middleClickProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (msg == WM_MBUTTONUP) {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ClientToScreen(h, &pt);
        PostMessageW(GetParent(h), WM_APP_MIDDLECLICK, reinterpret_cast<WPARAM>(h), MAKELPARAM(pt.x, pt.y));
        return 0;
    }
    return DefSubclassProc(h, msg, wp, lp);
}

// While the filter box is empty, a small pale funnel at its right end says what it is, quieter than a word (5.1). It
// is the Back button's icon font's, drawn over what the box paints, and for WM_PRINTCLIENT too. The empty notes
// (`notes` set) say their name the same way, in the address bar's font, where their text will start (5.12).
LRESULT CALLBACK hintProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR notes) {
    LRESULT r = DefSubclassProc(h, msg, wp, lp);
    if ((msg == WM_PAINT || msg == WM_PRINTCLIENT) && GetWindowTextLengthW(h) == 0) {
        HDC dc = msg == WM_PAINT ? GetDC(h) : reinterpret_cast<HDC>(wp);
        int saved = SaveDC(dc);
        RECT rc;
        GetClientRect(h, &rc);
        rc.right -= scale(4, GetDpiForWindow(h));
        POINTL start{};
        if (notes) SendMessageW(h, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&start), 0);
        HWND fontOf = GetDlgItem(GetParent(h), notes ? ID_ADDRESS : ID_BACK);
        SelectObject(dc, reinterpret_cast<HGDIOBJ>(SendMessageW(fontOf, WM_GETFONT, 0, 0)));
        SetTextColor(dc, highContrastOn() ? GetSysColor(COLOR_GRAYTEXT) : kHint);
        SetBkMode(dc, TRANSPARENT);
        if (notes) TextOutW(dc, start.x, start.y, L"Notes", 5);
        else DrawTextW(dc, L"\uE71C", 1, &rc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);   // the funnel
        RestoreDC(dc, saved);
        if (msg == WM_PAINT) ReleaseDC(h, dc);
    }
    return r;
}

// While a question is up: an Enter that is a held key's repeat (bit 30, the key was down already) is no answer, so the
// key that asked can't answer as well.
LRESULT CALLBACK heldEnter(int code, WPARAM wp, LPARAM lp) {
    auto* m = reinterpret_cast<const MSG*>(lp);
    bool held = code >= 0 && m->message == WM_KEYDOWN && m->wParam == VK_RETURN && (m->lParam & (1 << 30));
    return held ? TRUE : CallNextHookEx(nullptr, code, wp, lp);
}

// The answer to a question asked with heldEnter in place (mayRun, activate).
template <class Ask>
auto ignoringHeldEnter(Ask ask) {
    HHOOK held = SetWindowsHookExW(WH_MSGFILTER, heldEnter, nullptr, GetCurrentThreadId());
    auto answer = ask();
    if (held) UnhookWindowsHookEx(held);
    return answer;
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
bool unicodeIni(const std::wstring& ini) {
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

}  // namespace

// ---------------------------------------------------------------- setup

// What the program that started this one asked of its window, in STARTUPINFO: no focus, as a script's
// SW_SHOWNOACTIVATE asks (the command-line checks use it, 5.10: the window then opens behind whatever has the focus),
// and a place and size, as Open in new window gives (5.8), taken only when that is on a monitor.
App::StartAsk App::startAsk() {
    STARTUPINFOW si{};
    si.cb = sizeof si;
    GetStartupInfoW(&si);
    StartAsk ask;
    bool show = si.dwFlags & STARTF_USESHOWWINDOW;
    ask.quiet = show && (si.wShowWindow == SW_SHOWNOACTIVATE || si.wShowWindow == SW_SHOWMINNOACTIVE ||
                         si.wShowWindow == SW_SHOWNA);
    ask.maximized = show && si.wShowWindow == SW_SHOWMAXIMIZED;
    // Summed as DWORDs, which wrap: nonsense from the program that started this one can't trip the overflow trap.
    RECT place{LONG(si.dwX), LONG(si.dwY), LONG(si.dwX + si.dwXSize), LONG(si.dwY + si.dwYSize)};
    if ((si.dwFlags & STARTF_USEPOSITION) && (si.dwFlags & STARTF_USESIZE) &&
        MonitorFromRect(&place, MONITOR_DEFAULTTONULL))
        ask.place = StartAsk::Place{int(si.dwX), int(si.dwY), int(si.dwXSize), int(si.dwYSize)};
    return ask;
}

bool App::create(HINSTANCE instance, const CommandLine& cmd) {
    std::wstring exe = exePath();
    // A self-test has no settings: it reads from a file that does not exist, so every value is a default.
    ini_ = cmd.selfTest ? L"?" : joinPath(parentPath(exe), toLower(kAppName) + L".ini");
    iniValues_ = readIniSection(ini_);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));   // qoqdir.rc; Windows takes the title bar's small one from it too
    wc.lpszClassName = kAppName;
    RegisterClassExW(&wc);

    // Where to make the window: where the program that started this one asked (Open in new window, 5.8), else the
    // saved place when it is on a monitor, else the default. Made there and not moved after, Windows does not rescale
    // it (WM_DPICHANGED) and change its size, which it would for a place on a monitor of other scaling (5.11).
    StartAsk ask = startAsk();
    UINT sysDpi = GetDpiForSystem();
    StartAsk::Place at{CW_USEDEFAULT, CW_USEDEFAULT, scale(1100, sysDpi), scale(700, sysDpi)};
    if (ask.place) {
        at = *ask.place;
    } else {
        // The size as Windows will cut it: with a width far over the screens', any place would look to be on one.
        int w = std::min(iniNumber(L"Width", 0), GetSystemMetrics(SM_CXMAXTRACK)), x = iniNumber(L"X", 0);
        int h = std::min(iniNumber(L"Height", 0), GetSystemMetrics(SM_CYMAXTRACK)), y = iniNumber(L"Y", 0);
        RECT r{x, y, x + w, y + h};   // a place on a monitor that is gone (a laptop undocked) falls back to the default
        if (w > 0 && h > 0 && MonitorFromRect(&r, MONITOR_DEFAULTTONULL)) at = {x, y, w, h};
    }
    CreateWindowExW(0, wc.lpszClassName, kAppName, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, at.x, at.y, at.width,
                    at.height, nullptr, nullptr, instance, this);
    if (!wnd_) return false;
    dpi_ = GetDpiForWindow(wnd_);

    auto make = [&](const wchar_t* cls, const wchar_t* text, DWORD style, DWORD exStyle, int id) {
        return CreateWindowExW(exStyle, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, wnd_,
                               reinterpret_cast<HMENU>(INT_PTR(id)), instance, nullptr);
    };
    back_ = make(L"BUTTON", L"\uE72B", BS_PUSHBUTTON, 0, ID_BACK);   // Explorer's arrow icons (applyFont)
    forward_ = make(L"BUTTON", L"\uE72A", BS_PUSHBUTTON, 0, ID_FORWARD);
    up_ = make(L"BUTTON", L"\uE74A", BS_PUSHBUTTON, 0, ID_UP);
    refresh_ = make(L"BUTTON", L"\uE72C", BS_PUSHBUTTON, 0, ID_REFRESH);
    home_ = make(L"BUTTON", L"\uE80F", BS_PUSHBUTTON, 0, ID_HOME);   // the house
    address_ = make(WC_EDITW, L"", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, ID_ADDRESS);
    filter_ = make(WC_EDITW, L"", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, ID_FILTER);
    // Windows' tabs, drawn here (paintTabs), all one width (showTabs).
    tabBar_ = make(WC_TABCONTROLW, L"", TCS_FOCUSNEVER | WS_CLIPCHILDREN, 0, ID_TABS);
    plus_ = make(L"BUTTON", L"+", BS_PUSHBUTTON, 0, ID_PLUS);
    // The buttons flat, as a toolbar's: their icon on the window's gray (WM_CTLCOLORBTN), framed under the mouse (5.1).
    for (HWND b : {back_, forward_, up_, refresh_, home_, plus_}) setTheme(b, nullptr, L"Toolbar");
    SetWindowSubclass(plus_, opaqueProc, 1, 0);   // it can be in the title bar
    // Bookmarks are shortcuts in a folder next to the exe (in a self-test: in the test folder).
    std::wstring bookmarks = joinPath(cmd.selfTest ? cmd.folders.at(0) : parentPath(exe), L"Bookmarks");
    CreateDirectoryW(bookmarks.c_str(), nullptr);   // fails harmlessly if it exists
    tree_.create(wnd_, ID_TREE, WM_APP_TREE, WM_APP_TREE_ICONS, kTreeTimer, bookmarks);
    list_.create(wnd_, ID_LIST, WM_APP_WANTICONS, WM_APP_ICONS);
    // The notes (5.12): Windows' rich edit box as plain text, which takes and gives dragged text by itself. Their file
    // lies next to the exe (a self-test's: beside the test folder, whose files the steps count) and stays open, for
    // others to read only: the first window to open it has the notes to write. A later one, or one in a folder that
    // can't be written to, shows them to read only, if they are there (followNotes).
    notesPath_ = cmd.selfTest ? cmd.folders.at(0) + L"-notes.txt"
                              : joinPath(parentPath(exe), toLower(kAppName) + L"-notes.txt");
    if ((takeNotes() || exists(notesPath_)) && LoadLibraryExW(L"msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        notes_ = make(MSFTEDIT_CLASS, L"", WS_VSCROLL | WS_TABSTOP | ES_MULTILINE | ES_AUTOVSCROLL, 0, ID_NOTES);
        SetWindowSubclass(notes_, hintProc, 1, 1);
        SendMessageW(notes_, EM_SETTEXTMODE, TM_PLAINTEXT, 0);   // no fonts, colours or pictures, typed or pasted
        SendMessageW(notes_, EM_EXLIMITTEXT, 0, 1 << 20);
        serveNotes(notes_);
        // Over them a strip of tabs, a number for each note and "+" for a new one. The note shown last is shown again
        // (5.11), or the last there is.
        notesBar_ = make(WC_TABCONTROLW, L"", TCS_FOCUSNEVER | TCS_TOOLTIPS | WS_CLIPCHILDREN, 0, ID_NOTESBAR);
        SetWindowSubclass(notesBar_, tabPaintProc, 2, 1);   // its current tab joined to the notes' white
        notePage_ = std::max(iniNumber(L"NotesPage", 1), 1) - 1;
        followNotes(false);
        notePage_ = std::min(notePage_, int(notePages_.size()) - 1);   // also when their file was not read; the strip
        SendMessageW(notes_, EM_SETEVENTMASK, 0, ENM_CHANGE);           // is named when the font is set (applyFont)   // from now on: a change is the user's, to be saved
    }
    status_ = make(STATUSCLASSNAMEW, L"", SBARS_SIZEGRIP, 0, ID_STATUS);
    // Each button's tooltip, and the filter box's, says what it does and its key, and screen readers read the same as
    // its name (5.1).
    tips_ = CreateWindowExW(0, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP, CW_USEDEFAULT, CW_USEDEFAULT,
                            CW_USEDEFAULT, CW_USEDEFAULT, wnd_, nullptr, instance, nullptr);
    Com<IAccPropServices> names;   // its IID by hand: MinGW's oleacc.h gives it no __uuidof for IID_PPV_ARGS
    CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_INPROC_SERVER, IID_IAccPropServices,
                     reinterpret_cast<void**>(names.put()));
    const std::pair<HWND, const wchar_t*> named[] = {{back_, L"Back (Alt+Left)"}, {forward_, L"Forward (Alt+Right)"},
                                                      {up_, L"Up (Backspace)"}, {refresh_, L"Refresh (F5)"},
                                                      {home_, L"Home (Alt+Home)"}, {filter_, L"Filter (Ctrl+F)"}};
    for (auto [h, text] : named) {
        TTTOOLINFOW ti{};
        ti.cbSize = sizeof ti;
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd = wnd_;
        ti.uId = reinterpret_cast<UINT_PTR>(h);
        ti.lpszText = const_cast<wchar_t*>(text);
        SendMessageW(tips_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
        if (names) names->SetHwndPropStr(h, OBJID_CLIENT, CHILDID_SELF, PROPID_ACC_NAME, text);
    }

    SetWindowSubclass(tabBar_, tabBarProc, 1, reinterpret_cast<DWORD_PTR>(&captionTabs_));
    SetWindowSubclass(tabBar_, tabPaintProc, 2, 0);
    SetWindowSubclass(status_, statusProc, 1, 0);
    pickDrop_ = newPickDrop([this](IDataObject* data) { pick(data); }, [this] { return pickedOut_; });
    SetWindowSubclass(filter_, hintProc, 1, 0);
    SetWindowSubclass(list_.hwnd(), middleClickProc, 1, 0);
    SetWindowSubclass(tree_.hwnd(), middleClickProc, 1, 0);
    // Drops land in the folder row under the pointer (or a shortcut's folder), which lights up, or else in the folder
    // shown; never in This PC. The drop target itself refuses a folder the files would go back to (4.8): over a file's
    // row or the empty space, the folder they come from, and the row of a folder they carry. A folder shown on the
    // network (whose rows take no drop) waits for its server to answer a worker (4.1).
    listDrop_ = newDropTarget(wnd_, [this](const POINT* pt, const auto& dragged) -> std::optional<std::wstring> {
        std::optional<std::wstring> row = list_.dropFolder(pt, dragged);
        if (!pt) dragEnded();
        else treeWhyGone();   // the drag is over the list now (5.5)
        if (!pt || list_.dir().empty() || (!row && !mayDropOn(list_.dir()))) return std::nullopt;
        return row ? row : list_.dir();
    });
    // Dropping on a tab puts the files in that tab's folder.
    tabDrop_ = newDropTarget(wnd_, [this](const POINT* pt, const auto&) { return tabDropTarget(pt); });
    // And on a folder in the tree, in that folder. A node that refuses says why in the status bar (5.5).
    // dropBack walks all the paths dragged: worked out once for each node, not at every move of the mouse.
    treeDrop_ = newDropTarget(wnd_, [this, seen = std::optional<std::wstring>(), back = std::optional<DropBack>()](
                                        const POINT* pt, const auto& dragged) mutable -> std::optional<std::wstring> {
        std::optional<std::wstring> dir = tree_.dropTarget(pt);
        if (!pt) {   // the drag is over: the next one carries other paths
            seen.reset();
            back.reset();
        }
        if (dir != seen) {
            seen = dir;
            back = dir ? dropBack(*dir, dragged) : std::nullopt;
        }
        std::wstring over;
        if ((!dir || back) && pt && tree_.pathAt(*pt, &over)) {
            treeWhy_ = back == DropBack::source ? L"The files come from there"
                       : back                    ? L"A folder can't go into itself"
                                                 : L"Only a folder on this PC takes a drop";
            setMessage(treeWhy_);
        } else if (dir && !back) {
            treeWhyGone();   // over a node that takes the drop: the why of one before goes
        }
        return dir;
    });

    // Text dropped on the address bar, from the notes or another program, is put there to go to or to run, with the
    // focus: Enter does it, never the drop itself (5.3).
    addressDrop_ = newTextDrop([this](const std::wstring& text) {
        SetWindowTextW(address_, text.c_str());
        focusEdit(address_);
    });

    applyColors(highContrastOn());
    applyFont();
    applyFrame();
    tree_.fill();

    bool quiet = cmd.selfTest || ask.quiet;   // a self-test never steals the focus, however it was started (7.2)
    loadSettings(cmd, ask, quiet);
    layout();
    showTab();
    // Only now, with the first folder's read out: these took 80 ms (the Bookmarks watch 57 of them), which the read
    // now runs alongside instead of after.
    bookmarksWatch_ = FolderWatch(wnd_, WM_APP_BOOKMARKS, bookmarks);
    SHAutoComplete(address_, SHACF_FILESYS_DIRS);
    RegisterDragDrop(list_.hwnd(), listDrop_.get());
    RegisterDragDrop(tabBar_, tabDrop_.get());
    RegisterDragDrop(tree_.hwnd(), treeDrop_.get());
    RegisterDragDrop(address_, addressDrop_.get());
    RegisterDragDrop(status_, pickDrop_.get());
    if (!quiet) focusList();   // giving a control the focus activates the window, which a quiet start may not
    watchForHangs(wnd_);
    return true;
}

LRESULT CALLBACK App::wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* app = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        app->wnd_ = h;
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    return app ? app->onMessage(msg, wp, lp) : DefWindowProcW(h, msg, wp, lp);
}

void App::applyFont() {
    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof ncm;
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, dpi_);
    Font font(CreateFontIndirectW(&ncm.lfMessageFont));
    LOGFONTW icons = ncm.lfMessageFont;   // Back, Forward, Up and Refresh: Explorer's icons, as tall as the text
    lstrcpynW(icons.lfFaceName, L"Segoe MDL2 Assets", LF_FACESIZE);
    Font arrows(CreateFontIndirectW(&icons));
    for (HWND h : {address_, filter_, tabBar_, plus_, tree_.hwnd(), list_.hwnd(), notesBar_, notes_, status_})
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font.get()), TRUE);
    for (HWND h : {back_, forward_, up_, refresh_, home_})
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(arrows.get()), TRUE);
    // A little air beside the notes' text, set after the font: a new font puts an edit box's margins back.
    SendMessageW(notes_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(scale(6, dpi_), scale(6, dpi_)));
    font_ = std::move(font);   // the old fonts are deleted only after no control uses them
    arrowFont_ = std::move(arrows);

    HDC dc = GetDC(wnd_);
    HGDIOBJ old = SelectObject(dc, font_.get());
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(wnd_, dc);
    rowHeight_ = tm.tmHeight + scale(10, dpi_);
    tabHeight_ = tm.tmHeight + scale(12, dpi_);   // tab text plus the control's own padding
    if (notesBar_) showNotesBar();   // the notes' names cut anew, to this font's width
}

// Explorer's white and light gray, or a high-contrast theme's own colours: the theme's text could be white,
// unreadable on them.
void App::applyColors(bool highContrast) {
    static HBRUSH gray = nullptr;   // lives as long as the process; made here, not in the initializer, which needs a
    if (!gray) gray = CreateSolidBrush(kWindow);   // guard against two threads that links winpthreads in
    COLORREF color = highContrast ? GetSysColor(COLOR_WINDOW) : kContent;
    ListView_SetBkColor(list_.hwnd(), color);
    ListView_SetTextBkColor(list_.hwnd(), color);
    RedrawWindow(list_.hwnd(), nullptr, nullptr, RDW_FRAME | RDW_INVALIDATE);   // the strip in front of its rows too
    list_.setLineColor(highContrast ? GetSysColor(COLOR_GRAYTEXT) : kLine);
    TreeView_SetBkColor(tree_.hwnd(), color);
    SendMessageW(notes_, EM_SETBKGNDCOLOR, 0, LPARAM(color));
    SetClassLongPtrW(wnd_, GCLP_HBRBACKGROUND, LONG_PTR(highContrast ? GetSysColorBrush(COLOR_WINDOW) : gray));
    InvalidateRect(wnd_, nullptr, TRUE);
}

// Where Windows takes a caption colour (Windows 11), the tabs go in the title bar, as in Explorer: Windows' own caption
// buttons at its right, on a frame in the tab bar's gray, and the window's title and icon only on the taskbar (5.1).
// Windows 10 and a high-contrast theme keep the title bar as it was, the tabs under it.
void App::applyFrame() {
    auto setAttribute = dwm<decltype(&DwmSetWindowAttribute)>("DwmSetWindowAttribute");
    bool hc = highContrastOn();
    COLORREF color = hc ? kDefaultCaption : kTabBar;
    bool tabs = setAttribute && SUCCEEDED(setAttribute(wnd_, kCaptionColor, &color, sizeof color)) && !hc;
    dwmDefWindowProc_ = tabs ? dwm<decltype(&DwmDefWindowProc)>("DwmDefWindowProc") : nullptr;
    if (tabs == captionTabs_) return;
    captionTabs_ = tabs;
    captionHeight_ = 0;   // layout lays the frame over the row as it sizes it
    MARGINS none{};
    if (auto extend = dwm<decltype(&DwmExtendFrameIntoClientArea)>("DwmExtendFrameIntoClientArea"); extend && !tabs)
        extend(wnd_, &none);
    SetWindowPos(wnd_, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

int App::frameHeight() const {
    return GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi_) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi_);
}

RECT App::captionButtons() const {
    RECT buttons{}, window{};   // in the window's coordinates, then in its client area's
    POINT origin{0, 0};
    auto attribute = dwm<decltype(&DwmGetWindowAttribute)>("DwmGetWindowAttribute");
    if (!attribute || FAILED(attribute(wnd_, DWMWA_CAPTION_BUTTON_BOUNDS, &buttons, sizeof buttons))) return {};
    ClientToScreen(wnd_, &origin);
    GetWindowRect(wnd_, &window);
    OffsetRect(&buttons, window.left - origin.x, window.top - origin.y);
    // Windows draws them from the client area's top, but maximized it gives their place a frame higher.
    OffsetRect(&buttons, 0, -buttons.top);
    return buttons;
}

void App::layout() {
    if (!status_) return;   // still creating the child windows
    RECT rc;
    GetClientRect(wnd_, &rc);
    int w = rc.right, h = rc.bottom;
    SendMessageW(status_, WM_SIZE, 0, 0);
    RECT sr;
    GetWindowRect(status_, &sr);
    int statusH = sr.bottom - sr.top;
    // Counts, messages, and while there are picked items, those at the right end (5.13).
    int parts[3] = {scale(380, dpi_), picked_.empty() ? -1 : w - scale(130, dpi_), -1};
    SendMessageW(status_, SB_SETPARTS, picked_.empty() ? 2 : 3, reinterpret_cast<LPARAM>(parts));

    int pad = scale(4, dpi_), btn = std::max(rowHeight_, scale(30, dpi_)), gap = scale(2, dpi_);
    int filterW = std::min(scale(120, dpi_), w / 3);
    int y = 0, x = pad;
    HDWP d = BeginDeferWindowPos(12);
    auto place = [&](HWND hwnd, int px, int py, int pw, int ph) {
        if (d) d = DeferWindowPos(d, hwnd, nullptr, px, py, std::max(pw, 0), std::max(ph, 0), SWP_NOZORDER | SWP_NOACTIVATE);
    };
    // The tabs on top, as in Explorer, the current one joined to the toolbar under them (5.1). In the title bar their
    // row is at least as tall as Windows' caption buttons, and ends where they start; the frame lies under all of it.
    int row = tabHeight_, right = w;
    if (captionTabs_) {
        RECT buttons = captionButtons();
        right = IsRectEmpty(&buttons) ? w : std::clamp(int(buttons.left), 0, w);
        row = std::max(pad + tabHeight_, int(buttons.bottom));
        if (row != captionHeight_) {
            captionHeight_ = row;
            MARGINS frame{0, 0, row, 0};
            if (auto extend = dwm<decltype(&DwmExtendFrameIntoClientArea)>("DwmExtendFrameIntoClientArea"))
                extend(wnd_, &frame);
        }
    }
    place(tabBar_, 0, row - tabHeight_, right - btn - pad, tabHeight_);
    place(plus_, right - btn - pad, row - tabHeight_ + (tabHeight_ - rowHeight_) / 2, btn, rowHeight_);
    y += row + pad;
    for (HWND b : {back_, forward_, up_, refresh_, home_}) {
        place(b, x, y, btn, rowHeight_);
        x += btn + gap;
    }
    x += pad;
    place(address_, x, y, w - x - pad - filterW - pad, rowHeight_);
    place(filter_, w - pad - filterW, y, filterW, rowHeight_);
    y += rowHeight_ + pad;

    int splitW = scale(kSplitterWidth, dpi_);
    int treeW = std::clamp(scale(treeWidth_, dpi_), scale(80, dpi_), std::max(scale(80, dpi_), w - scale(200, dpi_)));
    // A drag past the edge keeps the width shown, not one past it.
    if (dragging_ == kTreeSplitter) treeWidth_ = unscale(treeW, dpi_);
    int bodyH = h - statusH - y;
    int listX = treeShown_ ? treeW + splitW : 0;   // the list takes a hidden tree's place
    // The notes' height, their strip's with it, is theirs to keep: 60 at least under the strip, as long as the tree
    // above has 100 left (5.12).
    int least = scale(60, dpi_) + tabHeight_, most = std::max(least, bodyH - scale(100, dpi_));
    int notesH = notesVisible() ? std::clamp(scale(notesHeight_, dpi_), least, most) : 0;
    if (dragging_ == kNotesSplitter) notesHeight_ = unscale(notesH, dpi_);
    place(tree_.hwnd(), 0, y, treeW, bodyH - notesH);
    if (notes_) {   // under the line above them, the strip, and under that the note shown
        int top = y + bodyH - notesH + splitW;
        place(notesBar_, 0, top, treeW, tabHeight_);
        place(notes_, 0, top + tabHeight_, treeW, notesH - splitW - tabHeight_);
    }
    // A pale line in the middle of each gap (5.2): down between the tree's column and the list, and across between
    // the tree and the notes. None where there is no gap.
    int half = splitW / 2, across = y + bodyH - notesH + half;
    RECT was[2] = {lines_[0], lines_[1]};
    lines_[0] = {treeW + half, y, treeW + half + (treeShown_ ? 1 : 0), y + bodyH};
    lines_[1] = {0, across, treeW, across + (notesH ? 1 : 0)};
    // A line that moved is drawn again, and wiped where it was: the panels' own moves bare only a strip of its gap.
    for (int i = 0; i < 2; ++i) {
        if (EqualRect(&was[i], &lines_[i])) continue;
        InvalidateRect(wnd_, &was[i], TRUE);
        InvalidateRect(wnd_, &lines_[i], TRUE);
    }
    place(list_.hwnd(), listX, y, w - listX, bodyH);
    RECT bar{};
    GetClientRect(tabBar_, &bar);
    if (d) EndDeferWindowPos(d);
    if (bar.right != std::max(right - btn - pad, 0)) showTabs();   // the tabs share a bar of a new width
}

// The splitter at a point of the window, if any: each is the gap that its line runs through the middle of (layout).
App::Splitter App::splitterAt(POINT p) const {
    int half = scale(kSplitterWidth, dpi_) / 2;
    RECT tree = lines_[0], notes = lines_[1];
    InflateRect(&tree, half, 0);
    InflateRect(&notes, 0, half);
    if (!IsRectEmpty(&lines_[0]) && PtInRect(&tree, p)) return kTreeSplitter;
    return !IsRectEmpty(&lines_[1]) && PtInRect(&notes, p) ? kNotesSplitter : kNoSplitter;
}

void App::drawLines(HDC dc) {   // in the colour of the lines under the list's rows
    SetDCBrushColor(dc, list_.lineColor());
    for (const RECT& line : lines_) FillRect(dc, &line, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

// Ctrl+B (5.5), and after Ctrl+M (5.12): the notes go with the tree they lie under. A hidden tree still follows the
// folder shown, so it is right when it comes back.
void App::showTree(bool show) {
    treeShown_ = show;
    if (dragging_) ReleaseCapture();
    HWND focus = GetFocus();
    if ((!show && focus == tree_.hwnd()) || (notes_ && focus == notes_ && !notesVisible())) focusList();
    ShowWindow(tree_.hwnd(), show ? SW_SHOWNA : SW_HIDE);
    for (HWND h : {notesBar_, notes_}) ShowWindow(h, notesVisible() ? SW_SHOWNA : SW_HIDE);
    layout();
}

// ---------------------------------------------------------------- messages

LRESULT App::onMessage(UINT msg, WPARAM wp, LPARAM lp) {
    // Windows' caption buttons beside the tabs in the title bar (5.1): their look under the mouse, and their presses.
    // Only the mouse's messages there are theirs: asked about others, Windows answered for the window's own notices.
    bool mouseOnFrame = msg == WM_NCHITTEST || (msg >= WM_NCMOUSEMOVE && msg <= WM_NCXBUTTONDBLCLK) ||
                        msg == WM_NCMOUSEHOVER || msg == WM_NCMOUSELEAVE;
    if (LRESULT r = 0; mouseOnFrame && dwmDefWindowProc_ && dwmDefWindowProc_(wnd_, msg, wp, lp, &r)) return r;
    // These carry a heap object made on a worker in lParam. Another program broadcasting one of their numbers (apps
    // do broadcast in the WM_APP range) would hand a null or stray pointer: only what post() handed over is taken
    // (4.10).
    if ((msg == WM_APP_LOADED || msg == WM_APP_ICONS || msg == WM_APP_TREE || msg == WM_APP_TREE_ICONS ||
         msg == WM_APP_TABS_READ || msg == WM_APP_DELETED || msg == WM_APP_COMMAND || msg == WM_APP_LINKS ||
         msg == WM_APP_NEWFOLDER || msg == WM_APP_REACHED || msg == WM_APP_PUT) &&
        !taken(msg, lp))
        return 0;
    if (msg >= WM_APP_CHANGED && msg < WM_APP_CHANGED + kWatchMessages) {
        acknowledgeChange(wp, lp);
        if (msg == watch_.message()) onFolderChanged();
        return 0;
    }
    switch (msg) {
    case WM_SIZE:   // not while minimized: a list with no height loses its scroll position in a refresh (4.5)
        if (wp != SIZE_MINIMIZED) layout();
        if (wp == SIZE_MAXIMIZED) keepMaximized_ = false;   // from now on its own state is saved (loadSettings)
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
        mmi->ptMinTrackSize = {scale(520, dpi_), scale(320, dpi_)};
        return 0;
    }
    case WM_ERASEBKGND:   // the window's gray, but not over the tab row in the title bar: there it would flash white
        if (captionTabs_) ExcludeClipRect(reinterpret_cast<HDC>(wp), 0, 0, SHRT_MAX, captionHeight_);
        break;
    case WM_NCCALCSIZE:   // with the tabs in the title bar the client area starts at the window's top (5.1)
        if (wp && captionTabs_) {
            auto* sizes = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp);
            LONG top = sizes->rgrc[0].top;
            DefWindowProcW(wnd_, msg, wp, lp);   // the sides and the foot as Windows has them
            // Maximized, the window reaches past the screen's edge by its frame, which stays out of sight.
            sizes->rgrc[0].top = top + (IsZoomed(wnd_) ? frameHeight() : 0);
            return 0;
        }
        break;
    case WM_NCHITTEST: {
        LRESULT hit = DefWindowProcW(wnd_, msg, wp, lp);
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(wnd_, &pt);
        if (!captionTabs_ || pt.y >= captionHeight_) return hit;
        // Maximized, Windows still draws its caption buttons but no longer finds them under the mouse: the window
        // says which one is there, from the screen's top edge to its corner, and Windows does the rest.
        if (IsZoomed(wnd_)) {
            RECT b = captionButtons();
            int third = (b.right - b.left) / 3;
            if (!IsRectEmpty(&b) && pt.x >= b.left && pt.y < b.bottom)
                return pt.x < b.left + third ? HTMINBUTTON : pt.x < b.left + 2 * third ? HTMAXBUTTON : HTCLOSE;
        }
        // The tab row is the title bar where there is no tab and no button (they answer for themselves): a drag
        // moves the window, a double-click maximizes it, its top edge and corners size it.
        bool edge = pt.y < frameHeight() && !IsZoomed(wnd_);
        if (hit == HTLEFT || hit == HTRIGHT) return edge ? (hit == HTLEFT ? HTTOPLEFT : HTTOPRIGHT) : hit;
        return hit != HTCLIENT ? hit : edge ? HTTOP : HTCAPTION;
    }
    case WM_NCMBUTTONUP:   // in the title bar's part right of the tabs, a new tab as "+" (5.1)
        if (RECT bar{}; wp == HTCAPTION && GetWindowRect(tabBar_, &bar) &&
                        PtInRect(&bar, POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}) && middleOpens()) {
            PostMessageW(wnd_, WM_COMMAND, MAKEWPARAM(ID_PLUS, BN_CLICKED), 0);
            return 0;
        }
        break;
    case WM_DPICHANGED: {
        UINT newDpi = HIWORD(wp);
        std::vector<int> widths = list_.columnWidths();
        for (int& cw : widths) cw = MulDiv(cw, int(newDpi), int(dpi_));
        dpi_ = newDpi;
        applyFont();
        list_.setColumnWidths(widths);
        const RECT* r = reinterpret_cast<RECT*>(lp);
        SetWindowPos(wnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();   // the size may not have changed, but the font and row heights did
        showTabs();   // and the tabs' width and names
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(wnd_, &ps);
        drawLines(dc);
        RECT row{}, rc{};   // the tab row goes on behind "+" in the bar's colour (5.2)
        GetWindowRect(tabBar_, &row);
        MapWindowPoints(nullptr, wnd_, reinterpret_cast<POINT*>(&row), 2);
        GetClientRect(wnd_, &rc);
        row = {row.right, row.top, rc.right, row.bottom};
        if (captionTabs_) row = {0, 0, rc.right, captionHeight_};   // the title bar: black lets the frame's gray show
        FillRect(dc, &row, captionTabs_ ? static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)) : tabRowBrush());
        EndPaint(wnd_, &ps);
        return 0;
    }
    case WM_SYSCOLORCHANGE:   // e.g. a high-contrast theme came or went: the controls hear of it only from here
        for (HWND h : {back_, forward_, up_, refresh_, home_, address_, filter_, tabBar_, plus_, tree_.hwnd(), list_.hwnd(), notes_,
                       status_})
            SendMessageW(h, WM_SYSCOLORCHANGE, wp, lp);
        applyColors(highContrastOn());
        applyFrame();   // a high-contrast theme takes the tabs out of the title bar, and gives them back
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) {
            lastFocus_ = GetFocus();
            return 0;
        }
        // A window that only reads the notes looks at them again, and once more a moment later: a save may still be
        // on its way there, two seconds after the last change, or the window that wrote them just going (5.12).
        if (notes_ && notesFile_ == INVALID_HANDLE_VALUE && !followNotes(false)) SetTimer(wnd_, kNotesTimer, 2500, nullptr);
        // The focus goes back where it was, once the window really is the active one: on a message that only says so,
        // as the checks post one, giving a control the focus would bring the window to the front (7.3).
        if (GetActiveWindow() == wnd_) SetFocus(lastFocus_ && IsChild(wnd_, lastFocus_) ? lastFocus_ : list_.hwnd());
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (id == ID_FILTER && code == EN_CHANGE) {
            list_.setFilter(windowText(filter_));
            // The funnel shows only in the empty box, which repaints just its text as that changes: all of it when it
            // empties or fills.
            if (bool empty = GetWindowTextLengthW(filter_) == 0; std::exchange(filterEmpty_, empty) != empty)
                InvalidateRect(filter_, nullptr, TRUE);
            return 0;
        }
        if (id == ID_NOTES && code == EN_CHANGE) {   // saved once the typing rests (onTimer)
            SetTimer(wnd_, kNotesTimer, 2000, nullptr);
            // Their name shows only while they are empty: all repainted when they empty or fill, as the filter box is.
            if (bool empty = GetWindowTextLengthW(notes_) == 0; std::exchange(notesEmpty_, empty) != empty)
                InvalidateRect(notes_, nullptr, TRUE);
            return 0;
        }
        // Given the focus, notes that can only be read look once more whether that still holds: the window that had
        // them may have gone while this one stayed in front.
        if (id == ID_NOTES && code == EN_SETFOCUS && notesFile_ == INVALID_HANDLE_VALUE) followNotes(true);
        // The notes' menu: its items are numbered as the messages that do them (serveNotes).
        if (!lp && (id == EM_SETSEL || (id >= WM_CUT && id <= WM_UNDO))) {
            SendMessageW(notes_, UINT(id), 0, id == EM_SETSEL ? -1 : 0);
            return 0;
        }
        if (!lp && (id == kSortNotes || id == kSortNotesDown)) {
            sortNotes(id == kSortNotesDown);
            return 0;
        }
        if (code != BN_CLICKED) return 0;
        if (id == ID_BACK) goBack();
        if (id == ID_FORWARD) goForward();
        if (id == ID_UP) goUp();
        if (id == ID_REFRESH) refreshAll();
        if (id == ID_HOME) goHome();
        if (id == ID_PLUS) newTab(home(), true);
        focusList();
        return 0;
    }
    case WM_CTLCOLORBTN:   // what a button paints around its icon: the window's own background, the tab row's for "+"
        if (reinterpret_cast<HWND>(lp) == plus_) return LRESULT(tabRowBrush());
        return GetClassLongPtrW(wnd_, GCLP_HBRBACKGROUND);
    case WM_NOTIFY:
        return onNotify(reinterpret_cast<NMHDR*>(lp));
    case WM_CONTEXTMENU:
        onContextMenu(reinterpret_cast<HWND>(wp), {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    case WM_INITMENUPOPUP:
    case WM_DRAWITEM:
    case WM_MEASUREITEM:
    case WM_MENUCHAR: {
        LRESULT r = 0;
        if (forwardMenuMessage(msg, wp, lp, &r)) return r;
        break;
    }
    case WM_APP_LOADED: {
        std::unique_ptr<Listing> listing(reinterpret_cast<Listing*>(lp));
        onLoaded(std::move(*listing), UINT(wp));
        return 0;
    }
    case WM_APP_BOOKMARKS:   // a shortcut or folder came or went in Bookmarks: a drop on its node, or another program
        acknowledgeChange(wp, lp);
        ++bookmarkNotices_;
        tree_.refreshFolder(tree_.bookmarks());
        return 0;
    case WM_APP_WANTICONS:   // rows drawn since the last read want their own icons
        list_.readWantedIcons();
        return 0;
    case WM_APP_ICONS: {   // the shown folder's own icons
        std::unique_ptr<IconBatch> batch(reinterpret_cast<IconBatch*>(lp));
        list_.setIcons(*batch);
        return 0;
    }
    case WM_APP_TREE_ICONS: {   // bookmark shortcuts get their own icons the same way
        std::unique_ptr<IconBatch> batch(reinterpret_cast<IconBatch*>(lp));
        tree_.setIcons(reinterpret_cast<HTREEITEM>(wp), *batch);
        return 0;
    }
    case WM_APP_TREE: {
        std::unique_ptr<TreeBatch> batch(reinterpret_cast<TreeBatch*>(lp));
        tree_.addChildren(*batch);
        return 0;
    }
    case WM_APP_MIDDLECLICK:
        onMiddleClick(reinterpret_cast<HWND>(wp), {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    case WM_APP_TABS_SAVED:
        if (lp != kFromWorker) return 0;
        if (wp) setMessage(L"Tabs saved in Bookmarks\\Tabs, replacing the earlier set");
        else warn(L"Can't save every tab in Bookmarks\\Tabs");
        ++tabSavesDone_;
        return 0;
    case WM_APP_NEWWINDOW:   // the new window did not start (openInNewWindow)
        if (lp == kFromWorker) warn(L"Can't open a new window: " + errorText(DWORD(wp)));
        return 0;
    case WM_APP_BOOKMARKED:   // the shortcut was written on a worker (bookmarkTab)
        if (lp != kFromWorker) return 0;
        tree_.refreshFolder(tree_.bookmarks());
        if (wp) setMessage(L"Bookmarked");
        else warn(L"Can't make the bookmark");
        ++bookmarksDone_;
        return 0;
    case WM_APP_DELETED: {   // the recycle finished on a worker (deleteSelection); select what followed (4.6)
        std::unique_ptr<Deleted> d(reinterpret_cast<Deleted*>(lp));
        // A tree node's (deleteNode): its folder's nodes are read again. Nothing deleted (No, or it failed): the
        // selection was already cleared.
        if (!d->node.empty()) tree_.refreshFolder(d->node);
        else if (wp) onDeleted(d->visit, std::move(d->view));
        return 0;
    }
    case WM_APP_PUT: {   // Move or Copy picked items here, done on its worker (putPicked): what it put is picked no more
        std::unique_ptr<PutDone> done(reinterpret_cast<PutDone*>(lp));
        putting_ = false;
        if (wp) {
            std::set<std::wstring> put(done->names.begin(), done->names.end());
            std::erase_if(picked_, [&](const PickedItem& item) { return put.contains(item.name); });
            showPicked();
        }
        return 0;
    }
    case WM_APP_TERMINAL:   // Ctrl+`'s terminal was looked for and started on a worker (openTerminal)
        if (!wp && lp == kFromWorker) warn(L"Can't start a terminal");
        return 0;
    case WM_APP_LINKS: {   // shortcuts to files, and files on a server, whose files a worker looked for (activate)
        std::unique_ptr<LinksFound> found(reinterpret_cast<LinksFound*>(lp));
        for (const std::wstring& lnk : found->there) openFile(wnd_, lnk);
        // Folders after all: background tabs, as the folders chosen with them got (activate).
        for (const std::wstring& folder : found->folders) tabs_.push_back(makeTab(folder));
        if (!found->folders.empty()) showTabs();
        if (!found->why.empty()) warn(found->why);
        ++linksDone_;
        return 0;
    }
    case WM_APP_REACHED: {   // a worker asked a folder's server for a drag (mayDropOn)
        std::unique_ptr<std::wstring> dir(reinterpret_cast<std::wstring*>(lp));
        onReached(*dir, wp != 0);
        return 0;
    }
    case WM_APP_NEWFOLDER: {   // New folder's worker made it, or says why not (newFolder)
        std::unique_ptr<FolderMade> made(reinterpret_cast<FolderMade*>(lp));
        if (wp) {
            warn(errorText(DWORD(wp)));   // 4.9: an impossible action beeps
        } else if (made->visit == list_.visit()) {   // the visit it was asked in: selected, with its name box (4.6)
            // Unfiltered, to show it. A rename box opened meanwhile (a slow share) would close as the rows move, and
            // give the name typed so far to its file: closed first as Esc closes it (4.2).
            if (GetWindowTextLengthW(filter_) > 0) list_.dropRename();
            SetWindowTextW(filter_, L"");
            ViewState v = ViewState::selecting(made->name);
            v.rename = true;
            refresh(v);
        }
        ++newFoldersDone_;
        return 0;
    }
    case WM_APP_COMMAND: {   // a typed command was looked up and started on a worker (goToTyped)
        std::unique_ptr<CommandDone> c(reinterpret_cast<CommandDone*>(lp));
        ++commandsDone_;
        if (c->seq != commands_) return 0;   // one typed since decides what the address bar shows
        bool untouched = windowText(address_) == c->text;
        if (c->ran != Ran::yes) {
            warn(c->ran == Ran::shell ? L"Not run: a shell gets a variable only as one plain word"
                                      : L"Can't find \"" + c->text + L"\"");
            // Left selected, like a bad path, so it can be corrected (5.3), unless the user went on meanwhile: a folder
            // on the PATH that doesn't answer makes the reply late.
            if (untouched && GetFocus() == address_) focusEdit(address_);
        } else if (untouched) {
            SetWindowTextW(address_, locationText(tab().path).c_str());
            if (GetFocus() == address_) focusList();
        }
        return 0;
    }
    case WM_APP_TABS_READ: {
        std::unique_ptr<std::vector<std::wstring>> folders(reinterpret_cast<std::vector<std::wstring>*>(lp));
        addSavedTabs(*folders);
        ++tabReadsDone_;
        return 0;
    }
    case WM_APP_CLOSETAB:
        if (lp == kFromTabBar) closeTab(int(wp));
        return 0;
    case WM_APP_PRESSTAB:
        if (lp == kFromTabBar) switchTab(int(wp));
        return 0;
    case WM_APP_DRAGTAB:
        if (GetCapture() == tabBar_) dragTab(int(wp), GET_X_LPARAM(lp));
        return 0;
    case WM_APP_PICKED:   // "3 items picked" pressed (5.13): moved, they go out; clicked, their menu
        if (lp != kFromStatusBar) return 0;   // another program's broadcast of the number (4.10)
        if (!wp) {
            POINT at{};
            GetCursorPos(&at);
            pickedMenu(at);
        } else if (!picked_.empty()) {
            std::vector<PCIDLIST_ABSOLUTE> ids;
            for (const PickedItem& item : picked_) ids.push_back(item.id.get());
            pickedOut_ = true;
            bool dropped = dragItems(wnd_, ids);
            pickedOut_ = false;
            if (dropped) clearPicked();
        }
        return 0;
    case WM_MOUSEWHEEL: {   // over the tab bar: switches tabs, up to the left (a touchpad's small steps add up)
        POINT at{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, top{0, 0};
        RECT bar{}, strip{};
        GetWindowRect(tabBar_, &bar);
        ClientToScreen(wnd_, &top);
        bar.top = top.y;   // and above it up to the window's top, where a maximized window's meets the screen's edge
        if (notesVisible()) GetWindowRect(notesBar_, &strip);   // and over the notes' strip, notes (5.12)
        bool notes = PtInRect(&strip, at);
        if (!notes && !PtInRect(&bar, at)) break;
        wheel_ += GET_WHEEL_DELTA_WPARAM(wp);
        int steps = wheel_ / WHEEL_DELTA;
        wheel_ %= WHEEL_DELTA;
        if (steps && notes) showNote(std::clamp(notePage_ - steps, 0, int(notePages_.size())));
        else if (steps) switchTab(std::clamp(active_ - steps, 0, int(tabs_.size()) - 1));
        return 0;
    }
    case WM_APP_RENAME: {   // what is selected then is the name Windows gave the item, which can differ from the typed
        Rename r = std::exchange(rename_, {});
        if (r.path.empty() || refused(r.path) || !reaches(parentPath(r.path))) return 0;
        std::optional<std::wstring> made = renameItem(wnd_, r.path, r.name);
        // Closing the box can be a tab switch's doing: the folder's watch sees the change if it is shown again.
        if (made && r.visit == list_.visit()) refresh(ViewState::selecting(*made));
        return 0;
    }
    case WM_TIMER:
        onTimer(wp);
        return 0;
    case WM_APPCOMMAND:
        switch (GET_APPCOMMAND_LPARAM(lp)) {
        case APPCOMMAND_BROWSER_BACKWARD: goBack(); return TRUE;
        case APPCOMMAND_BROWSER_FORWARD: goForward(); return TRUE;
        case APPCOMMAND_BROWSER_REFRESH: refreshAll(); return TRUE;
        }
        break;
    case WM_DEVICECHANGE:
        if ((wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE) && lp &&
            reinterpret_cast<DEV_BROADCAST_HDR*>(lp)->dbch_devicetype == DBT_DEVTYP_VOLUME) {
            tree_.refreshDrives();   // only This PC changes; the rest of the tree stays as the user left it
            // This PC lists drives, and a tab's folder may be on the drive (its watch can't tell).
            queueRefresh(std::nullopt);
        }
        return TRUE;
    case WM_SETCURSOR:
        if (reinterpret_cast<HWND>(wp) == wnd_ && LOWORD(lp) == HTCLIENT) {
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(wnd_, &p);
            if (Splitter over = splitterAt(p)) {
                SetCursor(LoadCursorW(nullptr, over == kTreeSplitter ? IDC_SIZEWE : IDC_SIZENS));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDOWN:
        dragging_ = splitterAt({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (dragging_) SetCapture(wnd_);
        return 0;
    case WM_MOUSEMOVE:   // the tree's width, or the notes' height up from the bottom of their column
        if (dragging_ == kTreeSplitter) treeWidth_ = unscale(std::max(GET_X_LPARAM(lp), 0), dpi_);
        if (dragging_ == kNotesSplitter)
            notesHeight_ = unscale(std::max(int(lines_[0].bottom) - GET_Y_LPARAM(lp), 0), dpi_);
        if (dragging_) layout();
        return 0;
    case WM_LBUTTONUP:
        if (dragging_) ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED:
        dragging_ = kNoSplitter;
        return 0;
    case WM_ENDSESSION:
        // Shutdown or sign-out ends the process without a WM_CLOSE: save here too (5.11).
        if (wp) {
            saveSettings();
            saveNotes();
        }
        return 0;
    case WM_CLOSE: {
        // A window going with many tabs offers to save them, so a set isn't lost by one click (5.7). Saved here and
        // now: when that fails the window stays and says so (closeWith). A self-test never asks.
        if (asking_) return 0;   // a second close while the question is up (a script's WinClose) would save twice
        // A rename box open then is closed as Esc closes it, dropping the name typed so far (4.2), whatever follows:
        // the question below would take the focus and so give that name to the file, even when the answer is Cancel,
        // and with no question the name went with the window.
        list_.dropRename();
        if (tabs_.size() >= 4 && !selfTest_) {
            asking_ = true;
            int answer = MessageBoxW(wnd_, L"Save these tabs in Bookmarks\\Tabs before closing?", kAppName,
                                     MB_YESNOCANCEL | MB_ICONQUESTION);
            asking_ = false;
            if (!closeWith(answer)) return 0;
        }
        // Notes that can't be saved would go with the window: it stays, once, and says so (5.12).
        saveNotes();
        if (notesFile_ != INVALID_HANDLE_VALUE && SendMessageW(notes_, EM_GETMODIFY, 0, 0) && !std::exchange(lossTold_, true)) {
            setMessage(L"Can't save the notes: closing again loses what was typed in them");
            return 0;
        }
        saveSettings();
        // The notes are let go before the window is: the next Qoqdir window comes to the front as this one goes, and
        // takes them over then. A copy still running keeps this process, and would keep them with it (5.12).
        if (notesFile_ != INVALID_HANDLE_VALUE) CloseHandle(std::exchange(notesFile_, INVALID_HANDLE_VALUE));
        DestroyWindow(wnd_);
        return 0;
    }
    case WM_DESTROY:
        watch_ = {};
        bookmarksWatch_ = {};
        RevokeDragDrop(list_.hwnd());
        RevokeDragDrop(tabBar_);
        RevokeDragDrop(tree_.hwnd());
        RevokeDragDrop(address_);
        RevokeDragDrop(status_);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(wnd_, msg, wp, lp);
}

// Whether the window may go, after the answer to "Save these tabs...?" (5.7). Yes saves them first; when that fails
// the window stays and says so, as the set would be lost with it.
bool App::closeWith(int answer) {
    if (answer == IDCANCEL) return false;
    return answer != IDYES || saveTabsAt(joinPath(tree_.bookmarks(), L"Tabs"));
}

bool App::saveTabsAt(const std::wstring& tabsDir) {
    // Each tab is written as a shortcut, and one to a folder on a server that stopped answering would hold the
    // window for Windows' timeout. Those servers are asked first, 3 s at most (a window is called not responding
    // after 5): one that is late keeps the window, as a failed save does (4.1).
    // The Tabs folder is asked too: Qoqdir run from a share keeps its Bookmarks there. And a save still writing there
    // (another window's, on a server that stopped meanwhile) is waited for 3 s at most.
    std::vector<std::wstring> folders = tabFolders(), asked = folders;
    asked.push_back(tabsDir);
    if (std::vector<std::wstring> late = unanswered(asked, 3000); !late.empty()) {
        warn(L"Can't reach " + late[0] + L", so the tabs are not saved");
        return false;
    }
    if (!saveFolderShortcuts(tabsDir, folders, false, 3000)) {
        warn(L"Can't save every tab in Bookmarks\\Tabs");
        return false;
    }
    return true;
}

// At most one refresh per interval. The newest request says what it is about, but one for whichever folder stays that.
void App::queueRefresh(std::optional<std::wstring> dir, bool above, ViewState view) {
    if (view.asks()) {
        queued_.view = std::move(view);
        queued_.visit = list_.visit();
    }
    if (!refreshQueued_ || queued_.dir) {
        queued_.dir = std::move(dir);
        queued_.above = above;
    }
    if (std::exchange(refreshQueued_, true)) return;
    SetTimer(wnd_, kRefreshTimer, 400, nullptr);
}

// About the folder it watches, or the one that is in, which it watches too for that folder going (4.5).
void App::onFolderChanged() { queueRefresh(watch_.dir(), true); }

void App::onTimer(UINT_PTR id) {
    if (id == kRefreshTimer) {
        // Try again later: never disturb a rename, and never cancel a folder that is loading.
        if (list_.renaming() || loading()) return;
        KillTimer(wnd_, kRefreshTimer);
        refreshQueued_ = false;
        QueuedRefresh q = std::exchange(queued_, {});
        // About a folder no longer shown, it is of no use (4.5). Not available: F5 (4.3).
        bool wanted = !q.dir || list_.shows(*q.dir) || (q.above && list_.shows(parentPath(*q.dir)));
        if (wanted && !tab().unavailable) refresh(q.visit == list_.visit() ? std::move(q.view) : ViewState{});
    } else if (id == kTreeTimer) {   // more of a big folder's subfolders (the tree sets it)
        tree_.fillMore();
    } else if (id == kStatusTimer) {
        KillTimer(wnd_, kStatusTimer);
        showStatus();
    } else if (id == kLoadingTimer) {
        KillTimer(wnd_, kLoadingTimer);
        if (loading()) showLoadMessage(L"Loading…");   // say "Loading..." only if it is slow
    } else if (id == kNotesTimer) {   // the notes to their file, or, in a window that only reads them, from it
        saveNotes();
        if (notes_ && notesFile_ == INVALID_HANDLE_VALUE) followNotes(false);
    }
}

// Middle-click on a folder in the list or the tree opens it in a new tab, in the background.
void App::onMiddleClick(HWND from, POINT screenPt) {
    std::wstring path;
    if (from == list_.hwnd()) {
        int row = list_.rowAt(screenPt);
        if (row >= 0 && list_.at(row).isDir()) newTab(list_.pathAt(row), false);
    } else if (bool shortcut = false; from == tree_.hwnd() && tree_.pathAt(screenPt, &path, &shortcut)) {
        // A folder, as in the list: a bookmark of a program, a file or a web page starts nothing here (5.5).
        std::optional<ShortcutTarget> target = shortcut ? shortcutTarget(path) : std::nullopt;
        if (!shortcut) newTab(path, false);
        else if (opensInTab(target) && target->folder) newTab(target->path, false);
    }
}

LRESULT App::onNotify(NMHDR* nm) {
    if (nm->hwndFrom == list_.hwnd()) {
        LRESULT result = 0;
        if (list_.onNotify(nm, &result)) return result;
        switch (nm->code) {
        case LVN_ITEMCHANGED:
        case LVN_ODSTATECHANGED:
            SetTimer(wnd_, kStatusTimer, 30, nullptr);   // once per burst, not once per item
            break;
        case LVN_ITEMACTIVATE:
            activate(GetKeyState(VK_CONTROL) < 0);
            break;
        case LVN_ENDLABELEDITW: {
            auto* info = reinterpret_cast<NMLVDISPINFOW*>(nm);
            int row = info->item.iItem;
            if (info->item.pszText && info->item.pszText[0] && row >= 0 && row < list_.count() && info->item.pszText != list_.at(row).name) {
                rename_ = {list_.pathAt(row), info->item.pszText, list_.visit()};
                PostMessageW(wnd_, WM_APP_RENAME, 0, 0);
            }
            return FALSE;
        }
        case LVN_MARQUEEBEGIN:   // a box drawn from a row past its name picks whole rows (filelist.cpp, stripProc)
            if (!(ListView_GetExtendedListViewStyle(nm->hwndFrom) & LVS_EX_FULLROWSELECT))
                ListView_SetExtendedListViewStyleEx(nm->hwndFrom, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
            return 0;
        case LVN_BEGINDRAG:
        case LVN_BEGINRDRAG: {
            std::vector<Item> items = list_.selectedItems();
            if (!items.empty() && !refused(list_.dir(), items) && reaches(list_.dir())) dragOut(wnd_, list_.dir(), items);
            break;
        }
        }
        return 0;
    }
    if (nm->hwndFrom == tree_.hwnd()) {
        std::wstring path;
        bool shortcut = false, keyed = false;
        if (tree_.onNotify(nm, &path, &shortcut, &keyed)) openNode(path, false, shortcut, keyed);
        return 0;
    }
    // Under the mouse a button is the blue Windows' toolbars show pressed, framed, and pressed a deeper one: the
    // theme's own hover blue hardly shows on the gray (5.1). A high-contrast theme keeps its own look.
    for (HWND b : {back_, forward_, up_, refresh_, home_, plus_}) {
        auto* cd = reinterpret_cast<NMCUSTOMDRAW*>(nm);
        if (nm->hwndFrom != b || nm->code != NM_CUSTOMDRAW || cd->dwDrawStage != CDDS_PREPAINT ||
            !(cd->uItemState & CDIS_HOT) || highContrastOn())
            continue;
        SetDCBrushColor(cd->hdc, cd->uItemState & CDIS_SELECTED ? kButtonFrame : kButtonHot);
        FillRect(cd->hdc, &cd->rc, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        SetDCBrushColor(cd->hdc, kButtonFrame);
        FrameRect(cd->hdc, &cd->rc, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        std::wstring text = windowText(b);
        HGDIOBJ old = SelectObject(cd->hdc, reinterpret_cast<HGDIOBJ>(SendMessageW(b, WM_GETFONT, 0, 0)));
        SetBkMode(cd->hdc, TRANSPARENT);
        SetTextColor(cd->hdc, GetSysColor(COLOR_BTNTEXT));
        DrawTextW(cd->hdc, text.c_str(), -1, &cd->rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(cd->hdc, old);   // the button's DC can be kept: a font left in it could not be deleted
        return CDRF_SKIPDEFAULT;
    }
    if (nm->hwndFrom == tabBar_) {
        if (nm->code == TCN_SELCHANGE) switchTab(TabCtrl_GetCurSel(tabBar_));
        if (nm->code == NM_RCLICK) onTabMenu();
        return 0;
    }
    if (nm->hwndFrom == notesBar_ && nm->code == TCN_SELCHANGE) showNote(TabCtrl_GetCurSel(notesBar_));
    // The mouse resting on a note's tab: its first line with text as the tooltip, cut at 60 characters (5.12).
    if (nm->code == TTN_GETDISPINFOW && nm->hwndFrom && nm->hwndFrom == TabCtrl_GetToolTips(notesBar_)) {
        auto* tip = reinterpret_cast<NMTTDISPINFOW*>(nm);
        size_t i = nm->idFrom;
        std::wstring line = i >= notePages_.size() ? L"New note"
                            : noteName(i == size_t(notePage_) ? windowText(notes_) : notePages_[i].text);
        if (line.empty()) line = L"Empty note";
        if (line.size() > 60) line = line.substr(0, IS_HIGH_SURROGATE(line[59]) ? 59 : 60) + L"…";   // halves together
        lstrcpynW(tip->szText, line.c_str(), int(std::size(tip->szText)));
        tip->lpszText = tip->szText;
    }
    return 0;
}

void App::onContextMenu(HWND from, POINT pt) {
    bool keyboard = pt.x == -1 && pt.y == -1;
    if (from == home_) {
        RECT r{};
        GetWindowRect(home_, &r);
        onHomeMenu(keyboard ? POINT{r.left, r.bottom} : pt);
        return;
    }
    if (from == list_.hwnd()) {
        if (list_.renaming()) return;
        if (keyboard) {
            RECT r{};
            int row = list_.focused();
            if (row >= 0 && ListView_GetItemRect(list_.hwnd(), row, &r, LVIR_LABEL)) pt = {r.left, r.bottom};
            else pt = {0, 0};
            ClientToScreen(list_.hwnd(), &pt);
        }
        const MenuItems m = menuItems();
        if (m.names.empty()) {
            const std::wstring& dir = m.dir;
            if (!dir.empty() && !refused(dir) && reaches(dir)) {
                bool copied = canPaste();   // else Paste is greyed
                auto paste = [&](bool shortcuts) {
                    if (list_.shows(dir) && !pasteInto(wnd_, dir, shortcuts)) warn(L"Can't read the clipboard");
                };
                std::vector<OwnItem> own{{L"Paste\tCtrl+V", copied, [&] { paste(false); }},
                                         {L"Paste shortcut", copied, [&] { paste(true); }}};
                if (!picked_.empty())   // only while some are, so the menu is Explorer's own otherwise (5.13)
                    own.insert(own.end(), {{L"Move picked items here", !putting_, [&] { putPicked(true, dir); }},
                                           {L"Copy picked items here", !putting_, [&] { putPicked(false, dir); }},
                                           {L"Clear picked items", true, [&] { clearPicked(); }}});
                own.insert(own.end(), {{L"Open in new window", true, [&] { openInNewWindow(dir); }},
                                       {L"Open in Explorer", true, [&] { openInExplorer(wnd_, dir, false); }},
                                       {L"Search in Explorer", true, [&] { openInExplorer(wnd_, dir, true); }}});
                showMenu(wnd_, backgroundMenu(wnd_, dir).get(), pt, nullptr, own);
            }
            return;
        }
        std::vector<Item> items = list_.selectedItems();
        if (refused(m.dir, items) || !reaches(m.dir)) return;
        showMenu(wnd_, itemMenu(wnd_, m.dir, items).get(), pt,
                 [&](const std::wstring& verb) { return itemVerb(verb, m); },
                 {{L"Pick", true, [&] { pick(dataObject(wnd_, m.dir, items).get()); }}});
        return;
    }
    if (from == tree_.hwnd()) {
        std::wstring path;
        bool shortcut = false;
        if (!tree_.pathAt(pt, &path, &shortcut) || refused(path) || !reaches(path)) return;
        if (keyboard) {
            RECT r{};
            GetWindowRect(tree_.hwnd(), &r);
            pt = {r.left + scale(24, dpi_), r.top + scale(24, dpi_)};
        }
        showMenu(wnd_, itemMenu(wnd_, path).get(), pt,
                 [&](const std::wstring& verb) { return nodeVerb(verb, path, shortcut); });
        tree_.refreshFolder(parentPath(path));   // what a verb Windows ran in place changed there (Create shortcut)
    }
}

App::MenuItems App::menuItems() const {
    MenuItems m{list_.dir(), list_.selectedNames()};
    // With a folder or shortcut among them, activate opens them all (folders here, files with Windows).
    std::vector<int> rows = list_.selection();
    m.opensHere = std::any_of(rows.begin(), rows.end(), [&](int r) {
        return list_.at(r).isDir() || isShortcut(list_.at(r).name);
    });
    return m;
}

bool App::itemVerb(const std::wstring& verb, const MenuItems& m) {
    bool open = isOpenVerb(verb), inNewTab = isNewTabVerb(verb), location = is(verb, L"opencontaining");
    if (!is(verb, L"rename") && !is(verb, L"delete") && !location && !(m.opensHere && (open || inNewTab))) return false;
    if (!list_.shows(m.dir) || list_.selectedNames() != m.names) return true;   // changed: do nothing
    // The focused item when it is one the menu was for; the keyboard can leave the focus on an item not selected.
    // Their rows as they are now: a load while the menu was open can have moved them.
    std::vector<int> rows = list_.selection();
    int focus = list_.focused();
    int row = std::find(rows.begin(), rows.end(), focus) != rows.end() ? focus : rows[0];
    if (is(verb, L"rename")) list_.rename(row);
    else if (is(verb, L"delete")) deleteSelection(GetKeyState(VK_SHIFT) < 0);   // like the Delete key (4.6)
    else if (location) openTargetLocation(list_.pathAt(row));                   // a shortcut's Open file location
    else activate(inNewTab);
    return true;
}

bool App::nodeVerb(const std::wstring& verb, const std::wstring& path, bool shortcut) {
    if (isOpenVerb(verb)) openNode(path, false, shortcut);
    else if (isNewTabVerb(verb)) openNode(path, true, shortcut);
    else if (is(verb, L"rename")) renameNode(path);
    else if (is(verb, L"opencontaining")) openTargetLocation(path);   // a bookmark's Open file location
    else if (is(verb, L"delete")) deleteNode(path, GetKeyState(VK_SHIFT) < 0);   // as the Delete key in the list
    else return false;
    return true;
}

void App::onTabMenu() {
    POINT screen{};
    GetCursorPos(&screen);
    int index = tabAt(tabBar_, screen);
    if (index < 0) return;
    Menu menu(CreatePopupMenu());
    AppendMenuW(menu.get(), MF_STRING, 1, L"Duplicate tab");
    AppendMenuW(menu.get(), MF_STRING, 2, L"Close tab\tCtrl+W");
    AppendMenuW(menu.get(), MF_STRING | (tabs_.size() > 1 ? 0 : MF_GRAYED), 3, L"Close other tabs");
    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu.get(), MF_STRING, 6, L"Bookmark this folder");
    AppendMenuW(menu.get(), MF_STRING, 4, L"Save tabs\tCtrl+S");
    AppendMenuW(menu.get(), MF_STRING, 5, L"Open saved tabs\tCtrl+O");
    int cmd = TrackPopupMenuEx(menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, wnd_, nullptr);
    if (cmd == 1) newTab(tabs_[size_t(index)].path, true);
    if (cmd == 2) closeTab(index);
    if (cmd == 3) closeOtherTabs(index);
    if (cmd == 4) saveTabs();
    if (cmd == 5) openSavedTabs();
    if (cmd == 6) bookmarkTab(index);
}

// ---------------------------------------------------------------- keyboard

bool App::handleKey(const MSG& m) {
    if (m.message != WM_KEYDOWN && m.message != WM_SYSKEYDOWN && m.message != WM_CHAR) return false;
    // Only our own window: never steal keys from dialogs such as Properties.
    if (!wnd_ || (m.hwnd != wnd_ && !IsChild(wnd_, m.hwnd))) return false;
    // A key counts where it was typed: an input method's word arrives as several characters at once, and the first
    // moves the focus to the filter box before the others are read.
    return onKey({m.message, m.wParam, m.hwnd, GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_SHIFT) < 0,
                  GetKeyState(VK_MENU) < 0, (m.lParam & (1 << 30)) != 0});
}

bool App::onKey(const Key& key) {
    if (list_.renaming()) return false;   // the rename box handles its own keys
    HWND focus = key.focus, list = list_.hwnd();
    bool ctrl = key.ctrl, shift = key.shift, alt = key.alt;
    if (ctrl && alt) ctrl = alt = false;   // AltGr reads as Ctrl+Alt and types a character; no shortcut uses both

    if (key.message == WM_CHAR) {
        // Typing in the file list filters it.
        if (focus == list && key.code >= 32 && key.code != 127 && !ctrl && !alt) {
            SetFocus(filter_);
            if (!std::exchange(hintedFilter_, true)) setMessage(L"Typing filters the list; Esc shows all again");
            int len = GetWindowTextLengthW(filter_);
            SendMessageW(filter_, EM_SETSEL, WPARAM(len), LPARAM(len));
            SendMessageW(filter_, WM_CHAR, key.code, 0);
            return true;
        }
        return false;
    }

    WPARAM k = key.code;
    int tabCount = int(tabs_.size());
    // A held Enter repeats: what it does is done once, at the first press, and goes on into nothing that takes the focus
    // then (the list after a folder's line, the question before a line runs). In the notes Enter alone types lines (5.9).
    if (key.repeat && k == VK_RETURN && (focus != notes_ || ctrl)) return true;
    // A held Backspace, Alt+Left, Alt+Right or Alt+Up moves on once the folder it went to is there: a repeat while that
    // is still read would read the same folder again, a slow one at every repeat, so that it lands nowhere (4.2).
    bool move = (k == VK_BACK && (focus == list || focus == tree_.hwnd())) ||
                (alt && (k == VK_LEFT || k == VK_RIGHT || k == VK_UP || k == VK_HOME));
    if (key.repeat && move && loading()) return true;

    // Anywhere in the window.
    if (ctrl && k == 'T') { newTab(home(), true); return true; }   // on Home, as in Explorer (5.7)
    if (ctrl && k == 'W') { closeTab(active_); return true; }
    // A held Ctrl+S, Ctrl+O, Ctrl+` or Ctrl+Shift+N does its work once, at the press: at each repeat it would save or
    // read the tabs again, queued behind each other (and a close's save behind them all), or start a terminal or make
    // a folder per repeat (5.7, 5.9).
    if (key.repeat && ctrl && (k == 'S' || k == 'O' || k == VK_OEM_3 || (shift && k == 'N'))) return true;
    if (ctrl && k == 'S' && focus == notes_) {   // in the notes: the notes, now, not the tabs, whose saved set it replaces
        saveNotes();
        if (notesFile_ == INVALID_HANDLE_VALUE) followNotes(true);   // not this window's to save: it says why
        else if (!SendMessageW(notes_, EM_GETMODIFY, 0, 0)) setMessage(L"Notes saved");
        return true;
    }
    if (ctrl && k == 'S') { saveTabs(); return true; }
    if (ctrl && k == 'O') { openSavedTabs(); return true; }
    if (ctrl && k == VK_TAB) { switchTab((active_ + (shift ? tabCount - 1 : 1)) % tabCount); return true; }
    if (ctrl && k >= '1' && k <= '9') { switchTab(k == '9' ? tabCount - 1 : std::min(int(k - '1'), tabCount - 1)); return true; }
    if (ctrl && shift && (k == VK_PRIOR || k == VK_NEXT)) { moveTab(active_ + (k == VK_NEXT ? 1 : -1)); return true; }
    if (ctrl && focus == notes_ && (k == VK_PRIOR || k == VK_NEXT)) {   // the note before or after (5.12)
        showNote(notePage_ + (k == VK_NEXT ? 1 : -1));
        return true;
    }
    if ((ctrl && k == 'L') || (alt && k == 'D') || (k == VK_F4 && !alt)) { focusEdit(address_); return true; }
    if ((ctrl && k == 'F') || k == VK_F3) { focusEdit(filter_); return true; }
    if (k == VK_F5 || (ctrl && k == 'R')) { refreshAll(); return true; }
    if (ctrl && k == VK_OEM_3) { openTerminal(); return true; }   // Ctrl+`, the key left of 1
    if (k == VK_F1) { showKeys(wnd_); return true; }
    if (ctrl && k == 'H') {   // hidden items are always read: the list just shows or hides them
        list_.setShowHidden(!list_.showHidden());
        setMessage(list_.showHidden() ? L"Showing hidden files" : L"Hiding hidden files");
        return true;
    }
    if (ctrl && k == 'B') {
        showTree(!treeShown_);
        setMessage(treeShown_ ? L"Showing the folder tree" : L"Folder tree hidden; Ctrl+B shows it");
        return true;
    }
    if (ctrl && k == 'M') {
        if (!notes_) {
            setMessage(L"No notes here: this folder can't be written to");
            return true;
        }
        notesShown_ = !notesVisible();
        showTree(treeShown_ || notesShown_);   // they lie under the tree: shown, they bring it back
        setMessage(notesShown_ ? L"Showing the notes" : L"Notes hidden; Ctrl+M shows them");
        return true;
    }
    if (alt && k == VK_LEFT) { goBack(); return true; }
    if (alt && k == VK_RIGHT) { goForward(); return true; }
    if (alt && k == VK_UP) { goUp(); return true; }
    if (alt && k == VK_HOME) { goHome(); return true; }
    if (alt && k == VK_RETURN && focus == list) {   // the selection's properties, or with nothing selected the folder's own
        // A tab not available (4.3) or still switching shows a cleared list, which shows no folder, not This PC.
        if (!list_.shows(tab().path)) return true;
        std::vector<Item> items = list_.selectedItems();
        if (refused(list_.dir(), items) || !reaches(list_.dir())) return true;
        Com<IContextMenu> menu = items.empty() ? itemMenu(wnd_, list_.dir()) : itemMenu(wnd_, list_.dir(), items);
        ++propertiesAsked_;
        invokeVerb(wnd_, menu.get(), "properties");
        return true;
    }
    if (k == VK_TAB && !ctrl && !alt) {
        HWND order[] = {address_, filter_, tree_.hwnd(), notes_, list};
        int i = int(std::find(std::begin(order), std::end(order), focus) - std::begin(order));
        HWND next;
        do {   // past the tree and the notes while they are hidden
            i = (i + (shift ? 4 : 1)) % 5;
            next = order[i];
        } while ((next == tree_.hwnd() && !treeShown_) || (next == notes_ && !notesVisible()));
        if (next == list) focusList();
        else if (next == tree_.hwnd() || next == notes_) SetFocus(next);
        else focusEdit(next);
        return true;
    }
    if (key.message != WM_KEYDOWN) return false;

    if (focus == address_) {
        if (k == VK_RETURN) { goToTyped(); return true; }
        if (k == VK_ESCAPE) {
            heldTyped_.reset();   // and what was typed while a tab switch reads its folder goes with it (5.3)
            SetWindowTextW(address_, locationText(tab().path).c_str());
            focusList();
            return true;
        }
        if (ctrl && k == VK_BACK) { deleteWordBefore(address_); return true; }
        return false;
    }
    if (focus == filter_) {
        if (k == VK_ESCAPE) { SetWindowTextW(filter_, L""); focusList(); return true; }
        if (k == VK_DOWN) { focusList(); return true; }
        if (ctrl && k == VK_BACK) { deleteWordBefore(filter_); return true; }
        if (k == VK_RETURN) {   // opens the highlighted item only (5.4), even if other matches are still selected
            list_.select({}, list_.focusedName());
            focusList();
            activate(ctrl);
            return true;
        }
        return false;
    }
    if (focus == notes_ && k == VK_ESCAPE) { focusList(); return true; }
    if (focus == notes_ && ctrl && k == VK_RETURN) { openNoteLine(); return true; }
    if (k == VK_BACK && (focus == list || focus == tree_.hwnd())) {
        if (goUp() && !std::exchange(hintedUp_, true)) lateHint_ = L"Up (Alt+Left goes back)";
        return true;
    }
    if (focus == list) {
        if (k == VK_RETURN) { activate(ctrl); return true; }
        if (k == VK_DELETE) { deleteSelection(shift); return true; }
        if (k == VK_F2) {   // the focused item when it is selected, as Rename on the menu (itemVerb)
            std::vector<int> rows = list_.selection();
            int focused = list_.focused();
            bool chosen = !ctrl && std::find(rows.begin(), rows.end(), focused) != rows.end();
            if (!rows.empty()) list_.rename(chosen ? focused : rows[0]);
            return true;
        }
        if (k == VK_ESCAPE && GetWindowTextLengthW(filter_) > 0) { SetWindowTextW(filter_, L""); return true; }
        if (ctrl && shift && k == 'N') { newFolder(); return true; }
        if (ctrl && k == 'A') { list_.selectAll(); return true; }
        if (ctrl && shift && k == 'C') { copyPaths(); return true; }
        if (ctrl && (k == 'C' || k == 'X')) {
            std::vector<Item> items = list_.selectedItems();
            if (items.empty() || refused(list_.dir(), items) || !reaches(list_.dir())) return true;
            if (copyToClipboard(wnd_, list_.dir(), items, k == 'X')) {
                setMessage(std::to_wstring(items.size()) + (k == 'X' ? L" item(s) cut" : L" item(s) copied"));
            } else {
                warn(L"Can't put the items on the clipboard");
            }
            return true;
        }
        if (ctrl && k == 'V') {
            if (!refused(list_.dir()) && reaches(list_.dir()) && !pasteInto(wnd_, list_.dir()))
                warn(L"Can't read the clipboard");
            return true;
        }
        return false;
    }
    return false;
}

void App::focusList() {
    SetFocus(list_.hwnd());
    if (ListView_GetSelectedCount(list_.hwnd()) == 0 && list_.focused() >= 0)
        ListView_SetItemState(list_.hwnd(), list_.focused(), LVIS_SELECTED, LVIS_SELECTED);
}

// ---------------------------------------------------------------- navigation

void App::open(const std::wstring& path, Nav nav, ViewState view, Origin origin) {
    heldTyped_.reset();   // a newer request than what was typed while a tab switch read its folder (4.2)
    if (list_.renaming()) ListView_CancelEditLabel(list_.hwnd());
    // A new folder starts unfiltered (5.4): cleared now, so letters typed while it loads filter it.
    std::wstring filter = windowText(filter_);
    if (nav != Nav::Refresh && !filter.empty()) SetWindowTextW(filter_, L"");
    // A move that takes over from a tab switch lets the switch's read go on (kept_, 4.2), and so does a further move
    // on that tab; anything else makes it of no use. Set before the newest load is, so that read never stops.
    bool move = nav == Nav::New || nav == Nav::Back || nav == Nav::Forward;
    bool replacing = move && pending_.generation && pending_.tabId == tab().id;   // this tab's load still out
    // A move that takes over from another move finds the box already emptied by that one: the filter of the folder
    // still shown is the one that move kept, to come back if this one fails too.
    bool fromMove = pending_.nav == Nav::New || pending_.nav == Nav::Back || pending_.nav == Nav::Forward;
    if (replacing && fromMove && filter.empty()) filter = std::move(pending_.filter);
    // A refresh of the tab's folder that a move replaces waits for it: it reads again if the move fails (4.5), keeping
    // what it was asked to select unless a newer request waits.
    if (replacing && pending_.nav == Nav::Refresh)
        queueRefresh(tab().path, false, queued_.view.asks() ? ViewState{} : std::move(pending_.view));
    if (replacing && pending_.nav == Nav::Switch) {
        kept_ = std::move(pending_);
    } else if (!move) {
        kept_ = {};
    }
    g_keptLoad = kept_.generation;
    UINT generation = ++generation_;
    g_newestLoad = generation;
    pending_ = {generation, nav, std::move(view), tab().id, std::move(origin), std::move(filter)};
    SetTimer(wnd_, kLoadingTimer, 250, nullptr);   // say "Loading..." only if it is slow
    if (nav == Nav::Switch) {
        // Show the new tab at once; until its folder loads the list has none, so nothing acts on the old one.
        list_.clear();
        showLocation();
        showStatus();
    }
    bool tabsOwn = nav == Nav::Refresh || nav == Nav::Switch;   // the tab's own folder, not one it moves to
    inBackground([wnd = wnd_, generation, path, tabsOwn, key = list_.sortKey(), ascending = list_.sortAscending()] {
        auto replaced = [generation] { return g_newestLoad != generation && g_keptLoad != generation; };
        auto result = std::make_unique<Listing>(tabsOwn ? listTabFolder(path, true, replaced)
                                                        : listFolder(path, true, replaced));
        if (!replaced()) {   // off the window's thread: the shell's type names and icons, and a big folder's sort
            fillTypes(result->items);
            sortItems(result->items, key, ascending);
            result->sorted = {key, ascending};
        }
        // Own icons, which need a disk (or network) lookup, are read later, for the rows the list shows.
        post(wnd, WM_APP_LOADED, generation, std::move(result));
    });
}

void App::onLoaded(Listing&& listing, UINT generation) {
    // A tab switch's read that a move took over (kept_) shows the tab's folder, as the switch would have, as soon as
    // it is back: while the move still loads, which then goes on from that folder, or after it came to nothing (4.2).
    bool keptBack = kept_.generation && generation == kept_.generation;
    bool counted = generation != uncountedLoad_;
    if (counted) ++loadsDone_;
    if (!keptBack && generation != pending_.generation) {   // superseded (open() sets both together)
        if (counted && listing.error != ERROR_OPERATION_ABORTED) ++loadsWasted_;
        return;
    }
    bool moving = keptBack && pending_.generation;   // the move is still out: "Loading..." and its hint are its own
    if (!moving) {
        KillTimer(wnd_, kLoadingTimer);
        // Any load, not only navigation, may have said "Loading...": what it took the place of comes back (4.1, 4.2).
        if (loadMessageShown_) setMessage(said_);
    }
    Pending p = std::exchange(keptBack ? kept_ : pending_, {});
    if (keptBack) g_keptLoad = 0;
    if (tab().id != p.tabId) return;
    if (p.nav == Nav::Refresh && list_.renaming()) {
        // 4.2: never apply a refresh under an open rename box (Enter would rename whatever row moved there).
        // Retry once it closes, keeping what this load was asked to select unless a newer request waits.
        queueRefresh(list_.dir(), false, queued_.view.asks() ? ViewState{} : std::move(p.view));
        return;
    }
    // A move's hint (5.4), said once it lands; an error takes its place. A move still out keeps its own.
    const wchar_t* hint = moving ? nullptr : std::exchange(lateHint_, nullptr);
    Tab& t = tab();

    // A chosen Home that can't be read as the window starts (a network drive off, the folder gone): the user folder in
    // its place, and why (5.10). Asked only of the start's own read, and not while a move the user made meanwhile is
    // still out: reading the user folder would drop that move.
    bool homeStarting =
        std::exchange(homeStarting_, false) && !moving && p.nav == Nav::Switch && samePath(listing.path, home());
    if (listing.error && homeStarting) {
        t.path = knownFolder(FOLDERID_Profile);
        showTab();
        setMessage(L"Home \"" + locationText(listing.path) + L"\" is not available: " + errorText(listing.error));
        return;
    }
    if (listing.error) {
        heldTyped_.reset();   // typed for a folder that can't be shown
        return onLoadFailed(listing, p);
    }
    kept_ = {};   // the tab shows a folder: a switch's read kept for a move is of no use any more
    g_keptLoad = 0;

    std::wstring old = t.path;
    bool sameFolder = list_.shows(listing.path);
    switch (p.nav) {
    case Nav::New:
        if (!samePath(old, listing.path)) {
            t.back.push_back(old);
            t.forward.clear();
        }
        break;
    case Nav::Back:
        if (!t.back.empty()) t.back.pop_back();
        t.forward.push_back(old);
        break;
    case Nav::Forward:
        if (!t.forward.empty()) t.forward.pop_back();
        t.back.push_back(old);
        break;
    case Nav::Refresh:
    case Nav::Switch:
        break;
    }
    if (t.back.size() > kMaxHistory) t.back.erase(t.back.begin());
    if (t.forward.size() > kMaxHistory) t.forward.erase(t.forward.begin());

    ViewState view = std::move(p.view);
    if (!listing.file.empty()) {   // the tab's own folder turned out to be a file (4.3)
        view = ViewState::selecting(listing.file);
        // Another folder than the one a refresh began in, so it starts unfiltered (5.4). A tab switch cleared the
        // filter as it began, and what was typed since stays.
        if (p.nav == Nav::Refresh) SetWindowTextW(filter_, L"");
    }
    // An item a rename, delete or new folder asked for (a tab switch restores the scroll exactly instead).
    bool requested = p.nav == Nav::Refresh && view.asks();
    bool moved = p.nav == Nav::New || p.nav == Nav::Back || p.nav == Nav::Forward;
    bool reload = p.nav == Nav::Refresh && sameFolder;
    if (reload) {
        if (!view.asks()) view = currentView();
        if (view.top < 0) view.top = list_.topRow();
    }
    if (moved && !view.asks()) {
        // Going up (or back to a parent) selects the folder you came from.
        std::wstring child = childToward(listing.path, old);
        if (!child.empty()) view = ViewState::selecting(child);
    }

    t.path = listing.path;
    t.unavailable = false;
    // A move that lands on the folder a queued refresh is about has just read it. Not one from the watch, whose notice
    // may have come during this read, nor one with an item to select (4.5).
    if (moved && refreshQueued_ && queued_.dir && samePath(*queued_.dir, t.path) && !queued_.above &&
        !queued_.view.asks()) {
        KillTimer(wnd_, kRefreshTimer);
        refreshQueued_ = false;
        queued_ = {};
    }
    FILETIME written = listing.written;
    // The tree follows the folder shown: its node is read again when the subfolders or shortcuts changed (5.5).
    // Most folders have no node there, and then their names need no comparing.
    bool inTree = reload && tree_.hasNode(t.path);
    std::vector<std::wstring> treeNames = inTree ? list_.treeNames() : std::vector<std::wstring>{};
    // A rename box still open is on a row that leaves: closed as Esc closes it, so the name typed so far is dropped.
    // Closed with the rows, as below, it would be given to the file (4.2).
    bool renaming = list_.renaming();
    list_.dropRename();
    list_.setListing(std::move(listing));
    if (inTree && treeNames != list_.treeNames()) tree_.refreshFolder(t.path);
    int row = list_.select(view.select, view.focus);
    if (row < 0 && !requested && view.focusRow >= 0 && list_.count() > 0)   // the focused item is gone (4.5):
        row = list_.focusRow(std::min(view.focusRow, list_.count() - 1));   // the item in its place takes the focus
    if (view.top >= 0) list_.scrollToRow(view.top);   // a refresh keeps the scroll position (4.5)...
    if (view.top < 0 || requested) list_.ensureVisible(row);   // ...but what the user just made or renamed shows
    // A rename the read made wait (a slow share) opens unless the user went on to type in a box meanwhile, a rename box
    // of their own among them: what they typed there would go into the name, and their Enter rename the item.
    HWND focus = GetFocus();
    bool typing = renaming || (focus && (focus == address_ || focus == filter_ || focus == notes_));
    if (view.rename && row >= 0 && !typing) list_.rename(row);

    // A move shows where the tab is now. A tab switch showed it when it began, and the address bar may hold what the
    // user typed since (5.3), unless it landed elsewhere: a tab made on a file shows the file's folder (5.10).
    if (moved) {
        showLocation(samePath(old, t.path));
        setMessage(hint ? hint : L"");   // a navigation clears the message, or says its hint
    } else if (!samePath(old, t.path)) {
        showLocation();
    }
    // The first folder shown says how to see the keys (5.10), unless the status bar says something else by now.
    if (std::exchange(firstFolder_, false) && message().empty()) setMessage(L"F1 shows the keys");
    showStatus();

    // The folder shows first, then gets its watch: setting one up takes up to 75 ms, which the rows waited for (4.7).
    // The watch stays while it watches the folder shown: a reload is not a change.
    RedrawWindow(wnd_, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
    if (!watch_.watches(t.path)) {
        watchNumber_ = (watchNumber_ + 1) % kWatchMessages;
        watch_ = FolderWatch(wnd_, WM_APP_CHANGED + watchNumber_, t.path);
    }
    // A change during the read, before the watch was there, is missed by both: the folder's own time tells (4.5).
    FILETIME now = folderWritten(t.path);
    if (CompareFileTime(&now, &written) != 0) queueRefresh(t.path);
    // What was typed while a tab switch read this folder goes on now that it is shown (goToTyped), if the user is still
    // where it was typed: the address bar still holding it, or the notes it came from. Gone on to something else, they
    // would have it take the focus from there, or run what they typed over (5.3).
    if (heldTyped_ && list_.shows(t.path)) {
        Typed held = std::move(*heldTyped_);
        heldTyped_.reset();
        HWND where = GetFocus();
        if (held.notes ? where && where == notes_ : where == address_ && windowText(address_) == held.text) {
            SetWindowTextW(address_, held.text.c_str());
            goToTyped(held.notes);
        }
    }
}

// The address bar, title, buttons and tabs follow the current tab's folder: shown by a tab switch at once, and by a
// move once its folder is there. A load that lands or fails otherwise changes none of them.
void App::showLocation(bool sameFolder) {
    const Tab& t = tab();
    if (!sameFolder || GetFocus() != address_) SetWindowTextW(address_, locationText(t.path).c_str());
    SetWindowTextW(wnd_, displayName(t.path).c_str());   // the folder's name alone, as Explorer: the icon says which app
    EnableWindow(back_, !t.back.empty());
    EnableWindow(forward_, !t.forward.empty());
    EnableWindow(up_, !t.path.empty());
    showTabs();
}

// The folder could not be read: decide what to show or do instead.
void App::onLoadFailed(const Listing& listing, const Pending& p) {
    if (p.nav == Nav::Refresh || p.nav == Nav::Switch) {
        showUnavailable(listing.path, listing.error);
        return;
    }
    // A move that fails or opens a file leaves the tab where it was: its filter comes back, unless retyped. A rename
    // box opened meanwhile is closed by that, not by the user, so what was typed in it is not given to the file
    // (4.2): first, as the filter's rows would close it keeping the name. So it is for a file to open (a question
    // first, a program that takes the focus, a shortcut's folder).
    bool refilter = GetWindowTextLengthW(filter_) == 0 && !p.filter.empty();
    if (refilter || listing.isFile) list_.dropRename();
    if (refilter) SetWindowTextW(filter_, p.filter.c_str());
    // A tab switch this move took over reads on: the tab waits for what it finds (onLoaded, 4.2).
    if (kept_.generation) SetTimer(wnd_, kLoadingTimer, 250, nullptr);   // "Loading..." if it is slow (4.1)
    if (!p.origin.shortcut.empty() && listing.isFile) {
        // A shortcut that leads to a file: Windows opens it (never an unreachable one: that would hang, then fail).
        openFile(wnd_, p.origin.shortcut);
    } else if (p.origin.typed && listing.isFile) {   // a file or shortcut typed in the address bar
        if (p.origin.asks && !mayRun(true, listing.path)) {
            // What was typed stays, to be put right (5.3); a line of the notes is not in the address bar any more.
            if (!p.origin.notes && GetFocus() == list_.hwnd()) focusEdit(address_);
        } else if (isShortcut(listing.path)) {
            // A folder opens here, or in a background tab when a reply that came while it asked (Ctrl+O's saved tabs)
            // showed another tab; a program or web link is Windows' (4.4).
            openShortcut(listing.path, tab().id != p.tabId);
        } else if (!refused(listing.path)) {
            openFile(wnd_, listing.path);
            showLocation(true);   // the tab stays: what the user types there meanwhile stays too (5.3)
        }
    } else {
        // Let the user fix what they typed (5.3), unless they moved on: a dead share fails a minute later. A line of the
        // notes is not in the address bar any more.
        if (p.origin.typed && !p.origin.notes && GetFocus() == list_.hwnd()) focusEdit(address_);
        // A history entry whose folder is gone is dropped, so Back/Forward can move past it.
        Tab& t = tab();
        std::vector<std::wstring>& history = p.nav == Nav::Back ? t.back : t.forward;
        if ((p.nav == Nav::Back || p.nav == Nav::Forward) && !history.empty() &&
            samePath(history.back(), listing.path)) {
            history.pop_back();
            EnableWindow(back_, !t.back.empty());
            EnableWindow(forward_, !t.forward.empty());
        }
        warn(displayName(listing.path) + L": " + errorText(listing.error));
    }
}

// A tab never changes its folder by itself (a drive may come back): show it empty and say why. The list gets
// no folder, so nothing asks Windows about it (that can freeze the window for 20-40 s).
void App::showUnavailable(const std::wstring& path, DWORD error) {
    list_.clear();
    tab().unavailable = true;
    watch_ = {};
    said_.clear();   // this says it all, and when a folder lands nothing takes its place
    showLoadMessage(L"\"" + locationText(path) + L"\" is not available: " + errorText(error) + L"   (F5 tries again)");
    showStatus();
}

void App::goBack() {
    if (!tab().back.empty()) open(tab().back.back(), Nav::Back);
}

void App::goForward() {
    if (!tab().forward.empty()) open(tab().forward.back(), Nav::Forward);
}

bool App::goUp() {
    if (tab().path.empty()) return false;
    open(parentPath(tab().path), Nav::New);
    return true;
}

std::wstring App::home() const { return chosenHome_.empty() ? knownFolder(FOLDERID_Profile) : chosenHome_; }

void App::goHome() { open(home(), Nav::New); }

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

bool App::refresh(ViewState view) {
    // A load is in progress: start nothing (a held F5 would pile up stuck threads on a dead share). That load
    // may predate the caller's change, so keep what it wants selected for a queued refresh. A rename is never
    // interrupted (4.2): the refresh is queued, and the queue waits for the rename to end (onTimer).
    bool renaming = list_.renaming();
    if (loading() || renaming) {
        if (view.asks() || renaming) queueRefresh(list_.dir(), false, std::move(view));
        return false;
    }
    if (view.asks()) queued_.view = {};   // newer than any request still waiting
    open(tab().path, Nav::Refresh, std::move(view));
    return true;
}

void App::goToTyped(bool notes) {
    std::wstring text = windowText(address_);
    // Nothing typed, or only blanks and quotes: nowhere to go. The path comes back, as on Esc.
    if (text.find_first_not_of(L" \t\"") == std::wstring::npos) {
        SetWindowTextW(address_, locationText(tab().path).c_str());
        focusList();
        return;
    }
    std::wstring typed = expandVars(text);   // only what the user typed has its %VARS% expanded (a command's too)
    // A line of the notes goes on from the address bar but is not left there, however it ends: Enter there would run it
    // unasked (5.12). A line typed by hand that goes no further stays, selected, to be put right (5.3).
    if (notes) SetWindowTextW(address_, locationText(tab().path).c_str());
    auto stop = [&] {
        if (!notes) focusEdit(address_);
    };
    // A line that starts with "use" has the notes' variables filled in (5.12). Their values were not typed just now
    // either: it asks as a line of the notes does.
    Filled fill{typed};
    if (typed.find(L'{') != std::wstring::npos)
        fill = fillIn(typed, notes_ ? notesText() : L"", knownFolder(FOLDERID_Profile));
    if (!fill.error.empty()) {
        warn(fill.error);
        return stop();
    }
    bool asks = notes || fill.used;
    typed = fill.text;
    std::wstring path = normalizePath(typed);
    // "..", subfolder names and relative paths (".\x", "a\b") open here: Windows would use Explorer (4.4). So does a
    // shortcut's name, as its path would: only a .lnk's, as a program's name is the PATH's alone (5.3).
    bool relative = isRelativePath(path);
    // While a tab switch reads the tab's folder the list shows none, so a subfolder's name would pass for a
    // program's (5.3): what was typed waits until the folder is shown, then goes on (onLoaded). A move drops it.
    if (path != L".." && !path.empty() && !isAbsolutePath(path) && loading() && !list_.shows(tab().path)) {
        heldTyped_ = Typed{text, notes};
        return;
    }
    // GetFullPathName folds "." and ".." away, but it also drops the period or blank a name ends in ("data." would be
    // "data"): with such a name in it the path goes as named, as such a folder is read and its row opens (5.4).
    if (path == L"..") path = parentPath(tab().path);
    else if (!tab().path.empty() && (list_.opensHere(path) || relative))
        path = normalizePath(asNamed(joinPath(tab().path, path)));
    if (path.empty() || isAbsolutePath(path)) {
        // Checked on the loader's thread, so a dead share cannot freeze the window; a file opens then.
        open(path, Nav::New, {}, Origin::addressBar(asks, notes));
        focusList();
        return;
    }
    // A command ("cmd", a web address...), run in the folder shown: a dead tab folder would hold up its start.
    // On This PC a relative place has no folder (Windows would open its own start folder in Explorer). And a line
    // whose first word a variable filled in is a path or nothing (5.12).
    if ((relative && tab().path.empty()) || fill.path) {
        warn(L"Can't find \"" + (fill.path ? typed : text) + L"\"");
        return stop();   // left selected, like a bad path, so it can be corrected (5.3)
    }
    // Where it runs, taken before the question: a reply that comes while it asks (Ctrl+O's saved tabs) may show another
    // tab. With no folder shown (This PC, a tab not available) the home folder, as for Ctrl+`: Windows would give the
    // program Qoqdir's own working folder, System32 (5.3).
    std::wstring dir = terminalFolder();
    if (refused(dir)) return stop();   // the program would start in another folder (5.4)
    if (asks && !mayRun(false, typed, fill.whole)) return stop();   // not typed just now: not without a yes (5.12)
    // Finding the program reads every folder on the PATH, and starting it can wait on Windows (a UAC prompt): both on
    // a worker, so a folder on the PATH that doesn't answer can't hold the window (4.1). Its reply says Can't find, or
    // puts the path back and goes to the list (WM_APP_COMMAND). A close meanwhile doesn't stop it (holdProcess, 4.9).
    inBackground([wnd = wnd_, seq = ++commands_, typed, text, dir, used = fill.used, plain = fill.plain,
                  hold = holdProcess()] {
        Ran ran = used ? runFilled(wnd, typed, dir, plain) : runCommand(wnd, typed, dir) ? Ran::yes : Ran::no;
        post(wnd, WM_APP_COMMAND, 0, std::make_unique<CommandDone>(CommandDone{seq, ran, text}));
    });
}

void App::activate(bool inNewTab) {
    std::vector<int> rows = list_.selection();
    if (rows.empty() && list_.focused() >= 0) rows = {list_.focused()};
    if (rows.size() == 1 && !list_.at(rows[0]).isDir() && isShortcut(list_.at(rows[0]).name)) {
        openShortcut(list_.pathAt(rows[0]), inNewTab);
        return;
    }
    std::vector<std::wstring> dirs, files;
    std::vector<std::pair<std::wstring, std::wstring>> links;   // a shortcut to a file, and that file
    for (int row : rows) {
        std::wstring path = list_.pathAt(row);
        bool folder = list_.at(row).isDir();
        // A shortcut to a folder counts as that folder, so it opens in a tab (Windows would use Explorer).
        if (!folder) {
            std::optional<ShortcutTarget> target = shortcutTarget(path);
            folder = opensInTab(target) && target->folder;
            if (folder) {
                path = target->path;
            } else if (target && isAbsolutePath(target->path)) {
                links.emplace_back(path, target->path);
                continue;
            }
        }
        (folder ? dirs : files).push_back(path);
    }
    size_t opened = files.size() + links.size();
    std::wstring many = L"Open " + std::to_wstring(opened) + L" files?";
    auto box = [&] { return MessageBoxW(wnd_, many.c_str(), kAppName, MB_OKCANCEL | MB_ICONQUESTION); };
    int asked = tab().id;   // a reply that comes while it asks (Ctrl+O's saved tabs) may show another tab
    if (opened > 15 && (answers_ ? answers_(many) : ignoringHeldEnter(box)) != IDOK) return;
    for (const auto& f : files) {
        if (refused(f)) continue;
        if (onLocalDrive(f)) openFile(wnd_, f);
        else links.emplace_back(f, f);   // on a server, which may have stopped answering since the folder was read
    }
    // Windows would look for a shortcut's file here, on the window's thread, and for a file on a server: one that is
    // gone, or on a server that is off, holds the window, and Windows asks about it in a box (4.1, 4.4). A worker looks
    // first, and the reply opens those whose file is there, as the loader does for a shortcut opened alone.
    if (!links.empty())
        inBackground([wnd = wnd_, links] {
            auto found = std::make_unique<LinksFound>();
            for (const auto& [lnk, file] : links) {
                DWORD attrs = GetFileAttributesW(file.c_str());
                DWORD error = attrs == INVALID_FILE_ATTRIBUTES ? GetLastError() : 0;
                // A shortcut made while its folder was missing says "file" for good: Windows would open that folder in
                // Explorer (4.4). What is there decides.
                if (!error && (attrs & FILE_ATTRIBUTE_DIRECTORY)) found->folders.push_back(file);
                else if (!error) found->there.push_back(lnk);
                else if (found->why.empty()) found->why = displayName(file) + L": " + errorText(error);
            }
            post(wnd, WM_APP_LINKS, 0, std::move(found));
        });
    if (dirs.size() == 1 && !inNewTab && tab().id == asked) {
        open(dirs[0], Nav::New);
    } else if (!dirs.empty()) {   // background tabs, also for one folder not to take over the tab shown now; the bar
                                  // drawn once for them all, not once each
        for (const auto& d : dirs) tabs_.push_back(makeTab(d));
        showTabs();
    }
}

// A shortcut to a folder or This PC opens here, or in a background tab; Windows opens anything else.
// Whether the target really is a folder, the loader finds out on its thread (it may be on a network).
void App::openShortcut(const std::wstring& path, bool inNewTab, bool keyed) {
    std::optional<ShortcutTarget> target = shortcutTarget(path);
    // Moving onto it with the keyboard opens a folder shortcut, but not a program or a web link: those need Enter, a
    // click or the menu, so arrowing through Bookmarks starts nothing (4.4, 5.6).
    if (keyed && !(target && target->folder)) return;
    if (!opensInTab(target)) {
        if (!refused(path)) openFile(wnd_, path);   // a web link, a program, a library...
        return;
    }
    if (inNewTab && target->folder) newTab(target->path, false);
    // Moved onto with the keyboard, it opens as a folder or not at all: a "folder" that turns out to be a file is not
    // handed to Windows, so arrowing through Bookmarks starts nothing (5.6).
    else open(target->path, Nav::New, {}, keyed ? Origin{} : Origin::fromShortcut(path));
}

// ---------------------------------------------------------------- picked items (5.13)

// What Pick gives, or a drop on the status bar: each item once, kept by its shell ID.
void App::pick(IDataObject* data) {
    std::vector<std::wstring> names;
    std::vector<Pidl> ids = itemIds(data, names);
    std::set<std::wstring> held;
    for (const PickedItem& item : picked_) held.insert(toLower(item.name));
    for (size_t i = 0; i < ids.size(); ++i)
        if (held.insert(toLower(names[i])).second) picked_.push_back({std::move(ids[i]), std::move(names[i])});
    showPicked();
}

// Move picked items here, Copy picked items here: into 'dir', the folder shown when it was chosen, if it is shown still
// (a load can land while a menu is open). Windows' copy engine does it on a worker, as it deletes (4.7): the window
// keeps answering for a big folder, and an item on a server that stopped answering holds only the worker. Done, what
// it put is picked no more (WM_APP_PUT); given up (Cancel or Skip), they stay picked.
void App::putPicked(bool move, const std::wstring& dir) {
    if (picked_.empty() || putting_ || dir.empty() || !list_.shows(dir) || refused(dir) || !reaches(dir)) return;
    auto ids = std::make_shared<std::vector<Pidl>>();   // the worker's own copies
    std::vector<std::wstring> names;
    for (const PickedItem& item : picked_) {
        ids->emplace_back(ILCloneFull(item.id.get()));
        names.push_back(item.name);
    }
    putting_ = true;
    inBackground([wnd = wnd_, ids, names, dir, move, hold = holdProcess()] {
        std::vector<PCIDLIST_ABSOLUTE> raw;
        for (const Pidl& id : *ids) raw.push_back(id.get());
        bool done = putItems(wnd, raw, dir, move);
        post(wnd, WM_APP_PUT, done, std::make_unique<PutDone>(PutDone{names}));
    });
}

void App::clearPicked() {
    picked_.clear();
    showPicked();
}

void App::showPicked() {
    layout();   // which gives the status bar its right end, or takes it away
    std::wstring count = std::to_wstring(picked_.size()) + (picked_.size() == 1 ? L" item picked" : L" items picked");
    if (!picked_.empty()) SendMessageW(status_, SB_SETTEXTW, 2, reinterpret_cast<LPARAM>(count.c_str()));
}

// A click on "3 items picked": the items, each shown where it is when chosen (20 at most), and what can be done.
void App::pickedMenu(POINT screenPt) {
    const std::wstring dir = list_.dir();   // "here", as the menu opens
    // The items listed, kept by name: a Move or Copy that ends while the menu is up takes some from picked_.
    std::vector<std::wstring> listed;
    Menu menu(CreatePopupMenu());
    for (size_t i = 0; i < picked_.size() && i < 20; ++i) {
        listed.push_back(picked_[i].name);
        std::wstring label = leafName(listed[i]) + L"\t" + parentPath(listed[i]);   // its folder at the right
        for (size_t at = 0; (at = label.find(L'&', at)) != label.npos; at += 2) label.insert(at, 1, L'&');   // one shows
        AppendMenuW(menu.get(), MF_STRING, i + 1, label.c_str());
    }
    if (size_t more = picked_.size() - listed.size())
        AppendMenuW(menu.get(), MF_GRAYED, 0, (L"and " + std::to_wstring(more) + L" more").c_str());
    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    UINT put = putting_ ? MF_GRAYED : MF_STRING;   // one Move or Copy at a time
    AppendMenuW(menu.get(), put, 1001, L"Move here");
    AppendMenuW(menu.get(), put, 1002, L"Copy here");
    AppendMenuW(menu.get(), MF_STRING, 1003, L"Clear picked items");
    pickedChoice(UINT(TrackPopupMenuEx(menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, wnd_, nullptr)),
                 listed, dir);
}

void App::pickedChoice(UINT id, const std::vector<std::wstring>& listed, const std::wstring& dir) {
    if (id == 1001 || id == 1002) putPicked(id == 1001, dir);
    else if (id == 1003) clearPicked();
    else if (id >= 1 && id <= listed.size())
        open(parentPath(listed[id - 1]), Nav::New, ViewState::selecting(leafName(listed[id - 1])));
}

// A shortcut's Open file location (the menu's opencontaining): the folder its target is in, shown here with the target
// selected, where Windows would show it in Explorer (4.4).
void App::openTargetLocation(const std::wstring& lnk) {
    std::optional<ShortcutTarget> target = shortcutTarget(lnk);
    if (!opensInTab(target)) warn(L"Can't show where \"" + leafName(lnk) + L"\" points");   // a web link, a library...
    else if (target->path.empty()) open(L"", Nav::New);   // This PC: in no folder here
    else open(parentPath(target->path), Nav::New, ViewState::selecting(leafName(target->path)));
}

// Rename on a tree node's menu happens in the file list, in the node's parent folder.
void App::renameNode(const std::wstring& path) {
    if (parentPath(path).empty()) return;   // This PC, a drive or a share: nothing to rename here
    ViewState v = ViewState::selecting(leafName(path));
    v.rename = true;
    open(parentPath(path), Nav::New, v);
}

// A node in the tree: a folder, or a bookmark shortcut (the tree says which, so a folder named "x.lnk" opens as a
// folder, not through the shell as a link, 5.6).
void App::openNode(const std::wstring& path, bool inNewTab, bool shortcut, bool keyed) {
    if (shortcut) openShortcut(path, inNewTab, keyed);
    else if (inNewTab) newTab(path, false);
    else open(path, Nav::New);
}

ViewState App::currentView() const {
    ViewState v;
    v.select = list_.selectedNames();
    v.focus = list_.focusedName();
    v.focusRow = list_.focused();
    v.top = list_.topRow();
    return v;
}

// Not while the tab's folder is still loading after a switch: that would forget what it showed before.
void App::rememberView() {
    if (loading() && pending_.nav == Nav::Switch) return;
    SetWindowTextW(filter_, L"");   // the tab comes back unfiltered (5.4): remember the unfiltered rows
    if (list_.shows(tab().path)) tab().view = currentView();
}

// ---------------------------------------------------------------- tabs

Tab App::makeTab(const std::wstring& path) {
    Tab t;
    t.id = nextTabId_++;
    t.path = path;
    return t;
}

// New tabs go at the end, so the newest is always the last one. Switching to a tab shows the tabs anew by itself
// (open, showLocation), so only the tab functions that don't switch show them.
void App::newTab(std::wstring path, bool switchTo) {
    tabs_.push_back(makeTab(path));
    if (switchTo) switchTab(int(tabs_.size()) - 1);
    else showTabs();
}

void App::closeTab(int index) {
    if (tabs_.size() <= 1 || index < 0 || index >= int(tabs_.size())) return;
    bool wasActive = index == active_;
    tabs_.erase(tabs_.begin() + index);
    if (index < active_) --active_;
    active_ = std::min(active_, int(tabs_.size()) - 1);
    if (wasActive) showTab();
    else showTabs();
}

void App::closeOtherTabs(int index) {
    if (index < 0 || index >= int(tabs_.size())) return;
    bool wasActive = index == active_;
    Tab keep = std::move(tabs_[size_t(index)]);
    tabs_.clear();
    tabs_.push_back(std::move(keep));
    active_ = 0;
    if (wasActive) showTabs();
    else showTab();
}

void App::switchTab(int index) {
    if (index < 0 || index >= int(tabs_.size()) || index == active_) {
        showTabs();
        return;
    }
    // The tab bar never takes the focus: commit an open rename box first by moving the focus to the list, as a click
    // anywhere else does (5.4).
    if (list_.renaming()) SetFocus(list_.hwnd());
    rememberView();
    active_ = index;
    showTab();
}

// Moves the current tab to another place, the others closing up. Each tab takes its folder, history and view
// along: nothing is reloaded.
void App::moveTab(int to) {
    if (to == active_ || to < 0 || to >= int(tabs_.size())) return;
    Tab moved = std::move(tab());
    tabs_.erase(tabs_.begin() + active_);
    tabs_.insert(tabs_.begin() + to, std::move(moved));
    active_ = to;
    showTabs();
}

// The current tab is dragged along the bar, the cursor (x) over tab 'over': it moves there once the cursor is past
// that tab's middle, so a slip during a click moves nothing, and once it would land under the cursor: any sooner,
// tabs of different widths would swap back and forth.
void App::dragTab(int over, int x) {
    RECT from{}, to{};
    if (over == active_ || !TabCtrl_GetItemRect(tabBar_, active_, &from) || !TabCtrl_GetItemRect(tabBar_, over, &to))
        return;
    LONG width = from.right - from.left, middle = (to.left + to.right) / 2;
    if (over > active_ ? x >= std::max(to.right - width, middle) : x < std::min(to.left + width, middle)) moveTab(over);
}

// The folder of the tab under the cursor, for a drop. That tab shows as the current one while hovered (plain tabs
// take no highlight); the current tab's name keeps its bullet.
std::optional<std::wstring> App::tabDropTarget(const POINT* screenPt) {
    int hover = screenPt ? tabAt(tabBar_, *screenPt) : -1;
    if (hover != dropTab_) {
        TabCtrl_SetCurSel(tabBar_, hover >= 0 ? hover : active_);
        dropTab_ = hover;
    }
    if (!screenPt) dragEnded();
    else treeWhyGone();   // the drag is over the tab bar now (5.5)
    if (hover < 0 || hover >= int(tabs_.size())) return std::nullopt;
    const Tab& t = tabs_[size_t(hover)];
    // Not into This PC, and not into a folder that has not loaded here; the drop target itself refuses the one the
    // files come from (4.8). One on the network waits for its server to answer a worker (4.1).
    if (t.path.empty() || t.unavailable || !mayDropOn(t.path)) return std::nullopt;
    return t.path;
}

// Whether a drag's drop may go to `dir` now: at once on a drive of this PC's own, and elsewhere once a worker, sent
// the first time the drag comes over it, has found its server answering. Its drop target, asked for on the window
// thread, would hold the window for a server that stopped answering (4.1).
bool App::mayDropOn(const std::wstring& dir) {
    dragOn_ = true;
    if (onLocalDrive(dir) || std::ranges::find(reached_, dir) != reached_.end()) return true;
    if (std::ranges::find(reachChecks_, dir) == reachChecks_.end()) {
        reachChecks_.push_back(dir);
        inBackground([wnd = wnd_, dir] {
            bool answers = GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES;
            post(wnd, WM_APP_REACHED, answers, std::make_unique<std::wstring>(dir));
        });
    }
    return false;
}

void App::onReached(const std::wstring& dir, bool answers) {
    std::erase(reachChecks_, dir);
    // One that comes between drags is too old for the next, which asks again.
    if (answers && dragOn_ && std::ranges::find(reached_, dir) == reached_.end()) reached_.push_back(dir);
}

void App::dragEnded() {
    dragOn_ = false;
    reached_.clear();
}

// The tree's why a node refuses a drop goes once the drag is over a node that takes it, the list or a tab, while the
// status bar still says it (5.5). A drag released over that node keeps it: then it says why nothing was dropped.
void App::treeWhyGone() {
    if (treeWhy_ && message() == treeWhy_) setMessage(L"");
    treeWhy_ = nullptr;
}

// Every tab is as wide as the others: 150 (96-DPI units), all narrower when that many don't fit, down to 80, and
// then the bar scrolls. The tabs sit side by side after 2 pixels of margin. Each name is cut to fit inside the tab's
// padding (6 a side), so no tab grows past the minimum width set here. The current tab's name starts with a bullet,
// as Windows' menus mark the chosen option: Windows draws that tab white and taller, which alone is easy to miss.
void App::showTabs() {
    dropTab_ = -1;   // the tabs are shown again, with the current one marked
    RECT bar{};
    GetClientRect(tabBar_, &bar);
    int share = (int(bar.right) - 2) / std::max(int(tabs_.size()), 1);
    int width = std::clamp(share, scale(80, dpi_), scale(150, dpi_));
    std::vector<std::wstring> texts;
    HDC dc = GetDC(tabBar_);
    HGDIOBJ old = SelectObject(dc, font_.get());
    for (size_t i = 0; i < tabs_.size(); ++i) {
        int room = width - scale(12, dpi_);
        std::wstring text = fitText(dc, (int(i) == active_ ? L"• " : L"") + displayName(tabs_[i].path), room);
        // An & is taken for the mark of a key and not drawn (paintTabs draws as the control did): doubled, it shows
        // as one.
        for (size_t at = 0; (at = text.find(L'&', at)) != text.npos; at += 2) text.insert(at, 1, L'&');
        texts.push_back(std::move(text));
    }
    SelectObject(dc, old);
    ReleaseDC(tabBar_, dc);
    auto set = [&](size_t i, bool insert) {
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = texts[i].data();
        if (insert) TabCtrl_InsertItem(tabBar_, int(i), &item);
        else TabCtrl_SetItem(tabBar_, int(i), &item);
    };
    if (width == tabWidth_ && texts.size() == tabTexts_.size()) {
        // The same tabs at the same width (a tab switch, a folder that loaded): only the names that changed, the two
        // the bullet moves between, are set, and the bar draws just those. Built anew at each step of the wheel, the
        // bar jumped the current tab to its far left and drew every tab again, and a fast wheel blurred them all.
        for (size_t i = 0; i < texts.size(); ++i)
            if (texts[i] != tabTexts_[i]) set(i, false);
    } else {
        // Not drawn while the tabs go in: the bar draws itself after each one, and a few hundred held the window for
        // seconds.
        SendMessageW(tabBar_, WM_SETREDRAW, FALSE, 0);
        TabCtrl_DeleteAllItems(tabBar_);
        TabCtrl_SetMinTabWidth(tabBar_, width);
        for (size_t i = 0; i < texts.size(); ++i) set(i, true);
        SendMessageW(tabBar_, WM_SETREDRAW, TRUE, 0);
        RedrawWindow(tabBar_, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);
    }
    tabTexts_ = std::move(texts);
    tabWidth_ = width;
    // The arrows the bar shows when the tabs don't fit are its own control, which Windows draws: opaque, as "+".
    if (HWND arrows = FindWindowExW(tabBar_, nullptr, UPDOWN_CLASSW, nullptr)) SetWindowSubclass(arrows, opaqueProc, 1, 0);
    // Chosen with the bar drawn: it then scrolls no further than the current tab needs to show whole.
    if (TabCtrl_GetCurSel(tabBar_) != active_) TabCtrl_SetCurSel(tabBar_, active_);
}

// The tab's folder as a shortcut in Bookmarks, shown in the tree at once (5.6).
void App::bookmarkTab(int index) {
    // On a worker: the tab's folder, and so writing the shortcut for it, may wait on a server that is off, as
    // saveTabs does. The reply shows the tree and the message.
    inBackground([wnd = wnd_, dir = tree_.bookmarks(), folder = tabs_[size_t(index)].path, hold = holdProcess()] {
        PostMessageW(wnd, WM_APP_BOOKMARKED, bookmarkFolder(dir, folder), kFromWorker);
    });
}

// ---------------------------------------------------------------- saved tabs (Bookmarks\Tabs)

std::vector<std::wstring> App::tabFolders() const {
    std::vector<std::wstring> folders;
    for (const Tab& t : tabs_) folders.push_back(t.path);
    return folders;
}

// Both work on a worker thread: a tab's folder may be on a server that is off, and so may Bookmarks. A save goes on
// to its end when the window closes meanwhile (holdProcess): cut short, it would leave the set saved before. Its
// servers are asked first, as the close asks them: a save stuck on one would hold the close's own save, which waits
// for this one (4.1, 5.7).
void App::saveTabs() {
    inBackground([wnd = wnd_, dir = joinPath(tree_.bookmarks(), L"Tabs"), folders = tabFolders(),
                  hold = holdProcess()] {
        PostMessageW(wnd, WM_APP_TABS_SAVED, saveFolderShortcuts(dir, folders, true), kFromWorker);
    });
}

void App::openSavedTabs() {
    inBackground([wnd = wnd_, dir = joinPath(tree_.bookmarks(), L"Tabs")] {
        post(wnd, WM_APP_TABS_READ, 0, std::make_unique<std::vector<std::wstring>>(savedFolders(dir)));
    });
}

// After the open tabs, each folder that isn't open yet; the first of them is shown.
void App::addSavedTabs(const std::vector<std::wstring>& folders) {
    int first = int(tabs_.size());
    for (const std::wstring& f : folders)
        if (std::none_of(tabs_.begin(), tabs_.end(), [&](const Tab& t) { return samePath(t.path, f); }))
            tabs_.push_back(makeTab(f));
    if (first < int(tabs_.size())) {
        // The reply moves the list on, not the user: what was typed in a rename box is not given to the file (4.2).
        list_.dropRename();
        switchTab(first);
    } else {
        setMessage(folders.empty() ? L"No saved tabs in Bookmarks\\Tabs" : L"The saved tabs are open already");
    }
}

// ---------------------------------------------------------------- file commands

bool App::refused(const std::wstring& path, const std::vector<Item>& items) {
    bool lost = losesNameEnd(path) ||
                std::any_of(items.begin(), items.end(), [](const Item& it) { return losesNameEnd(it.name); });
    if (lost) {
        warn(L"Windows can't take a name that ends in a period or a blank");
        return true;
    }
    std::wstring device;
    auto check = [&](const std::wstring& p) {
        for (const std::wstring& name : deviceLikeNames(p))
            if (device.empty() && takenForDevice(name)) device = name;
    };
    check(path);
    for (size_t i = 0; device.empty() && i < items.size(); ++i) check(items[i].name);
    if (!device.empty()) warn(L"Windows can't take \"" + device + L"\", a device's name");
    return !device.empty();
}

// A command on a folder's items asks the shell about the folder on this thread: in a network folder whose server
// stopped answering after it was read, the shell would wait for Windows' timeout (20 s and more), and the window with
// it. So its server is asked first, on a worker, 1 s at most (4.1). Nothing is asked on a drive of this PC's own.
bool App::reaches(const std::wstring& dir) {
    if (std::vector<std::wstring> late = unanswered({dir}, 1000); !late.empty()) {
        warn(L"Can't reach " + late[0]);
        return false;
    }
    return true;
}

void App::deleteSelection(bool permanently) {
    std::vector<int> rows = list_.selection();
    if (rows.empty() || list_.dir().empty()) return;
    // Afterwards, select the item that followed the deleted ones.
    int next = rowAfterDeleting(rows, list_.count());
    ViewState v = next >= 0 ? ViewState::selecting(list_.at(next).name) : ViewState{};
    v.top = list_.topRow();
    std::vector<Item> items = list_.selectedItems();
    std::wstring dir = list_.dir();
    if (refused(dir, items)) return;   // nothing deleted, and the selection stays
    // Windows recycles on a worker, so the window stays responsive for a big delete (4.7) and the hang watch stays
    // quiet. The selection is cleared now, keeping the focus on the item that will follow the deleted ones: a second
    // Delete meanwhile acts on nothing (4.6). The reply selects that item once the folder is read again. Closing the
    // window doesn't stop it (4.9, holdProcess).
    list_.select({}, v.focus);
    inBackground([wnd = wnd_, dir, items, permanently, visit = list_.visit(), v = std::move(v),
                  hold = holdProcess()]() mutable {
        bool ok = deleteItems(wnd, dir, items, permanently);
        post(wnd, WM_APP_DELETED, ok, std::make_unique<Deleted>(Deleted{visit, std::move(v)}));
    });
}

// Delete on a tree node's menu, done as the list's: on a worker. Windows' own menu command would recycle a big folder
// on the window's thread, which then answers nothing until it is done (4.7). Its folder's nodes are read again after.
void App::deleteNode(const std::wstring& path, bool permanently) {
    std::wstring dir = parentPath(path);
    if (dir.empty()) return;   // a drive or a share: nothing Windows deletes
    Item item;
    item.name = leafName(path);
    inBackground([wnd = wnd_, dir, item, permanently, hold = holdProcess()] {
        bool ok = deleteItems(wnd, dir, {item}, permanently);
        post(wnd, WM_APP_DELETED, ok, std::make_unique<Deleted>(Deleted{0, {}, dir}));
    });
}

// A big delete takes minutes (4.7): once the list has left the folder, even to come back, the selection and scroll are
// that visit's own (the folder's watch sees a change).
void App::onDeleted(UINT visit, ViewState view) {
    if (visit == list_.visit()) refresh(std::move(view));
}

void App::newFolder() {
    const std::wstring& dir = list_.dir();   // the folder shown (none for This PC or an unavailable folder)
    if (dir.empty() || refused(dir)) return;
    // On a worker: a share that stopped answering after its folder was read holds the call for Windows' timeout (4.1).
    // The reply selects the folder and opens its name box.
    inBackground([wnd = wnd_, dir, visit = list_.visit()] {
        std::wstring name = L"New folder";
        DWORD error = 0;
        for (int i = 2; !CreateDirectoryW(joinPath(dir, name).c_str(), nullptr); ++i) {
            if (DWORD e = GetLastError(); e != ERROR_ALREADY_EXISTS || i > 999) {
                error = e;
                break;
            }
            name = L"New folder (" + std::to_wstring(i) + L")";
        }
        post(wnd, WM_APP_NEWFOLDER, error, std::make_unique<FolderMade>(FolderMade{visit, std::move(name)}));
    });
}

// Ctrl+Shift+C (5.4): the selection's full paths as text, quoted and one per line as Explorer's Copy as path puts
// them; with nothing selected, the folder's own (none for This PC or a folder that isn't available).
void App::copyPaths() {
    std::vector<std::wstring> paths;
    for (int row : list_.selection()) paths.push_back(list_.pathAt(row));
    if (paths.empty() && !list_.dir().empty()) paths.push_back(list_.dir());
    if (paths.empty()) return;
    std::wstring text;
    for (const std::wstring& p : paths) text += (text.empty() ? L"\"" : L"\r\n\"") + p + L"\"";
    if (copyText(wnd_, text)) setMessage(std::to_wstring(paths.size()) + L" path(s) copied");
    else warn(L"Can't put the paths on the clipboard");
}

// Ctrl+` (5.3): a terminal in the folder shown. Finding the program reads the PATH, so it is found and started on a
// worker, as a typed command is (4.1).
void App::openTerminal() {
    std::wstring dir = terminalFolder();
    if (refused(dir)) return;   // it would open in another folder (5.4)
    inBackground([wnd = wnd_, dir, hold = holdProcess()] {   // a close doesn't stop it (4.9)
        std::optional<Terminal> t = terminalProgram();
        PostMessageW(wnd, WM_APP_TERMINAL, t && startTerminal(wnd, *t, dir), kFromWorker);
    });
}

std::wstring App::terminalFolder() const {
    // While a tab switch reads the tab's folder the list shows none: that folder, which was there when last read.
    const Tab& t = tabs_[size_t(active_)];
    if (list_.dir().empty() && !t.path.empty() && !t.unavailable) return t.path;
    return list_.dir().empty() ? knownFolder(FOLDERID_Profile) : list_.dir();   // This PC, or a folder not available
}

// ---------------------------------------------------------------- status and settings

void App::showStatus() {
    std::vector<int> rows = list_.selection();
    uint64_t bytes = 0;
    int files = 0;
    for (int row : rows) {
        if (list_.at(row).isDir()) continue;
        bytes += list_.at(row).size;
        ++files;
    }
    std::wstring s = std::to_wstring(list_.count()) + (list_.count() == 1 ? L" item" : L" items");
    if (list_.count() != list_.total()) s += L" (of " + std::to_wstring(list_.total()) + L")";
    if (!rows.empty()) {
        s += L"     " + std::to_wstring(rows.size()) + L" selected";
        if (files) s += L"  " + byteSize(bytes);
    }
    SendMessageW(status_, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(s.c_str()));
}

void App::warn(const std::wstring& text) {
    setMessage(text);
    ++beeps_;
    if (!selfTest_) MessageBeep(MB_ICONWARNING);   // self-tests trigger errors on purpose; keep them quiet
}

void App::setMessage(const std::wstring& text) {
    said_ = text;
    SendMessageW(status_, SB_SETTEXTW, 1, reinterpret_cast<LPARAM>(said_.c_str()));
    loadMessageShown_ = false;
}

void App::showLoadMessage(const std::wstring& text) {
    loadMessage_ = text;
    SendMessageW(status_, SB_SETTEXTW, 1, reinterpret_cast<LPARAM>(loadMessage_.c_str()));
    loadMessageShown_ = true;
}

// What the status bar says, as kept here: the bar gives a text's length in 16 bits, and a longer text (a long typed
// line, a notes value) would not fit what that length said.
std::wstring App::message() const { return loadMessageShown_ ? loadMessage_ : said_; }

// Open in new window (5.8): the folder in another Qoqdir, a title bar down and right of this window and the same size,
// maximized if this one is. The place goes in its STARTUPINFO, where create there makes the window instead of at the
// saved place (startAsk).
App::NewWindow App::newWindow(const std::wstring& dir) const {
    NewWindow w;
    w.exe = exePath();
    w.commandLine = L"\"" + w.exe + L"\" " + tabArgument(dir);
    Placement p = placementOf(wnd_);
    RECT from = p.normal;
    w.maximized = IsZoomed(wnd_) != 0;
    if (!w.maximized) GetWindowRect(wnd_, &from);
    w.place = cascade(from, p.monitor.rcWork, GetSystemMetricsForDpi(SM_CYCAPTION, dpi_) + frameHeight());   // a title bar
    return w;
}

void App::openInNewWindow(const std::wstring& dir) {
    // On a worker thread: the exe may live on a server, which can be slow to answer. A close meanwhile doesn't stop it
    // (holdProcess, 4.9).
    inBackground([wnd = wnd_, w = newWindow(dir), hold = holdProcess()]() mutable {
        STARTUPINFOW si{};
        si.cb = sizeof si;
        si.dwFlags = STARTF_USEPOSITION | STARTF_USESIZE | STARTF_USESHOWWINDOW;
        si.dwX = DWORD(w.place.left);
        si.dwY = DWORD(w.place.top);
        si.dwXSize = DWORD(w.place.right - w.place.left);
        si.dwYSize = DWORD(w.place.bottom - w.place.top);
        si.wShowWindow = WORD(w.maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
        PROCESS_INFORMATION pi{};
        // The exe named apart: read from the command line, its path could be no longer than MAX_PATH.
        if (!CreateProcessW(w.exe.c_str(), w.commandLine.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si,
                            &pi)) {
            PostMessageW(wnd, WM_APP_NEWWINDOW, GetLastError(), kFromWorker);
            return;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    });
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

void App::loadSettings(const CommandLine& cmd, const StartAsk& ask, bool quiet) {
    treeWidth_ = iniNumber(L"TreeWidth", 220);
    notesShown_ = iniNumber(L"NotesShown", 1) != 0;
    notesHeight_ = iniNumber(L"NotesHeight", 190);
    askNotes_ = iniNumber(L"AskNotes", 1) != 0;
    showTree(iniNumber(L"TreeShown", 1) != 0);
    list_.setShowHidden(iniNumber(L"ShowHidden", 0) != 0);
    int sortCol = iniNumber(L"SortColumn", 0);   // out of range falls back to Name, the default (5.11)
    list_.setSort(SortKey(sortCol >= 0 && sortCol <= 3 ? sortCol : 0), iniNumber(L"SortAscending", 1) != 0);
    const int defaults[] = {320, 150, 170, 90};
    std::vector<int> widths;
    for (int i = 0; i < 4; ++i) {
        // Below zero or wider than any screen, a width is a damaged file's (5.11): the list would take -1 as an
        // order to fit the column to its text, and has none yet.
        int width = iniNumber(L"Column" + std::to_wstring(i), defaults[i]);
        widths.push_back(scale(width >= 0 && width <= 10000 ? width : defaults[i], dpi_));
    }
    list_.setColumnWidths(widths);

    // Tabs are not remembered: the command line's folders, or Home (5.10).
    for (const auto& folder : cmd.folders) tabs_.push_back(makeTab(folder));
    if (auto found = iniValues_.find(L"home"); found != iniValues_.end()) chosenHome_ = normalizePath(found->second);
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
        std::wstring text = std::to_wstring(value);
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
        number(L"Column" + std::to_wstring(i), unscale(widths[i], dpi_));
}

bool App::takeNotes() {
    notesFile_ = CreateFileW(notesPath_.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0,
                             nullptr);
    return notesFile_ != INVALID_HANDLE_VALUE;
}

// Whether the notes' file holds text the box gives back as it got it: UTF-8, with no NUL. Another editor may have
// saved it as UTF-16 or in a code page: read as UTF-8 and written back, that text would be lost.
static bool keepsText(const std::string& bytes) {
    return bytes.find('\0') == std::string::npos &&
           (bytes.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), int(bytes.size()), nullptr, 0));
}

// The notes are read from their file, and are this window's to write when no other window has the file and it holds
// text that can be kept: else the file is let go, for another window, or for the editor that will save it as UTF-8,
// and the box only shows them. So it is too when the file opens but can't be read (another program locked it, a stick
// failed): the box would not hold what the file does, and a save would write over it. `tell` says in the status bar why
// they can only be read. Whether they are this window's now.
bool App::followNotes(bool tell) {
    bool had = notesFile_ != INVALID_HANDLE_VALUE;
    if (!had) takeNotes();
    bool read = readNotes(), utf8 = keepsText(notesRead_), kept = utf8 && notesKept_;
    if (!(read && kept) && notesFile_ != INVALID_HANDLE_VALUE)
        CloseHandle(std::exchange(notesFile_, INVALID_HANDLE_VALUE));
    bool mine = notesFile_ != INVALID_HANDLE_VALUE;
    SendMessageW(notes_, EM_SETREADONLY, !mine, 0);
    if (mine && !had) setMessage(L"The notes are this window's to write now");
    else if (!mine && tell)
        setMessage(!read  ? L"The notes' file can't be read: here they can't be changed"
                   : kept ? L"These notes are another Qoqdir window's: here they can only be read"
                   : utf8 ? L"The notes' file has characters the notes can't keep: here it can only be read"
                          : L"The notes' file is not UTF-8 text: here it can only be read");
    return mine;
}

// The notes' text from their file (UTF-8): at the start, and in a window that only shows another window's notes,
// each time it comes to the front. A file that can't be read, or reads the same as the last time, changes nothing:
// the place read to stays. Whether it could be read.
bool App::readNotes() {
    HANDLE file = notesFile_;
    if (file == INVALID_HANDLE_VALUE)
        file = CreateFileW(notesPath_.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                           nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD size = GetFileSize(file, nullptr), n = 0;
    std::string bytes(size == INVALID_FILE_SIZE ? 0 : size, '\0');
    bool read = size != INVALID_FILE_SIZE && ReadFile(file, bytes.data(), size, &n, nullptr);
    if (file != notesFile_) CloseHandle(file);
    bytes.resize(n);
    if (!read || bytes == notesRead_) return read;
    // Not a byte order mark, which some editors put in front: unseen, it would be the start of the first line.
    std::string_view utf8 = bytes;
    if (utf8.starts_with("\xEF\xBB\xBF")) utf8.remove_prefix(3);
    std::wstring text(size_t(MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), text.data(), int(text.size()));
    // A CR, an LF or both end a line, as the box takes them; but it drops CR CR LF, line ends and all (once a soft
    // line break). As LFs alone none goes.
    size_t kept = 0;
    for (size_t i = 0; i < text.size(); ++i)   // text[text.size()] is its terminating zero
        if (text[i] != L'\r' || text[i + 1] != L'\n') text[kept++] = text[i] == L'\r' ? L'\n' : text[i];
    text.resize(kept);
    // All the notes at once, a line end for each page break between two (5.12).
    std::wstring all = text;
    std::replace(all.begin(), all.end(), L'\f', L'\n');
    SetWindowTextW(notes_, all.c_str());
    // The box changes a few characters as it takes them: U+2028 into a line end, a bell or U+FFFD into a blank. Saved,
    // the change would be the file's, so unless it gives the text back (its line ends are CR LF) the file is only read.
    std::wstring back = windowText(notes_);
    std::erase(back, L'\r');
    notesKept_ = back == all;
    // Then the note shown before, or the last if there are fewer now; each kept as the box gives it back.
    std::wstring crLf;
    for (wchar_t c : text) {
        if (c == L'\n') crLf += L'\r';
        crLf += c;
    }
    notePages_.clear();
    for (std::wstring& note : splitNotes(crLf)) notePages_.emplace_back().text = std::move(note);
    if (notePages_.size() > size_t(kMaxNotes)) {   // the page breaks past the last are none the notes can keep
        notePages_.erase(notePages_.begin() + kMaxNotes, notePages_.end());
        notesKept_ = false;
    }
    notePage_ = std::min(notePage_, int(notePages_.size()) - 1);
    SetWindowTextW(notes_, notePages_[size_t(notePage_)].text.c_str());
    showNotesBar();
    SendMessageW(notes_, EM_SETMODIFY, FALSE, 0);
    notesRead_ = std::move(bytes);
    return true;
}

std::wstring App::notesText() const {
    std::vector<std::wstring> notes;
    for (const Note& note : notePages_) notes.push_back(note.text);
    notes[size_t(notePage_)] = windowText(notes_);
    return joinNotes(notes);
}

// Another note in the box (5.12). One past the last is a new one, empty, up to kMaxNotes: a window that only reads the
// notes makes none, and the status bar says why. None chosen (-1), the note stays. The note left goes if it is empty, as
// others are there then; what that or the typing in it changed is saved at once.
void App::showNote(int note) {
    if (note == int(notePages_.size()) && notesFile_ == INVALID_HANDLE_VALUE) {
        if (!followNotes(true)) return showNotesBar();
        note = int(notePages_.size());   // as read again when they were taken
    }
    // A new one while the last is empty is that one: no empty note is made, nor written (a held Ctrl+PgDn there).
    if (note == int(notePages_.size()) &&
        (note - 1 == notePage_ ? GetWindowTextLengthW(notes_) == 0 : notePages_.back().text.empty()))
        --note;
    if (note < 0 || note > int(notePages_.size()) || note == kMaxNotes || note == notePage_) return showNotesBar();
    bool changed = SendMessageW(notes_, EM_GETMODIFY, 0, 0) != 0;
    Note& left = notePages_[size_t(notePage_)];
    left.text = windowText(notes_);
    SendMessageW(notes_, EM_GETSEL, reinterpret_cast<WPARAM>(&left.from), reinterpret_cast<LPARAM>(&left.to));
    left.top = SendMessageW(notes_, EM_GETFIRSTVISIBLELINE, 0, 0);
    if (note == int(notePages_.size())) notePages_.emplace_back();   // `left` goes with a vector that grows
    if (notesFile_ != INVALID_HANDLE_VALUE && notePages_[size_t(notePage_)].text.empty()) {
        notePages_.erase(notePages_.begin() + notePage_);
        note -= note > notePage_ ? 1 : 0;
        changed = true;
    }
    notePage_ = note;
    const Note& shown = notePages_[size_t(note)];   // with its caret and view where they were
    SetWindowTextW(notes_, shown.text.c_str());
    SendMessageW(notes_, EM_SETSEL, shown.from, shown.to);
    SendMessageW(notes_, EM_LINESCROLL, 0, shown.top - SendMessageW(notes_, EM_GETFIRSTVISIBLELINE, 0, 0));
    SendMessageW(notes_, EM_SETMODIFY, changed, 0);
    // Saved unless nothing changed; only where they are this window's to write: in another, saveNotes would end the
    // read that the window coming to the front asked for, two and a half seconds on (its timer).
    if (notesFile_ != INVALID_HANDLE_VALUE) saveNotes();
    showNotesBar();
}

// Each note's tab is named by its first line, cut to 100 pixels, or numbered while it has none; "+" is last. Only a
// name that changed is set, so the tabs stand still (5.12). A strip of another length is built anew, and not drawn
// meanwhile: it laid itself out again at each tab put in, and a file of 1000 notes held the window for 8 seconds.
void App::showNotesBar() {
    int count = int(notePages_.size());
    bool anew = TabCtrl_GetItemCount(notesBar_) != count + 1;
    if (anew) {
        SendMessageW(notesBar_, WM_SETREDRAW, FALSE, 0);
        TabCtrl_DeleteAllItems(notesBar_);
    }
    std::wstring shown = windowText(notes_);
    HDC dc = GetDC(notesBar_);
    HGDIOBJ old = SelectObject(dc, font_.get());
    for (int i = 0; i <= count; ++i) {
        std::wstring name = i == count ? L"+" : noteName(i == notePage_ ? shown : notePages_[size_t(i)].text);
        if (name.empty()) name = std::to_wstring(i + 1);
        name = fitText(dc, name, scale(100, dpi_));
        for (size_t at = 0; (at = name.find(L'&', at)) != name.npos; at += 2) name.insert(at, 1, L'&');   // one shows
        wchar_t was[64] = {};
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = was;
        item.cchTextMax = 64;
        if (!anew && TabCtrl_GetItem(notesBar_, i, &item) && name == was) continue;
        item.pszText = name.data();
        if (anew) TabCtrl_InsertItem(notesBar_, i, &item);
        else TabCtrl_SetItem(notesBar_, i, &item);
    }
    SelectObject(dc, old);
    ReleaseDC(notesBar_, dc);
    if (anew) {
        SendMessageW(notesBar_, WM_SETREDRAW, TRUE, 0);
        RedrawWindow(notesBar_, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);   // its arrows too
    }
    TabCtrl_SetCurSel(notesBar_, notePage_);
}

// Ctrl+Enter in the notes (5.12): the line the caret is in goes into the address bar and on from there, as if typed.
void App::openNoteLine() {
    std::wstring text = windowText(notes_);
    std::erase(text, L'\n');   // a line then ends in one character, as the box itself counts them
    DWORD caret = 0;
    SendMessageW(notes_, EM_GETSEL, reinterpret_cast<WPARAM>(&caret), 0);
    size_t at = std::min<size_t>(caret, text.size());
    size_t start = at ? text.rfind(L'\r', at - 1) + 1 : 0;   // after the line end before the caret (none: 0)
    std::wstring line = text.substr(start, text.find(L'\r', at) - start);
    if (line.find_first_not_of(L" \t\"") == std::wstring::npos) return;   // a line of blanks and quotes goes nowhere
    // A line of the block that sets the variables is nothing to go to or to run: there the status bar says how the
    // block stands. It may be in any note.
    bool wrong = false;
    if (std::optional<std::wstring> stands = setsLine(notesText(), line, wrong))
        return wrong ? warn(*stands) : setMessage(*stands);
    SetWindowTextW(address_, line.c_str());
    goToTyped(true);
}

// Sort A to Z or Z to A on the notes' menu (5.12): the lines the selection touches, or all, as Excel sorts a column. One
// step that Ctrl+Z takes back, and the lines are left selected.
void App::sortNotes(bool descending) {
    std::wstring text = windowText(notes_);
    std::erase(text, L'\n');   // a line then ends in one character, as the box itself counts them
    DWORD from = 0, to = 0;
    SendMessageW(notes_, EM_GETSEL, reinterpret_cast<WPARAM>(&from), reinterpret_cast<LPARAM>(&to));
    SortedLines s = sortLines(text, from, to, descending, excelLanguage());
    SendMessageW(notes_, EM_SETSEL, s.from, s.to);
    if (text.compare(s.from, s.to - s.from, s.text)) SendMessageW(notes_, EM_REPLACESEL, TRUE, LPARAM(s.text.c_str()));
    SendMessageW(notes_, EM_SETSEL, s.from, s.from + s.text.size());
}

// A line of the notes is about to run a command or open a file. The user didn't type it just now: any program can
// write the notes' file, and text comes into them by drag and by paste. So it is shown, whole, and goes on only on a
// yes: Enter says yes, Esc no. "Don't ask again" ends the asking (AskNotes in qoqdir.ini, 5.11). Whether to go on:
// the status bar says when not. With `whole`, a variable makes the line work on all of that drive, share or home
// folder: asked whatever the setting, and there Enter says no.
bool App::mayRun(bool file, const std::wstring& what, const std::wstring& whole) {
    // Only what the question shows whole, and as it is: not over 500 characters, and none that does not show. Also
    // when it doesn't ask: the notes show the line too, and what they show must be what runs.
    if (what.size() > 500 || hasUnseen(what)) {
        warn(what.size() > 500 ? L"Too long to run from the notes"
                               : L"A character in it does not show: not run from the notes");
        return false;
    }
    if (!askNotes_ && whole.empty()) return true;
    std::wstring question = !whole.empty() ? L"This line works on all of " + whole + L". Run it?"
                            : file         ? L"Open this file from the notes?"
                                           : L"Run this line from the notes?";
    int answer = 0;
    if (answers_) {
        answer = answers_(question + L"\n" + what);
    } else {
        std::wstring rows = inRows(what, 80);   // a long path would run off the box's edge
        TASKDIALOG_BUTTON yes{IDOK, file ? L"Open" : L"Run"};
        TASKDIALOGCONFIG ask{};
        ask.cbSize = sizeof ask;
        ask.hwndParent = wnd_;
        ask.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
        ask.dwCommonButtons = TDCBF_CANCEL_BUTTON;
        ask.pszWindowTitle = kAppName;
        ask.pszMainIcon = TD_WARNING_ICON;
        ask.pszMainInstruction = question.c_str();
        ask.pszContent = rows.c_str();
        ask.pButtons = &yes;
        ask.cButtons = 1;
        ask.nDefaultButton = whole.empty() ? IDOK : IDCANCEL;
        if (whole.empty()) ask.pszVerificationText = L"Don't ask again";
        int button = 0;
        BOOL never = FALSE;
        ignoringHeldEnter([&] { return TaskDialogIndirect(&ask, &button, nullptr, &never); });
        answer = button != IDOK ? 0 : never ? 2 : 1;
    }
    if (answer == 2) {   // kept at once, as only this window knows of it (saveSettings)
        askNotes_ = false;
        if (!selfTest_) WritePrivateProfileStringW(L"Window", L"AskNotes", L"0", ini_.c_str());
    }
    if (!answer) setMessage(file ? L"Not opened" : L"Not run");
    return answer != 0;
}

// Two seconds after the last change (kNotesTimer), and when the window goes (5.12).
void App::saveNotes() {
    KillTimer(wnd_, kNotesTimer);
    if (notesFile_ == INVALID_HANDLE_VALUE || !SendMessageW(notes_, EM_GETMODIFY, 0, 0)) return;   // not ours, or as saved
    std::string bytes = toUtf8(notesText());
    auto write = [&] {
        DWORD n = 0;
        SetFilePointer(notesFile_, 0, nullptr, FILE_BEGIN);
        return WriteFile(notesFile_, bytes.data(), DWORD(bytes.size()), &n, nullptr) && SetEndOfFile(notesFile_);
    };
    bool saved = write();
    // A file that can't be written any more (its share or stick went and came back) is opened afresh, once.
    if (HANDLE dead = notesFile_; !saved) {
        saved = takeNotes() && write();
        if (notesFile_ == INVALID_HANDLE_VALUE) notesFile_ = dead;   // not to be had: the old one stays this window's
        else CloseHandle(dead);
    }
    if (saved) {
        SendMessageW(notes_, EM_SETMODIFY, FALSE, 0);
        lossTold_ = false;
    } else {
        warn(L"Can't save the notes");
    }
    showNotesBar();   // a note's name follows its first line once the typing rests, not at each key (5.12)
}
