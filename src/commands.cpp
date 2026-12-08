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

// Why a line of the notes may not run, or nothing: the question shows it whole and as it is, and asked or not, what
// the notes show must be what runs (5.12).
std::wstring whyNotRun(const std::wstring& what) {
    if (what.size() > 500) return L"Too long to run from the notes";
    if (hasUnseen(what)) return L"A character in it does not show: not run from the notes";
    return {};
}

// Run all lines on the notes' menu (5.12): every line Ctrl+Enter would take, top to bottom, but the tab stays and none
// waits for the one before; a folder opens in a background tab. All are checked and asked about first, then a worker
// looks for the places and starts the commands in turn: a dead share or a slow PATH can't hold the window (4.1).
void App::runNoteLines() {
    if (loading() && !list_.shows(tab().path)) {   // a subfolder's name would pass for a program's (goToTyped)
        warn(L"Not run: the folder is still being read");
        return;
    }
    std::wstring dir = terminalFolder();
    if (refused(dir)) return;
    struct Line {
        std::wstring typed;     // as in the notes
        std::wstring shown{};   // as it runs, in the question
        bool place = false;     // a folder or file to look for, at `path`
        std::wstring path{};
        Filled fill{};          // a command's
        bool found = true;      // a relative name where no folder is shown names nothing
    };
    std::vector<Line> lines;
    size_t number = 0, size = 0;
    std::wstring text = windowText(notes_);
    std::erase(text, L'\n');   // lines end in one character, as the box counts them
    for (size_t at = 0, end = 0; at <= text.size(); at = end + 1) {
        end = std::min(text.find(L'\r', at), text.size());
        ++number;
        Line l{text.substr(at, end - at)};
        if (l.typed.find_first_not_of(L" \t\"") == std::wstring::npos) continue;   // goes nowhere, as with Ctrl+Enter
        auto stop = [&](const std::wstring& why) { warn(why + L": line " + std::to_wstring(number)); };
        // As goToTyped takes a line: a path here or anywhere is a place, anything else a command.
        std::wstring typed = expandVars(l.typed);
        l.path = normalizePath(typed);
        bool relative = isRelativePath(l.path);
        if (l.path == L"..") l.path = parentPath(tab().path);
        else if (!tab().path.empty() && (list_.opensHere(l.path) || relative))
            l.path = normalizePath(asNamed(joinPath(tab().path, l.path)));
        l.place = l.path.empty() || isAbsolutePath(l.path);
        if (l.place) {
            l.shown = locationText(l.path);
        } else {
            l.found = !(relative && tab().path.empty());
            l.fill = fillCodes(typed, list_.dir(), list_.selectedNames(), knownFolder(FOLDERID_Profile));
            if (!l.fill.error.empty()) return stop(l.fill.error);
            l.shown = l.fill.runs[0];
        }
        if (std::wstring why = whyNotRun(l.shown); !why.empty()) return stop(why);
        if (l.fill.runs.size() > 1) l.shown += L"   (the first of " + std::to_wstring(l.fill.runs.size()) + L")";
        size += l.shown.size() + 1;
        lines.push_back(std::move(l));
    }
    if (lines.empty()) return;
    if (lines.size() > 30 || size > 3000) {   // more than a question can show
        warn(L"Too many lines to run at once from the notes");
        return;
    }
    std::wstring shown;
    for (const Line& l : lines) shown += (shown.empty() ? L"" : L"\n") + l.shown;
    if (!mayRun(false, shown, {}, 1, lines.size())) return;
    for (const Line& l : lines)   // one that works on all of a drive or runs over 15 times asks as well, as typed
        if (!l.place && (l.fill.runs.size() > kManyAtOnce || !l.fill.whole.empty()) &&
            !mayRun(false, l.fill.runs[0], l.fill.whole, l.fill.runs.size()))
            return;
    inBackground([wnd = wnd_, todo = std::move(lines), dir, hold = holdProcess()] {
        auto ran = std::make_unique<NotesRan>();
        ran->lines = todo.size();
        auto fail = [&](const std::wstring& why) {
            if (!ran->failed++) ran->failure = why;
        };
        for (const Line& l : todo) {
            if (l.place) {
                DWORD attrs = l.path.empty() ? DWORD(FILE_ATTRIBUTE_DIRECTORY) : GetFileAttributesW(l.path.c_str());
                if (attrs == INVALID_FILE_ATTRIBUTES) fail(L"Can't find \"" + l.typed + L"\"");
                else ran->places.emplace_back(l.path, (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0);
                continue;
            }
            Ran how = l.found ? Ran::yes : Ran::no;
            for (size_t i = 0; i < l.fill.runs.size() && how == Ran::yes; ++i)
                how = l.fill.used ? runFilled(wnd, l.fill.runs[i], dir, l.fill.plain)
                      : runCommand(wnd, l.fill.runs[i], dir) ? Ran::yes : Ran::no;
            if (how == Ran::shell) fail(L"Not run: a shell gets only plain names from a code");
            else if (how == Ran::no) fail(L"Can't find \"" + l.typed + L"\"");
        }
        post(wnd, WM_APP_NOTESRAN, 0, std::move(ran));
    });
}

void App::notesRan(const NotesRan& ran) {
    for (const auto& [place, folder] : ran.places) {
        if (folder) newTab(place, false);
        else if (isShortcut(place)) openShortcut(place, true);   // one to a folder: a background tab as well
        else if (!refused(place)) openFile(wnd_, place);
    }
    auto count = [](size_t n) { return std::to_wstring(n) + (n == 1 ? L" line" : L" lines"); };
    if (!ran.failed) setMessage(L"Ran " + count(ran.lines));
    else warn(L"Ran " + std::to_wstring(ran.lines - ran.failed) + L" of " + count(ran.lines) + L". " + ran.failure);
}

// The question before a line of the notes runs or opens a file (the user didn't type it: any program can write their
// file), and before any line that works on all of a drive or runs more than 15 times (5.12). Whether to go on.
bool App::mayRun(bool file, const std::wstring& what, const std::wstring& whole, size_t runs, size_t lines) {
    // Several lines were each looked at already (runNoteLines).
    if (std::wstring why = lines > 1 ? std::wstring() : whyNotRun(what); !why.empty()) {
        warn(why);
        return false;
    }
    bool many = runs > kManyAtOnce;
    if (!askNotes_ && whole.empty() && !many) return true;
    std::wstring times = std::to_wstring(runs);
    std::wstring question = lines > 1       ? L"Run these " + std::to_wstring(lines) + L" lines from the notes?"
                            : !whole.empty() ? L"This line works on all of " + whole + L". Run it?"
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
