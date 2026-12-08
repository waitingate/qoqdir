// The tabs and the title bar (app.h): the folder tabs, their bar and its drawing, the title bar the bar sits in on
// Windows 11 (5.1, 5.2), and the tabs saved in Bookmarks\Tabs (5.7).
#include "parts.h"

#include "shell.h"

#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>

namespace {

constexpr COLORREF kTabBar = RGB(227, 227, 227);   // the tab bars, and the tabs on them that are not current (5.2)
constexpr COLORREF kTabText = RGB(96, 96, 96);     // their names: lighter than the current one's, still clear
constexpr COLORREF kTabEdge = RGB(209, 209, 209);  // the current tab's outline
// The dots of the notes' marks (noteMark's 1 to 9), near the colours of Windows' own circle emoji (5.12).
constexpr COLORREF kNoteMarks[] = {RGB(232, 17, 35),  RGB(247, 99, 12), RGB(255, 185, 0),
                                   RGB(16, 160, 16),  RGB(0, 120, 215), RGB(136, 84, 208),
                                   RGB(142, 86, 46),  RGB(40, 40, 40),  RGB(255, 255, 255)};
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

}  // namespace

// The text cut to fit 'width' pixels on 'dc', ending in "…" if it was longer. Windows counts the two halves of an
// emoji as one character, so the cut never splits one.
static std::wstring fitText(HDC dc, const std::wstring& text, int width) {
    int fit = 0;
    SIZE size{};
    GetTextExtentExPointW(dc, text.c_str(), int(text.size()), width, &fit, nullptr, &size);
    if (fit >= int(text.size())) return text;
    GetTextExtentPoint32W(dc, L"…", 1, &size);
    GetTextExtentExPointW(dc, text.c_str(), int(text.size()), width - size.cx, &fit, nullptr, &size);
    return text.substr(0, size_t(fit)) + L"…";
}

static int tabAt(HWND bar, POINT screenPt) {   // the tab under a point on the screen, or -1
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
static void paintTabs(HWND bar, HDC dc, bool toContent) {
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
        item.mask = TCIF_TEXT | TCIF_PARAM;
        item.pszText = text;
        item.cchTextMax = MAX_PATH;
        TabCtrl_GetItem(bar, i, &item);
        SetTextColor(dc, current ? GetSysColor(COLOR_WINDOWTEXT) : hc ? GetSysColor(COLOR_BTNTEXT) : kTabText);
        RECT words{r.left + scale(6, dpi), r.top, r.right, r.bottom};
        DrawTextW(dc, text, -1, &words, DT_SINGLELINE | DT_VCENTER);   // && shows as &, as the control drew it
        if (size_t mark = size_t(item.lParam) - 1; toContent && mark < std::size(kNoteMarks)) {
            // A note's mark: a dot after its number, in the room the blanks after it make (showNotesBar).
            SIZE number{};
            GetTextExtentPoint32W(dc, text, int(wcscspn(text, L" ")), &number);
            int d = scale(7, dpi), x = words.left + number.cx + scale(3, dpi), y = (r.top + r.bottom - d) / 2;
            SetDCBrushColor(dc, kNoteMarks[mark]);
            SetDCPenColor(dc, hc ? GetSysColor(COLOR_BTNTEXT) : kTabText);   // white shows on white too
            HGDIOBJ brush = SelectObject(dc, GetStockObject(DC_BRUSH)), pen = SelectObject(dc, GetStockObject(DC_PEN));
            Ellipse(dc, x, y, x + d, y + d);
            SelectObject(dc, brush);
            SelectObject(dc, pen);
        }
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
static DWORD middleClosedAt = 0;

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
