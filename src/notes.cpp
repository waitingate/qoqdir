// The notes under the folder tree (5.12): their file, kept by one window at a time, the notes in it, the strip of
// their tabs and their sort. Their lines run as commands.cpp runs them.
#include "parts.h"

#include <richedit.h>

#include <algorithm>

// Whether the notes' file holds text the box gives back as it got it: UTF-8, with no NUL. Another editor may have
// saved it as UTF-16 or in a code page: read as UTF-8 and written back, that text would be lost.
static bool keepsText(const std::string& bytes) {
    return bytes.find('\0') == std::string::npos &&
           (bytes.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), int(bytes.size()), nullptr, 0));
}

bool App::takeNotes() {
    notesFile_ = CreateFileW(notesPath_.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0,
                             nullptr);
    return notesFile_ != INVALID_HANDLE_VALUE;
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
    for (std::wstring& note : splitNotes(crLf))   // the title taken off first: a braced list runs in order
        notePages_.push_back({takeTitle(note), std::move(note)});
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
    for (int i = 0; i < int(notePages_.size()); ++i) {
        const Note& note = notePages_[size_t(i)];
        notes.push_back(titled(note.title, i == notePage_ ? windowText(notes_) : note.text));
    }
    return joinNotes(notes);
}

// Another note in the box (5.12). One past the last is a new one, empty, up to kMaxNotes: a window that only reads the
// notes makes none, and the status bar says why. None chosen (-1), the note stays. The note left goes if it is empty
// and has no title, as others are there then; what that or the typing in it changed is saved at once.
void App::showNote(int note) {
    endNoteTitle(true, true);   // a click on another tab leaves the box open, with the focus: its title first
    if (note == int(notePages_.size()) && notesFile_ == INVALID_HANDLE_VALUE) {
        if (!followNotes(true)) return showNotesBar();
        note = int(notePages_.size());   // as read again when they were taken
    }
    // A new one while the last is empty is that one: no empty note is made, nor written (a held Ctrl+PgDn there).
    if (note == int(notePages_.size()) && notePages_.back().title.empty() &&
        (note - 1 == notePage_ ? GetWindowTextLengthW(notes_) == 0 : notePages_.back().text.empty()))
        --note;
    if (note < 0 || note > int(notePages_.size()) || note == kMaxNotes || note == notePage_) return showNotesBar();
    bool changed = SendMessageW(notes_, EM_GETMODIFY, 0, 0) != 0;
    Note& left = notePages_[size_t(notePage_)];
    left.text = windowText(notes_);
    SendMessageW(notes_, EM_GETSEL, reinterpret_cast<WPARAM>(&left.from), reinterpret_cast<LPARAM>(&left.to));
    left.top = SendMessageW(notes_, EM_GETFIRSTVISIBLELINE, 0, 0);
    if (note == int(notePages_.size())) notePages_.emplace_back();   // `left` goes with a vector that grows
    if (notesFile_ != INVALID_HANDLE_VALUE && notePages_[size_t(notePage_)].text.empty() &&
        notePages_[size_t(notePage_)].title.empty()) {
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

// Each note's tab is its title, or its number; "+" is last. Only a tab that changed is set, so the strip stands still
// (5.12). A strip of another length is built anew, and not drawn meanwhile: it laid itself out again at each tab put
// in, and a file of 1000 notes held the window for 8 seconds.
void App::showNotesBar() {
    int count = int(notePages_.size());
    bool anew = TabCtrl_GetItemCount(notesBar_) != count + 1;
    if (anew) {
        SendMessageW(notesBar_, WM_SETREDRAW, FALSE, 0);
        TabCtrl_DeleteAllItems(notesBar_);
    }
    for (int i = 0; i <= count; ++i) {
        std::wstring name = i == count                          ? L"+"
                            : notePages_[size_t(i)].title.empty() ? digits(i + 1)
                                                                  : tabText(notePages_[size_t(i)].title);
        wchar_t was[MAX_PATH] = {};
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = was;
        item.cchTextMax = MAX_PATH;
        if (!anew && TabCtrl_GetItem(notesBar_, i, &item) && name == was) continue;
        item.pszText = name.data();
        if (anew) TabCtrl_InsertItem(notesBar_, i, &item);
        else TabCtrl_SetItem(notesBar_, i, &item);
    }
    if (anew) {
        SendMessageW(notesBar_, WM_SETREDRAW, TRUE, 0);
        RedrawWindow(notesBar_, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);   // its arrows too
    }
    TabCtrl_SetCurSel(notesBar_, notePage_);
}

// Sort A to Z or Z to A on the notes' menu (5.12): the lines the selection touches, or all, as file names sort. One step
// that Ctrl+Z takes back, and the lines are left selected.
void App::sortNotes(bool descending) {
    std::wstring text = windowText(notes_);
    std::erase(text, L'\n');   // a line then ends in one character, as the box itself counts them
    DWORD from = 0, to = 0;
    SendMessageW(notes_, EM_GETSEL, reinterpret_cast<WPARAM>(&from), reinterpret_cast<LPARAM>(&to));
    SortedLines s = sortLines(text, from, to, descending);
    SendMessageW(notes_, EM_SETSEL, s.from, s.to);
    if (text.compare(s.from, s.to - s.from, s.text)) SendMessageW(notes_, EM_REPLACESEL, TRUE, LPARAM(s.text.c_str()));
    SendMessageW(notes_, EM_SETSEL, s.from, s.from + s.text.size());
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
}

// Change note title on the notes' menu (5.12): a box over the shown note's tab, a folder tab wide, holds its title, all
// of it selected, and takes 20 characters at most, so the tab stays short. Only where the notes are this window's to
// write: elsewhere the menu item is grayed. Its keys are onKey's, and the strip passes on what it tells (EN_KILLFOCUS).
void App::editNoteTitle() {
    RECT tab{}, bar{};
    if (titleBox_ || notesFile_ == INVALID_HANDLE_VALUE || !TabCtrl_GetItemRect(notesBar_, notePage_, &tab)) return;
    GetClientRect(notesBar_, &bar);
    int width = std::min(scale(150, dpi_), int(bar.right)), left = std::min(int(tab.left), int(bar.right) - width);
    titleBox_ = CreateWindowExW(0, L"EDIT", notePages_[size_t(notePage_)].title.c_str(),
                                WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, left, tab.top, width,
                                tab.bottom - tab.top, notesBar_, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!titleBox_) return;
    SendMessageW(titleBox_, WM_SETFONT, SendMessageW(notesBar_, WM_GETFONT, 0, 0), FALSE);
    SendMessageW(titleBox_, EM_LIMITTEXT, 20, 0);
    SendMessageW(titleBox_, EM_SETSEL, 0, -1);
    SetFocus(titleBox_);
}

// Enter keeps the title typed and Esc the one before, as in a file's rename box, and both give the notes the focus
// back; so does the focus going elsewhere, keeping it. Blanks only are no title: the tab shows its number again.
void App::endNoteTitle(bool keep, bool focusNotes) {
    HWND box = std::exchange(titleBox_, nullptr);   // its own WM_KILLFOCUS, as it goes, finds none
    if (!box) return;
    std::wstring title(trimmed(windowText(box), L" \t"));
    if (focusNotes) SetFocus(notes_);
    DestroyWindow(box);
    if (!keep || title == notePages_[size_t(notePage_)].title) return;
    notePages_[size_t(notePage_)].title = std::move(title);
    SendMessageW(notes_, EM_SETMODIFY, TRUE, 0);   // saved now, with the text
    saveNotes();
    showNotesBar();
}
