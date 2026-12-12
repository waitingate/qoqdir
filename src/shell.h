#pragma once
// Everything that talks to the Windows shell. Windows itself copies, deletes, renames and shows the menus,
// as in Explorer, so the app never re-implements (or gets wrong) any of that.

#include "folder.h"

#include <functional>
#include <optional>

// ---------------------------------------------------------------- shell objects

// "" is This PC; empty when Windows can't parse it, or would take a name in it for another one (losesNameEnd).
Pidl pidlFromPath(const std::wstring& path);

// ---------------------------------------------------------------- icons and types

HIMAGELIST systemImageList();                          // small icons, shared by the whole process
void setTheme(HWND control, const wchar_t* app, const wchar_t* classes);   // as SetWindowTheme; ("", ""): plain
// A part of the control's theme for those classes ("ListView") drawn, as DrawThemeBackground draws it; false where it
// has none (high contrast).
bool drawThemePart(HWND control, const wchar_t* classes, HDC dc, int part, int state, const RECT& r);
int typeIcon(const Item& it);                          // its type's icon; UI thread only, never touches the disk
bool typeAsked(const Item& it);                        // the UI thread asked about its type itself (self-test)

// .exe, .lnk and the like have their own icon, read on a worker thread (it may need the network).
bool hasOwnIcon(const Item& it);
struct IconBatch {
    std::wstring dir;
    std::vector<std::pair<std::wstring, int>> icons;   // file name, icon
};
IconBatch readOwnIcons(const std::wstring& dir, const std::vector<std::wstring>& names);   // worker thread
int folderIcon();
// Each item's type name and icon, from the shell's answer for the extension, asked once per extension; an item with an
// icon of its own shows the type's until that is read. Worker thread: a file type's icon handler (a DLL some program
// installed) can hang, and asked here it hangs the load, not the window.
void fillTypes(std::vector<Item>& items);
// The type name for an item the loader left without one, to keep in Item::type; UI thread only (cached).
std::shared_ptr<const std::wstring> sharedTypeName(const Item& it);
std::wstring knownFolder(REFKNOWNFOLDERID id);

// ---------------------------------------------------------------- menus

// One item, given by its full path, as a shell data object, as copy and drag hand them around (the self-test's drags).
Com<IDataObject> dataObject(HWND owner, const std::wstring& path);
Com<IDataObject> dataObject(HWND owner, const std::wstring& dir, const std::vector<Item>& items);   // the selection's
// Below, taking the list's items (not paths) spares the shell a disk query per item.
// Context menus for items of one folder, for one item by its full path, or for a folder's background.
Com<IContextMenu> itemMenu(HWND owner, const std::wstring& dir, const std::vector<Item>& items);
Com<IContextMenu> itemMenu(HWND owner, const std::wstring& path);
Com<IContextMenu> backgroundMenu(HWND owner, const std::wstring& dir);
// An item of the app's own at the top of a shell menu (Paste on a folder's menu, for one).
struct OwnItem {
    const wchar_t* text;
    bool enabled;
    std::function<void()> act;
};
// 'intercept' sees the chosen verb first and returns true if it handled it. 'own' items come first. A program
// Windows' command starts works in `dir`, the items' folder ("" for none).
void showMenu(HWND owner, IContextMenu* menu, POINT screenPt, const std::wstring& dir,
              const std::function<bool(const std::wstring& verb)>& intercept, const std::vector<OwnItem>& own = {});
// Forwards owner-drawn submenu messages (Send to, Open with) while a menu is open.
bool forwardMenuMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT* result);
void invokeVerb(HWND owner, IContextMenu* menu, const char* verb, const std::wstring& dir);

// ---------------------------------------------------------------- file operations

// Puts the bytes into a data object as `format`, which then owns them; false if it took nothing.
bool setData(IDataObject* data, UINT format, const void* bytes, size_t size);
// False when the clipboard could not be set: a path too long for the shell, or another program holds it.
bool copyToClipboard(HWND owner, const std::wstring& dir, const std::vector<Item>& items, bool cut);
// shortcuts: "Paste shortcut". False: the clipboard is held open by another program, and nothing was pasted.
bool pasteInto(HWND owner, const std::wstring& dir, bool shortcuts = false);
bool canPaste();   // the clipboard holds something Paste puts in a folder
// Whether this Windows' shell takes a name for a device's, as it does "CON" (one of deviceLikeNames), and so has no
// item for a file of that name (5.4). Asks the shell once a name, in the root of Windows' drive, not the folder shown.
bool takenForDevice(const std::wstring& name);
// False when nothing was deleted: the user said No to Windows' question, or it failed.
bool deleteItems(HWND owner, const std::wstring& dir, const std::vector<Item>& items, bool permanently);
// Windows' own rename, Explorer's: it asks before "b (2).txt" when b.txt is taken, where IFileOperation::RenameItem
// fails with "The parameter is incorrect", and asks about a changed extension too. The name the item has now, which
// can differ from newName (that one, or no trailing spaces). None when it failed or the user said No.
std::optional<std::wstring> renameItem(HWND owner, const std::wstring& path, const std::wstring& newName);
void openFile(HWND owner, const std::wstring& path);
// A shortcut to a program, started from the shortcut's fields as Windows starts it (folder, arguments, window state,
// hotkey, the shortcut named to it, `owner`'s monitor), without Windows' handling of shortcuts, which holds the window
// 2 to 4 times as long (a bookmark, 5.6). False, and nothing started, for anything Windows does more for or checks
// first, and for a start that fails: openFile hands those to Windows.
bool startProgram(HWND owner, const std::wstring& lnk);
// Explorer on the folder, or Windows Search scoped to it: what Qoqdir leaves to Explorer (thumbnails, searching
// inside subfolders).
void openInExplorer(HWND owner, const std::wstring& dir, bool search);
bool runCommand(HWND owner, const std::wstring& command, const std::wstring& workDir);
// The same for a line with codes filled in (5.12): its first word is the program and the rest its arguments, whatever
// all of it could be the name of. A shell is not started on values less plain than it takes (shellOf; `plain` is
// Filled's).
enum class Ran { no, yes, shell };
Ran runFilled(HWND owner, const std::wstring& line, const std::wstring& workDir, int plain);
// What Ctrl+` starts in a folder (5.3): Windows Terminal ("wt -d ."), found as a typed name is, or else cmd. Finding
// it reads the PATH, so both run on a worker.
struct Terminal {
    std::wstring program, args;
};
std::optional<Terminal> terminalProgram();
bool startTerminal(HWND owner, const Terminal& terminal, const std::wstring& dir);
bool copyText(HWND owner, const std::wstring& text);   // the clipboard then holds just this text
// The full path a typed program name runs (PATH, then App Paths), nothing when it is on neither (so a file of
// that name in the folder shown is never run, 5.3); a path or a document name comes back unchanged. For runCommand
// and the self-test.
std::optional<std::wstring> commandProgram(const std::wstring& name);
void dragOut(HWND owner, const std::wstring& dir, const std::vector<Item>& items);

// ---------------------------------------------------------------- shortcuts

struct ShortcutTarget {
    std::wstring path;   // "" for This PC
    bool folder;
};
// A .lnk file's target, normalized like every way into a tab (a stored "D:\photos\" would give a blank caption and a
// stuck Up): a path or This PC, or nothing (another file, a web link, a library). A target on a drive letter that is
// gone is looked for where the shortcut says it is relative to itself (a flash drive on another letter). No disk is
// asked: a server that is off costs nothing.
std::optional<ShortcutTarget> shortcutTarget(const std::wstring& lnkPath);
// Saved tabs: shortcuts in 'dir' (Bookmarks\Tabs), numbered in tab order ("1 logs.lnk"); "" is This PC.
// Saving replaces the shortcuts there and leaves anything else; a save that can't write them all leaves those
// that were there. Worker thread: a folder may be on a server that is off. With `ask`, the servers of the folders
// and of 'dir' are asked first (unanswered): one that doesn't answer within 3 s makes it write nothing.
// It waits for another save of that folder, waitMs at most (then it writes nothing).
bool saveFolderShortcuts(const std::wstring& dir, const std::vector<std::wstring>& folders, bool ask = false,
                         DWORD waitMs = INFINITE);
// The lock a save of the tabs holds: one per Tabs folder, shared by every window and copy of Qoqdir saving there.
std::wstring tabSaveLock(const std::wstring& tabsDir);
std::vector<std::wstring> savedFolders(const std::wstring& dir);   // the folders they lead to, in order
// A bookmark: a shortcut to 'folder' in 'dir' (Bookmarks), named after the folder; one that is there already stays.
bool bookmarkFolder(const std::wstring& dir, const std::wstring& folder);

// ---------------------------------------------------------------- background work

// Runs `work` on a thread of its own, with COM set up for the shell calls it makes. The thread is never joined, so
// it can outlive the window and the App: `work` captures values and a window handle only, never a pointer to
// either, and reports with post(), which drops the message when the window is gone.
void inBackground(std::function<void()> work);
// Hands `object` to `window` by a posted message; the handler then owns it, once taken() says it is the one handed
// over. Freed here if the window is gone.
bool postObject(HWND window, UINT msg, WPARAM wp, const void* object);   // false: it is the caller's again
template <class T>
void post(HWND window, UINT msg, WPARAM wp, std::unique_ptr<T> object) {
    if (postObject(window, msg, wp, object.get())) object.release();
}
// For the window procedure: true, once, for the object post() handed over with `msg`. Other programs broadcast in the
// WM_APP range with anything in lParam: a stray value, or the address of something else, is taken for none (4.10).
bool taken(UINT msg, LPARAM lp);
// The folders among `paths` that are not on a drive of this PC's own and don't answer within `ms`, each asked on a
// worker of its own: one on a server that stopped answering holds only that worker (4.1). The caller waits here.
std::vector<std::wstring> unanswered(const std::vector<std::wstring>& paths, DWORD ms);

// ---------------------------------------------------------------- folder watch

// Posts 'msg' to 'owner' when something in 'dir' changes, or 'dir' itself goes; stops when destroyed.
class FolderWatch {
public:
    FolderWatch() = default;
    FolderWatch(HWND owner, UINT msg, const std::wstring& dir);
    ~FolderWatch();
    FolderWatch& operator=(FolderWatch&& o) noexcept;
    FolderWatch(const FolderWatch&) = delete;
    FolderWatch& operator=(const FolderWatch&) = delete;
    bool watches(const std::wstring& dir) const { return dir_ && samePath(*dir_, dir); }   // "" is This PC
    const std::optional<std::wstring>& dir() const { return dir_; }
    UINT message() const { return msg_; }   // what its notices come as

private:
    ULONG ids_[2] = {};
    UINT msg_ = 0;
    std::optional<std::wstring> dir_;   // none: it watches nothing, or Windows refused it (the next load tries again)
};
std::wstring acknowledgeChange(WPARAM wp, LPARAM lp);   // the path of the item a notice is about ("" if none)

// ---------------------------------------------------------------- drag and drop

// Whether a path is on a drive of this PC's own, not on a share or a mapped network drive: asking about it waits on
// no server.
bool onLocalDrive(const std::wstring& path);
// The folder a tree node or a row in the list stands for when files are dropped on it: its own, or a shortcut's target
// (read from the .lnk alone), on this PC or the network, asking no server: whose answer the window waits for before a
// drop (App::mayDropOn). None for This PC, a link to a file or a web page, a shortcut on the network (reading it would
// wait on its server) and one on this PC whose folder there is gone.
std::optional<std::wstring> dropFolderOf(std::wstring path, bool shortcut);

// Drops go to the folder 'target' returns for the cursor (none: refused); nullptr means the drag left or ended.
// 'dragged' has the paths of the files the drag carries, read from its data: wherever it started, the drop target
// itself refuses a folder they would go back to (4.8), and 'target' can use them to show that, as the tree does.
using DropTargetFn =
    std::function<std::optional<std::wstring>(const POINT* screenPt, const std::vector<std::wstring>& dragged)>;
Com<IDropTarget> newDropTarget(HWND owner, DropTargetFn target);
// Takes dragged text, as the address bar does (5.3): a drop hands its first line to 'take'. A copy: the text stays
// where it came from.
Com<IDropTarget> newTextDrop(std::function<void(const std::wstring&)> take);

// ---------------------------------------------------------------- picked items (5.13)

// The shell IDs of the items a data object carries (a drag's, or the selection's), as Windows reads them, and their
// parsing names (their paths, where they have one) in 'names'.
std::vector<Pidl> itemIds(IDataObject* data, std::vector<std::wstring>& names);
// Moves or copies them into the folder 'dir' with Windows' copy engine: its progress, questions about names taken, and
// undo. True when none of it was given up (Cancel or Skip).
bool putItems(HWND owner, const std::vector<PCIDLIST_ABSOLUTE>& ids, const std::wstring& dir, bool move);

// What the notes' rich edit box asks its owner is answered from here on (5.12): files dragged onto it, or pasted,
// leave their paths, a line each, where the box itself would refuse them; every drag is a copy, in and out; and a
// right click shows an edit box's menu, whose items reach the box's parent as WM_COMMAND, numbered as the messages
// that do them (WM_CUT and so on, EM_SETSEL for Select All), and Run this line, Sort A to Z and Z to A and Change note
// title as these.
constexpr WORD kSortNotes = 200, kSortNotesDown = 201, kRunNoteLine = 202, kNoteTitle = 203;
void serveNotes(HWND notes);

// ---------------------------------------------------------------- shell process

// A hold on the process for a worker that must finish what it writes (saved tabs, a recycle) even when the window
// closes: main waits until it is let go (waitForShell). Empty once the app is closing.
Com<IUnknown> holdProcess();

// Keeps the process alive while Windows finishes background copies started from the app.
class ShellProcessRef final : public IUnknown {
public:
    ShellProcessRef();
    ~ShellProcessRef();
    void waitForShell();   // call after the message loop ends
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

private:
    LONG refs_ = 1;
    HANDLE done_;
};
