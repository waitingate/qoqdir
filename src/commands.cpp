// Lines that run (5.3, 5.12): typed in the address bar or the notes' own, with their codes filled in and asked about
// first where they must be; and the terminal and the new window, which start programs too.
#include "parts.h"

#include "shell.h"

#include <algorithm>

// While a question is up: an Enter that is a held key's repeat (bit 30, the key was down already) is no answer, so the
// key that asked can't answer as well.
LRESULT CALLBACK heldEnter(int code, WPARAM wp, LPARAM lp) {
    auto* m = reinterpret_cast<const MSG*>(lp);
    bool held = code >= 0 && m->message == WM_KEYDOWN && m->wParam == VK_RETURN && (m->lParam & (1 << 30));
    return held ? TRUE : CallNextHookEx(nullptr, code, wp, lp);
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
        open(path, Nav::New, {}, Origin::addressBar(notes, notes));
        focusList();
        return;
    }
    // A command ("cmd", a web address...), run in the folder shown: a dead tab folder would hold up its start.
    // On This PC a relative place has no folder (Windows would open its own start folder in Explorer).
    if (relative && tab().path.empty()) {
        warn(L"Can't find \"" + text + L"\"");
        return stop();   // left selected, like a bad path, so it can be corrected (5.3)
    }
    // Its codes filled in with the list's selection (5.12): what is shown is what they take.
    Filled fill = fillCodes(typed, list_.dir(), list_.selectedNames(), knownFolder(FOLDERID_Profile));
    if (!fill.error.empty()) {
        warn(fill.error);
        return stop();
    }
    // Where it runs, taken before the question: a reply that comes while it asks (Ctrl+O's saved tabs) may show another
    // tab. With no folder shown (This PC, a tab not available) the home folder, as for Ctrl+`: Windows would give the
    // program Qoqdir's own working folder, System32 (5.3).
    std::wstring dir = terminalFolder();
    if (refused(dir)) return stop();   // the program would start in another folder (5.4)
    // A line of the notes was not typed just now: not without a yes. Nor one that runs more than 15 times, or works on
    // all of a drive (5.12).
    bool asks = notes || fill.runs.size() > kManyAtOnce || !fill.whole.empty();
    if (asks && !mayRun(false, fill.runs[0], fill.whole, fill.runs.size())) return stop();
    // Finding the program reads every folder on the PATH, and starting it can wait on Windows (a UAC prompt): both on
    // a worker, so a folder on the PATH that doesn't answer can't hold the window (4.1). Its reply says Can't find, or
    // puts the path back and goes to the list (WM_APP_COMMAND). A close meanwhile doesn't stop it (holdProcess, 4.9).
    inBackground([wnd = wnd_, seq = ++commands_, runs = std::move(fill.runs), text, dir, used = fill.used,
                  plain = fill.plain, hold = holdProcess()] {
        Ran ran = Ran::yes;   // each in turn, until one does not start
        for (size_t i = 0; i < runs.size() && ran == Ran::yes; ++i)
            ran = used ? runFilled(wnd, runs[i], dir, plain) : runCommand(wnd, runs[i], dir) ? Ran::yes : Ran::no;
        post(wnd, WM_APP_COMMAND, 0, std::make_unique<CommandDone>(CommandDone{seq, ran, text}));
    });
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
    SetWindowTextW(address_, line.c_str());
    goToTyped(true);
}

// A line of the notes is about to run a command or open a file. The user didn't type it just now: any program can
// write the notes' file, and text comes into them by drag and by paste. So it is shown, whole, and goes on only on a
// yes: Enter says yes, Esc no. "Don't ask again" ends the asking (AskNotes in qoqdir.ini, 5.11). Whether to go on:
// the status bar says when not. With `whole`, a code makes the line work on all of that drive, share or home folder:
// asked whatever the setting, and there Enter says no. A line that runs once for each of more than 15 selected items is
// asked about whatever the setting too, as Explorer asks before it opens more than 15; `what` is the first run.
bool App::mayRun(bool file, const std::wstring& what, const std::wstring& whole, size_t runs) {
    // Only what the question shows whole, and as it is: not over 500 characters, and none that does not show. Also
    // when it doesn't ask: the notes show the line too, and what they show must be what runs.
    if (what.size() > 500 || hasUnseen(what)) {
        warn(what.size() > 500 ? L"Too long to run from the notes"
                               : L"A character in it does not show: not run from the notes");
        return false;
    }
    bool many = runs > kManyAtOnce;
    if (!askNotes_ && whole.empty() && !many) return true;
    std::wstring times = std::to_wstring(runs);
    std::wstring question = !whole.empty() ? L"This line works on all of " + whole + L". Run it?"
                            : runs > 1     ? L"Run this line " + times + L" times, once for each selected item?"
                            : file         ? L"Open this file from the notes?"
                                           : L"Run this line from the notes?";
    std::wstring shown = runs > 1 ? what + L"\n(the first of " + times + L")" : what;
    int answer = 0;
    if (answers_) {
        answer = answers_(question + L"\n" + shown);
    } else {
        std::wstring rows = inRows(shown, 80);   // a long path would run off the box's edge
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
        if (whole.empty() && !many) ask.pszVerificationText = L"Don't ask again";   // a question of the notes' own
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
