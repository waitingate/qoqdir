// The main window (app.h): its controls, its messages and keys, and the moves from folder to folder as the loads come
// back. Its other jobs have files of their own (parts.h).
#include "parts.h"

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

bool highContrastOn() {
    HIGHCONTRASTW hc{sizeof hc, 0, nullptr};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON);
}

void focusEdit(HWND edit) {
    SetFocus(edit);
    SendMessageW(edit, EM_SETSEL, 0, -1);
}

namespace {

// The numbers from WM_APP_CHANGED on are the folder watch's, a new one for each watch: a notice the old one sent before
// it went is told from the new one's, which it would otherwise look like.
constexpr UINT kWatchMessages = 16;
// A click on the picked items at the status bar's right end (5.13) carries this in lParam, as the tab bar's own
// messages carry kFromTabBar: another program's broadcast would open their menu.
constexpr LPARAM kFromStatusBar = 0x716F73;

constexpr size_t kMaxHistory = 100;

// The newest load, for the load threads: a replaced one stops reading (4.2). Global: a thread can outlive the window.
std::atomic<UINT> g_newestLoad{0};
std::atomic<UINT> g_keptLoad{0};   // a tab switch's load a move took over: it reads on all the same (App::kept_)
// Set once the window's thread has had Windows make its icon list (create), which a read waits for before it asks for
// icons: asked for while a worker had Windows make it, the tree got none. Kept for the process, as reads can outlive it.
HANDLE g_iconsMade = nullptr;

// The rest of GitHub's colours (5.2; kWindow and kContent are in parts.h, the tabs' in tabs.cpp).
constexpr COLORREF kHint = RGB(129, 139, 152);         // the empty filter box's funnel: there, but quiet (5.1)
// The list's, as GitHub's file list (5.2): its lines, Date, Type and Size, and the column header's background.
constexpr FileList::Colors kListColors{RGB(223, 228, 233), RGB(89, 99, 110), RGB(246, 248, 250)};
constexpr COLORREF kButtonHot = RGB(239, 242, 245);    // a button under the mouse, framed in kButtonFrame (5.1)
constexpr COLORREF kButtonFrame = RGB(209, 217, 224);  // and the whole of one pressed

bool is(const std::wstring& verb, const wchar_t* name) { return _wcsicmp(verb.c_str(), name) == 0; }
// The menu verbs that open an item, here or in a new tab (or window): Qoqdir opens folders itself.
bool isOpenVerb(const std::wstring& verb) { return is(verb, L"open") || is(verb, L"explore"); }
// opennewprocess is Explorer's "Open in new process": like a new window, so a background tab here, not an Explorer
// window (4.4).
bool isNewTabVerb(const std::wstring& verb) {
    return is(verb, L"opennewtab") || is(verb, L"opennewwindow") || is(verb, L"opennewprocess");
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

// The status bar's right end, "3 items picked" while there are some (5.13): clicked with either button, it shows their
// menu.
LRESULT CALLBACK statusProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    RECT end{};
    POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    if ((msg != WM_LBUTTONUP && msg != WM_RBUTTONUP) || SendMessageW(h, SB_GETPARTS, 0, 0) != 3 ||
        !SendMessageW(h, SB_GETRECT, 2, reinterpret_cast<LPARAM>(&end)) || !PtInRect(&end, pt))
        return DefSubclassProc(h, msg, wp, lp);
    SendMessageW(GetParent(h), WM_APP_PICKED, 0, kFromStatusBar);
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
    // The first tab's folder is read while the controls are made: the read with its file types took 90 ms, and making
    // the controls 100 ms, one after the other. showTab() takes this read over (open), as no message is handled before.
    if (auto found = iniValues_.find(L"home"); found != iniValues_.end()) chosenHome_ = normalizePath(found->second);
    auto [key, ascending] = savedSort();
    readAheadPath_ = cmd.folders.empty() ? home() : cmd.folders[0];
    g_iconsMade = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    readAhead_ = ++generation_;
    g_newestLoad = readAhead_;
    read(readAhead_, readAheadPath_, true, key, ascending);
    systemImageList();   // while the folder is read
    SetEvent(g_iconsMade);
    // Windows sets up its parsing of paths once in a process, the first time one is parsed: 40 ms, which the folder's
    // watch took on this thread just after the folder showed (onLoaded). Done here meanwhile, on a worker.
    inBackground([path = readAheadPath_] { pidlFromPath(path); });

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
    view_ = make(L"BUTTON", L"\uE8A9", BS_PUSHBUTTON, 0, ID_VIEW);   // a grid: a press shows icons (showIcons)
    more_ = make(L"BUTTON", L"\uE712", BS_PUSHBUTTON, 0, ID_MORE);   // "…"
    // Windows' tabs, drawn here (paintTabs), all one width (showTabs).
    tabBar_ = make(WC_TABCONTROLW, L"", TCS_FOCUSNEVER | WS_CLIPCHILDREN, 0, ID_TABS);
    plus_ = make(L"BUTTON", L"+", BS_PUSHBUTTON, 0, ID_PLUS);
    // The buttons flat, as a toolbar's: their icon on the window's gray (WM_CTLCOLORBTN), framed under the mouse (5.1).
    for (HWND b : {back_, forward_, up_, refresh_, home_, view_, more_, plus_}) setTheme(b, nullptr, L"Toolbar");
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
        notesBar_ = make(WC_TABCONTROLW, L"", TCS_FOCUSNEVER | WS_CLIPCHILDREN, 0, ID_NOTESBAR);
        SetWindowSubclass(notesBar_, tabPaintProc, 2, 1);   // its current tab joined to the notes' white
        notePage_ = std::max(iniNumber(L"NotesPage", 1), 1) - 1;
        followNotes(false);
        // Named here too: a file that was not read, or held nothing (the same as none read before), named no tab.
        notePage_ = std::min(notePage_, int(notePages_.size()) - 1);
        showNotesBar();
        SendMessageW(notes_, EM_SETEVENTMASK, 0, ENM_CHANGE);   // from now on: a change is the user's, to be saved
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
                                                      {home_, L"Home (Alt+Home)"}, {filter_, L"Filter (Ctrl+F)"},
                                                      {view_, L"Icons or details (Ctrl+Shift+3, Ctrl+Shift+6)"},
                                                      {more_, L"More"}};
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
    SetWindowSubclass(filter_, hintProc, 1, 0);
    SetWindowSubclass(list_.hwnd(), middleClickProc, 1, 0);
    SetWindowSubclass(tree_.hwnd(), middleClickProc, 1, 0);
    listDrop_ = newDropTarget(wnd_, [this](const POINT* pt, const auto& dragged) { return listDropTarget(pt, dragged); });
    // Dropping on a tab puts the files in that tab's folder.
    tabDrop_ = newDropTarget(wnd_, [this](const POINT* pt, const auto&) { return tabDropTarget(pt); });
    // And on a folder in the tree, in that folder. A node that refuses says why in the status bar (5.5).
    // dropBack walks all the paths dragged: worked out once for each node, not at every move of the mouse.
    treeDrop_ = newDropTarget(wnd_, [this, seen = std::optional<std::wstring>(), back = std::optional<DropBack>()](
                                        const POINT* pt, const auto& dragged) mutable -> std::optional<std::wstring> {
        std::optional<std::wstring> dir = tree_.dropTarget(pt);
        if (!pt) {   // the drag is over: the next one carries other paths, and asks the servers again
            seen.reset();
            back.reset();
            dragEnded();
        }
        if (dir != seen) {
            seen = dir;
            back = dir ? dropBack(*dir, dragged) : std::nullopt;
        }
        std::wstring over;
        if ((!dir || back) && pt && tree_.pathAt(*pt, &over)) {
            treeWhy_ = back == DropBack::source ? L"The files come from there"
                       : back                    ? L"A folder can't go into itself"
                                                 : L"Only a folder takes a drop";
            setMessage(treeWhy_);
        } else if (dir && !back) {
            treeWhyGone();   // over a node that takes the drop: the why of one before goes
        }
        // One on the network waits for its server to answer a worker (4.1).
        return dir && mayDropOn(*dir) ? dir : std::nullopt;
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
    // The Bookmarks watch and the address bar's suggestions held the first folder up by 70 ms: they wait till it is
    // shown, as a rule, or is slow to come.
    SetTimer(wnd_, kStartTimer, 150, nullptr);
    RegisterDragDrop(list_.hwnd(), listDrop_.get());
    RegisterDragDrop(tabBar_, tabDrop_.get());
    RegisterDragDrop(tree_.hwnd(), treeDrop_.get());
    RegisterDragDrop(address_, addressDrop_.get());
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
    for (HWND h : {back_, forward_, up_, refresh_, home_, view_, more_})
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(arrows.get()), TRUE);
    // Rows less tight than Windows makes them, for the new font: the list's, and the tree's from its own height (5.2).
    int air = scale(5, dpi_);
    list_.spaceRows(air);
    TreeView_SetItemHeight(tree_.hwnd(), -1);
    TreeView_SetItemHeight(tree_.hwnd(), TreeView_GetItemHeight(tree_.hwnd()) + air);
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
}

// Explorer's white and light gray, or a high-contrast theme's own colours: the theme's text could be white,
// unreadable on them.
void App::applyColors(bool highContrast) {
    static HBRUSH gray = nullptr;   // lives as long as the process; made here, not in the initializer, which needs a
    if (!gray) gray = CreateSolidBrush(kWindow);   // guard against two threads that links winpthreads in
    COLORREF color = highContrast ? GetSysColor(COLOR_WINDOW) : kContent;
    ListView_SetBkColor(list_.hwnd(), color);
    ListView_SetTextBkColor(list_.hwnd(), color);
    list_.setColors(highContrast ? FileList::Colors{GetSysColor(COLOR_GRAYTEXT)} : kListColors);
    TreeView_SetBkColor(tree_.hwnd(), color);
    SendMessageW(notes_, EM_SETBKGNDCOLOR, 0, LPARAM(color));
    SetClassLongPtrW(wnd_, GCLP_HBRBACKGROUND, LONG_PTR(highContrast ? GetSysColorBrush(COLOR_WINDOW) : gray));
    InvalidateRect(wnd_, nullptr, TRUE);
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
        // Before them a space half of one wide, however many tabs: the title bar to drag the window by.
        right = std::max(right - (IsRectEmpty(&buttons) ? scale(23, dpi_) : int(buttons.right - buttons.left) / 6), 0);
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
    int moreX = w - pad - btn, viewX = moreX - gap - btn, filterX = viewX - pad - filterW;   // "…" at the right end
    place(address_, x, y, filterX - pad - x, rowHeight_);
    place(filter_, filterX, y, filterW, rowHeight_);
    place(view_, viewX, y, btn, rowHeight_);
    place(more_, moreX, y, btn, rowHeight_);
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
    SetDCBrushColor(dc, list_.colors().line);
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

// Icons or details (5.4), with the button showing the other. A tab's kept scroll place is in rows or in pixels, as the
// view was: it goes, and the tab shows its focused item instead.
void App::showIcons(bool icons) {
    if (icons == list_.icons()) return;
    list_.showIcons(icons);
    for (Tab& t : tabs_) t.view.top = -1;
    SetWindowTextW(view_, icons ? L"\uE8FD" : L"\uE8A9");   // a list, or a grid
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
        std::wstring item = acknowledgeChange(wp, lp);
        if (msg == watch_.message()) onFolderChanged(item);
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
    case WM_NCMBUTTONUP:   // in the title bar right of the tabs, up to Windows' caption buttons, a new tab as "+" (5.1)
        if (RECT bar{}, window{}; wp == HTCAPTION && GetWindowRect(tabBar_, &bar) && GetWindowRect(wnd_, &window)) {
            bar.right = window.right;   // the caption buttons answer for themselves
            if (PtInRect(&bar, POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}) && middleOpens()) {
                PostMessageW(wnd_, WM_COMMAND, MAKEWPARAM(ID_PLUS, BN_CLICKED), 0);
                return 0;
            }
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
        RECT row{}, rc{};   // the tab row goes on behind "+" in the bar's colour (5.4)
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
        for (HWND h : {back_, forward_, up_, refresh_, home_, view_, more_, address_, filter_, tabBar_, plus_, tree_.hwnd(),
                       list_.hwnd(), notes_, status_})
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
        if (!lp && id == kRunNoteLine) {
            openNoteLine();
            return 0;
        }
        if (!lp && id == kNoteTitle) {
            editNoteTitle();
            return 0;
        }
        if (lp && HWND(lp) == titleBox_ && code == EN_KILLFOCUS) endNoteTitle(true, false);   // a click elsewhere
        if (code != BN_CLICKED) return 0;
        if (id == ID_MORE) {   // its menu under it, or over it where there is no room below
            TPMPARAMS button{sizeof button, {}};
            GetWindowRect(more_, &button.rcExclude);
            moreChoice(TrackPopupMenuEx(moreMenu().get(), TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_VERTICAL,
                                        button.rcExclude.right, button.rcExclude.bottom, wnd_, &button));
            return 0;
        }
        if (id == ID_BACK) goBack();
        if (id == ID_FORWARD) goForward();
        if (id == ID_UP) goUp();
        if (id == ID_REFRESH) refreshAll();
        if (id == ID_HOME) goHome();
        if (id == ID_VIEW) showIcons(!list_.icons());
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
            warn(c->ran == Ran::shell ? L"Not run: a shell gets only plain names from a code"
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
    case WM_APP_PICKED:   // "3 items picked" clicked (5.13): their menu
        if (lp == kFromStatusBar) {   // not another program's broadcast of the number (4.10)
            POINT at{};
            GetCursorPos(&at);
            pickedMenu(at);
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
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(wnd_, msg, wp, lp);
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

// About the folder it watches, or the one that is in, which it watches too for that folder going (4.5). One about an
// item in the folder waits for a read to show that change (onLoaded).
void App::onFolderChanged(const std::wstring& item) {
    if (watch_.dir() && !item.empty() && samePath(parentPath(item), *watch_.dir())) {
        noticedAt_ = GetTickCount64();
        staleReads_ = 0;
    }
    queueRefresh(watch_.dir(), true);
}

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
    } else if (id == kCatchUpTimer) {   // a change told of that no read has shown yet (onLoaded)
        KillTimer(wnd_, kCatchUpTimer);
        if (noticedAt_) queueRefresh(watch_.dir(), true);
    } else if (id == kTreeTimer) {   // more of a big folder's subfolders (the tree sets it)
        tree_.fillMore();
    } else if (id == kStatusTimer) {
        KillTimer(wnd_, kStatusTimer);
        showStatus();
    } else if (id == kLoadingTimer) {
        KillTimer(wnd_, kLoadingTimer);
        if (loading()) showLoadMessage(L"Loading…");   // say "Loading..." only if it is slow
    } else if (id == kStartTimer) {   // what waited for the first folder to show (create)
        KillTimer(wnd_, kStartTimer);
        bookmarksWatch_ = FolderWatch(wnd_, WM_APP_BOOKMARKS, tree_.bookmarks());
        SHAutoComplete(address_, SHACF_FILESYS_DIRS);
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
        case LVN_MARQUEEBEGIN:   // a box drawn from a row past its name picks whole rows (filelist.cpp, listProc)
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
    for (HWND b : {back_, forward_, up_, refresh_, home_, view_, more_, plus_}) {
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
                showMenu(wnd_, backgroundMenu(wnd_, dir).get(), pt, dir, [&](const std::wstring& verb) {
                    if (backgroundVerb(verb, dir)) return true;
                    if (list_.shows(dir)) ranCommand();
                    return false;
                }, own);
            }
            return;
        }
        std::vector<Item> items = list_.selectedItems();
        if (refused(m.dir, items) || !reaches(m.dir)) return;
        showMenu(wnd_, itemMenu(wnd_, m.dir, items).get(), pt, m.dir, [&](const std::wstring& verb) {
            if (itemVerb(verb, m)) return true;
            if (list_.shows(m.dir) && !isOpenVerb(verb)) ranCommand();   // a document opened makes a lock file
            return false;
        }, itemOwnItems(m, items));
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
        showMenu(wnd_, itemMenu(wnd_, path).get(), pt, parentPath(path),
                 [&](const std::wstring& verb) { return nodeVerb(verb, path, shortcut); });
        tree_.refreshFolder(parentPath(path));   // what a verb Windows ran in place changed there (Create shortcut)
    }
}

// Windows shows its Open in new tab only in Explorer's own window: here a folder's menu, or a shortcut's, has Qoqdir's,
// which Ctrl+Enter is (5.7, 5.8).
std::vector<OwnItem> App::itemOwnItems(const MenuItems& m, const std::vector<Item>& items) {
    std::vector<OwnItem> own;
    if (m.opensHere) own.push_back({L"Open in new tab\tCtrl+Enter", true, [this, m] { itemVerb(L"opennewtab", m); }});
    own.push_back({L"Pick", true, [this, m, items] { pick(dataObject(wnd_, m.dir, items).get()); }});
    return own;
}

// Windows makes the item of Create shortcut, Send to's zip or New's file, and Explorer's own window selects it: here
// the one new item the folder's watch brings within 10 s is selected, unless the selection changed meanwhile (onLoaded,
// 5.8). A zip shows up as Windows begins to write it.
void App::ranCommand() { made_ = {list_.visit(), list_.selectedNames(), GetTickCount64() + 10000}; }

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
    if (is(verb, L"rename")) renameRow(row);
    else if (is(verb, L"delete")) deleteSelection(GetKeyState(VK_SHIFT) < 0);   // like the Delete key (4.6)
    else if (location) openTargetLocation(list_.pathAt(row));                   // a shortcut's Open file location
    else activate(inNewTab);
    return true;
}

// Windows' menus offer Rename for a drive, and for This PC, which can't be renamed here: the status bar says so (5.4).
void App::renameRow(int row) {
    if (list_.dir().empty()) setMessage(L"Drives can't be renamed here");   // This PC, which lists the drives
    else list_.rename(row);
}

// Windows' New > Folder makes the folder, then asks the window's folder view, which only Explorer has, to rename it:
// here it is Qoqdir's own New folder, which starts the rename as Ctrl+Shift+N does (5.8). Not when the folder shown
// changed while the menu was open.
bool App::backgroundVerb(const std::wstring& verb, const std::wstring& dir) {
    if (!is(verb, L"NewFolder")) return false;
    if (list_.shows(dir)) newFolder();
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
    if (ctrl && shift && k == 'T') { reopenTab(); return true; }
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
    if (ctrl && shift && (k == '3' || k == '6')) {   // Explorer's keys for medium icons and for details (5.4)
        showIcons(k == '3');
        setMessage(k == '3' ? L"Icons; Ctrl+Shift+6 shows details" : L"Details; Ctrl+Shift+3 shows icons");
        return true;
    }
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
        invokeVerb(wnd_, menu.get(), "properties", list_.dir());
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
    if (titleBox_ && focus == titleBox_ && (k == VK_RETURN || k == VK_ESCAPE)) {   // a note's title (5.12)
        endNoteTitle(k == VK_RETURN, true);
        return true;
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
            if (!rows.empty()) renameRow(chosen ? focused : rows[0]);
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
                setMessage(digits(items.size()) + (k == 'X' ? L" item(s) cut" : L" item(s) copied"));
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

// The "…" button's menu (5.1): what has no button of its own, for whoever doesn't know its key. Each line shows its key
// and does what the key does (onKey), with no code of its own; a part shown has a check by its line.
struct MoreLine {
    const wchar_t* text;   // none: a line between groups
    WPARAM key;
    bool ctrl, shift;
};
constexpr MoreLine kMore[] = {
    {L"New tab", 'T', true, false}, {L"Reopen closed tab", 'T', true, true}, {L"Save tabs", 'S', true, false},
    {L"Open saved tabs", 'O', true, false}, {}, {L"New folder", 'N', true, true}, {L"Copy as path", 'C', true, true},
    {L"Open a terminal here", VK_OEM_3, true, false}, {}, {L"Hidden files", 'H', true, false},
    {L"Folder tree", 'B', true, false}, {L"Notes", 'M', true, false}, {}, {L"Keyboard shortcuts", VK_F1, false, false}};

Menu App::moreMenu() {
    Menu menu(CreatePopupMenu());
    for (UINT i = 0; i < std::size(kMore); ++i) {
        const MoreLine& m = kMore[i];
        std::wstring key = m.key == VK_F1 ? L"F1" : m.key == VK_OEM_3 ? L"`" : std::wstring(1, wchar_t(m.key));
        bool on = (m.key == 'H' && list_.showHidden()) || (m.key == 'B' && treeShown_) || (m.key == 'M' && notesVisible());
        key = std::wstring(m.ctrl ? L"Ctrl+" : L"") + (m.shift ? L"Shift+" : L"") + key;
        AppendMenuW(menu.get(), !m.text ? MF_SEPARATOR : on ? MF_CHECKED : MF_STRING, i + 1,
                    m.text ? (m.text + (L"\t" + key)).c_str() : nullptr);
    }
    return menu;
}

void App::moreChoice(int cmd) {
    focusList();   // as after any button; the list's keys (New folder, Copy as path) work on it
    if (cmd >= 1 && cmd <= int(std::size(kMore)) && kMore[cmd - 1].text)
        onKey({WM_KEYDOWN, kMore[cmd - 1].key, list_.hwnd(), kMore[cmd - 1].ctrl, kMore[cmd - 1].shift, false});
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
    // The first tab's folder is being read since the window was made (create).
    UINT ahead = std::exchange(readAhead_, 0);
    bool readAhead = ahead && nav == Nav::Switch && samePath(path, readAheadPath_);
    UINT generation = readAhead ? ahead : ++generation_;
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
    if (!readAhead) read(generation, path, tabsOwn, list_.sortKey(), list_.sortAscending());
}

void App::read(UINT generation, const std::wstring& path, bool tabsOwn, SortKey key, bool ascending) {
    inBackground([wnd = wnd_, generation, path, tabsOwn, key, ascending] {
        auto replaced = [generation] { return g_newestLoad != generation && g_keptLoad != generation; };
        // This PC's drives ask Windows for their icons as they are listed: not before the window's thread has made
        // Windows' icon list, or that list is made here meanwhile and the tree gets none (create).
        if (path.empty()) WaitForSingleObject(g_iconsMade, INFINITE);
        auto result = std::make_unique<Listing>(tabsOwn ? listTabFolder(path, true, replaced)
                                                        : listFolder(path, true, replaced));
        if (!replaced()) {   // off the window's thread: the shell's type names and icons, and a big folder's sort
            WaitForSingleObject(g_iconsMade, INFINITE);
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
        if (made_.visit == list_.visit() && GetTickCount64() < made_.until && view.select == made_.selected) {
            std::vector<std::wstring> fresh = list_.newNames(listing, 2);   // a command of Windows' menu made one
            if (fresh.size() == 1) view = ViewState::selecting(fresh[0]);
            if (!fresh.empty()) made_ = {};
        }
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
    // A share can answer from Windows' cache for minutes after it told of a change in a folder (Samba's directory
    // leases). A read after such a notice that shows nothing new is done again after 2, 4, 8 and 16 s and then every
    // 30 s, till one shows a change or 10 minutes have passed: unless a read showed one in the 2 s before the notice,
    // which then came after the read that showed its change (4.5). Any other folder shown ends it.
    ULONGLONG tick = GetTickCount64();
    bool same = reload && list_.sameItems(listing);
    if (same && noticedAt_ > changedAt_ + 2000 && tick - noticedAt_ < 600000)
        SetTimer(wnd_, kCatchUpTimer, std::min(2000u << std::min(staleReads_++, 4), 30000u), nullptr);
    else
        noticedAt_ = 0;
    if (!same) changedAt_ = tick;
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
        // A shortcut that leads to a file: Windows opens it (never an unreachable one: that would hang, then fail). A
        // program's bookmark starts here, sooner (5.6).
        bool bookmark = !childToward(tree_.bookmarks(), p.origin.shortcut).empty();
        if (!bookmark || !startProgram(wnd_, p.origin.shortcut)) openFile(wnd_, p.origin.shortcut);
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
    std::wstring many = L"Open " + digits(opened) + L" files?";
    auto box = [&] { return MessageBoxW(wnd_, many.c_str(), kAppName, MB_OKCANCEL | MB_ICONQUESTION); };
    int asked = tab().id;   // a reply that comes while it asks (Ctrl+O's saved tabs) may show another tab
    if (opened > kManyAtOnce && (answers_ ? answers_(many) : ignoringHeldEnter(box)) != IDOK) return;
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
    if (parentPath(path).empty()) {   // This PC or a drive (renameRow)
        setMessage(path.empty() ? L"This PC can't be renamed here" : L"Drives can't be renamed here");
        return;
    }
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

// ---------------------------------------------------------------- dragging onto the window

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

// Drops land in the folder row under the pointer (or a shortcut's folder), which lights up, or else in the folder
// shown; never in This PC. The drop target itself refuses a folder the files would go back to (4.8): over a file's row
// or the empty space, the folder they come from, and the row of a folder they carry. On the network the folder shown
// waits for its server to answer a worker, and a row for its own after that: a drag over a share that is off asks it
// once, not once for each row crossed (4.1).
std::optional<std::wstring> App::listDropTarget(const POINT* screenPt, const std::vector<std::wstring>& dragged) {
    std::optional<std::wstring> row = list_.dropFolder(screenPt, dragged);
    if (!screenPt) dragEnded();
    else treeWhyGone();   // the drag is over the list now (5.5)
    if (!screenPt || list_.dir().empty() || !mayDropOn(list_.dir()) || (row && !mayDropOn(*row))) return std::nullopt;
    return row ? row : list_.dir();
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
    ++deletesStarted_;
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
            name = L"New folder (" + digits(i) + L")";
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
    if (copyText(wnd_, text)) setMessage(digits(paths.size()) + L" path(s) copied");
    else warn(L"Can't put the paths on the clipboard");
}

// ---------------------------------------------------------------- the status bar

void App::showStatus() {
    std::vector<int> rows = list_.selection();
    uint64_t bytes = 0;
    int files = 0;
    for (int row : rows) {
        if (list_.at(row).isDir()) continue;
        bytes += list_.at(row).size;
        ++files;
    }
    // No count while the list shows no folder: one still read (the first, a tab switch's) or not available (4.3).
    std::wstring s;
    if (list_.shows(list_.dir())) s = digits(list_.count()) + (list_.count() == 1 ? L" item" : L" items");
    if (list_.count() != list_.total()) s += L" (of " + digits(list_.total()) + L")";
    if (!rows.empty()) {
        s += L"     " + digits(rows.size()) + L" selected";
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
