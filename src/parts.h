// What the main window's files share: app.cpp (its controls, messages, keys and moves), tabs.cpp (the tabs and the
// title bar), notes.cpp, commands.cpp (typed lines and the notes' lines), settings.cpp and picked.cpp. Its controls'
// numbers, the tags on its own messages, two colours and a few helpers.
#pragma once
#include "app.h"

#include <map>

enum : int { ID_BACK = 100, ID_FORWARD, ID_UP, ID_ADDRESS, ID_FILTER, ID_TABS, ID_PLUS, ID_TREE, ID_LIST, ID_STATUS, ID_REFRESH, ID_NOTES, ID_NOTESBAR, ID_HOME, ID_VIEW, ID_MORE };
// The tab bar's own press and close carry this in lParam: their numbers are in the WM_APP range, which other
// programs broadcast in too. A drag along the bar comes only while the bar holds the mouse.
constexpr LPARAM kFromTabBar = 0x716F71;
// So do the workers' replies that carry no object, only how it went in wParam (4.10).
constexpr LPARAM kFromWorker = 0x716F72;

// GitHub's light colours (5.2): white where the files, folders and notes are, its light gray round them.
constexpr COLORREF kWindow = RGB(246, 248, 250);    // the toolbar, the gaps between the panels, the current tab
constexpr COLORREF kContent = RGB(255, 255, 255);   // the list, the tree and the notes

// More files opened at once, or a line run more times, than this asks first, as Explorer asks before it opens more.
constexpr size_t kManyAtOnce = 15;

bool highContrastOn();
void focusEdit(HWND edit);   // with its text selected, ready to be typed over or corrected

// dwmapi.dll is loaded, not imported, as uxtheme.dll is (setTheme): Windows looks for an imported DLL next to the exe
// first. Null where the function is missing.
template <typename F> F dwm(const char* name) {
    static HMODULE dll = nullptr;   // loaded once, here: an initializer that calls would need a guard
    if (!dll) dll = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return reinterpret_cast<F>(reinterpret_cast<void (*)()>(dll ? GetProcAddress(dll, name) : nullptr));
}

// The window's place and its monitor. `normal` is the place it goes back to when maximized or minimized, in screen
// coordinates, as a window is made at: Windows counts it from the work area's corner, which a taskbar at the top or
// left moves by its size.
struct Placement {
    WINDOWPLACEMENT window;
    MONITORINFO monitor;
    RECT normal;
};
Placement placementOf(HWND wnd);
std::map<std::wstring, std::wstring> readIniSection(const std::wstring& ini);   // qoqdir.ini's [Window], in one read

// While a question is up: an Enter that is a held key's repeat is no answer (commands.cpp).
LRESULT CALLBACK heldEnter(int code, WPARAM wp, LPARAM lp);
// The answer to a question asked with heldEnter in place (mayRun, activate).
template <class Ask> auto ignoringHeldEnter(Ask ask) {
    HHOOK held = SetWindowsHookExW(WH_MSGFILTER, heldEnter, nullptr, GetCurrentThreadId());
    auto answer = ask();
    if (held) UnhookWindowsHookEx(held);
    return answer;
}

// The tab bars' own drawing and mouse (tabs.cpp), for the window's setup and its messages.
LRESULT CALLBACK tabPaintProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR toContent);
LRESULT CALLBACK opaqueProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR);
LRESULT CALLBACK tabBarProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR inTitleBar);
HBRUSH tabRowBrush();   // the tab bar's colour, for what lies beside it in its row ("+")
bool middleOpens();     // whether a middle-click beside the tabs opens one: not at once after one closed a tab
RECT tabCloseBox(HWND bar, int index);   // the × at the right end of a folder tab, which the current one shows (5.7)
