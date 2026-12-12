// The Windows shell at work (shell.h): icons and types, menus, clipboard, drag and drop, opening things.
#include "shell.h"

#include <richedit.h>
#include <richole.h>
#include <shellapi.h>
#include <shlwapi.h>

#include <algorithm>
#include <atomic>
#include <unordered_map>

// ---------------------------------------------------------------- shell objects

Pidl pidlFromPath(const std::wstring& path) {
    PIDLIST_ABSOLUTE p = nullptr;
    if (path.empty())
        SHGetKnownFolderIDList(FOLDERID_ComputerFolder, 0, nullptr, &p);
    else if (!losesNameEnd(path))   // the shell would take such a name for another one ("report." for "report", 5.4)
        SHParseDisplayName(path.c_str(), nullptr, &p, 0, nullptr);
    return Pidl(p);
}

namespace {

using ChildPidl = std::unique_ptr<std::remove_pointer_t<PITEMID_CHILD>, CoTaskMemDeleter>;

// An interface (menu, data object, drop target...) on one item by its full path; covers This PC and \\server\share.
HRESULT uiObject(HWND owner, const std::wstring& path, REFIID iid, void** out) {
    *out = nullptr;
    Pidl pidl = pidlFromPath(path);
    Com<IShellFolder> parent;
    PCUITEMID_CHILD child = nullptr;
    if (!pidl || FAILED(SHBindToParent(pidl.get(), IID_PPV_ARGS(parent.put()), &child)))
        return E_FAIL;
    return parent->GetUIObjectOf(owner, 1, &child, iid, nullptr, out);
}

// IUnknown for an object of ours that serves the one interface I: counted, and gone with its last reference.
template <class I>
class Unknown : public I {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (iid == IID_IUnknown || iid == __uuidof(I)) {
            *out = static_cast<I*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ULONG(InterlockedIncrement(&refs_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG n = InterlockedDecrement(&refs_);
        if (n == 0) delete this;
        return ULONG(n);
    }

protected:
    virtual ~Unknown() = default;

private:
    LONG refs_ = 1;
};

// The listing's find data, handed to the shell (STR_FILE_SYS_BIND_DATA) so parsing a name needs no disk query.
class FindData final : public Unknown<IFileSystemBindData> {
public:
    HRESULT STDMETHODCALLTYPE SetFindData(const WIN32_FIND_DATAW* fd) override {
        fd_ = *fd;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFindData(WIN32_FIND_DATAW* fd) override {
        *fd = fd_;
        return S_OK;
    }

private:
    WIN32_FIND_DATAW fd_{};
};

// A bind context that hands the shell what 'known' holds. STGM_CREATE: take the find data as given.
// (RegisterObjectParam never writes its non-const key.)
Com<IBindCtx> findDataBind(Com<IFileSystemBindData>& known) {
    known = Com<IFileSystemBindData>::adopt(new FindData);
    Com<IBindCtx> bind;
    BIND_OPTS opts{};
    opts.cbStruct = sizeof opts;
    opts.grfMode = STGM_CREATE;
    if (FAILED(CreateBindCtx(0, bind.put())) || FAILED(bind->SetBindOptions(&opts)) ||
        FAILED(bind->RegisterObjectParam(const_cast<LPOLESTR>(STR_FILE_SYS_BIND_DATA), known.get())))
        return {};
    return bind;
}

// A folder as a shell folder, for its items or its background. The desktop itself (an empty pidl) can't be bound:
// it is the desktop folder.
Com<IShellFolder> shellFolder(const std::wstring& dir) {
    Com<IShellFolder> desktop, folder;
    Pidl pidl = pidlFromPath(dir);
    if (!pidl || FAILED(SHGetDesktopFolder(desktop.put()))) return folder;
    if (pidl->mkid.cb == 0) return desktop;
    desktop->BindToObject(pidl.get(), nullptr, IID_PPV_ARGS(folder.put()));
    return folder;
}

// The same for listed items of one folder: opened once, each item parsed from its own find data. Full
// paths took ~9 ms per file (90 s for 10,000), plain names a disk query each (spec 4.7).
HRESULT uiObject(HWND owner, const std::wstring& dir, const std::vector<Item>& items, REFIID iid, void** out) {
    *out = nullptr;
    if (items.empty()) return E_INVALIDARG;
    if (items.size() == 1) return uiObject(owner, joinPath(dir, items[0].name), iid, out);
    Com<IShellFolder> parent = shellFolder(dir);
    if (!parent) return E_FAIL;
    Com<IFileSystemBindData> known;
    Com<IBindCtx> bind = findDataBind(known);
    if (!bind) return E_FAIL;
    std::vector<ChildPidl> owned;
    std::vector<PCUITEMID_CHILD> children;
    for (const Item& it : items) {
        if (losesNameEnd(it.name)) return E_INVALIDARG;   // the folder takes it for another one too, as a path (5.4)
        WIN32_FIND_DATAW fd{};
        fd.dwFileAttributes = it.attrs;
        fd.ftLastWriteTime = it.modified;
        fd.nFileSizeHigh = DWORD(it.size >> 32);
        fd.nFileSizeLow = DWORD(it.size);
        it.name.copy(fd.cFileName, MAX_PATH - 1);   // "C:\" for a drive under This PC
        known->SetFindData(&fd);
        PIDLIST_RELATIVE child = nullptr;
        HRESULT hr = parent->ParseDisplayName(owner, bind.get(), fd.cFileName, nullptr, &child, nullptr);
        if (FAILED(hr)) return hr;
        owned.emplace_back(static_cast<PITEMID_CHILD>(child));
        children.push_back(owned.back().get());
    }
    return parent->GetUIObjectOf(owner, UINT(children.size()), children.data(), iid, nullptr, out);
}

// Interface I on what uiObject finds (empty when it finds nothing).
template <class I, class... Where>
Com<I> shellObject(HWND owner, const Where&... where) {
    Com<I> obj;
    uiObject(owner, where..., IID_PPV_ARGS(obj.put()));
    return obj;
}

constexpr UINT kFirstCmd = 1, kLastCmd = 0x7FFF;          // the shell's own menu items
constexpr UINT kOwnFirst = 0x8000;   // the app's own items' ids, after the shell's
Com<IContextMenu2> g_menu2;   // set only while a context menu is on screen
Com<IContextMenu3> g_menu3;

}  // namespace

// ---------------------------------------------------------------- icons and types

// Asked once: the shell keeps one list for the process, and asking again took longer than drawing a row's icon.
HIMAGELIST systemImageList() {
    static HIMAGELIST list = nullptr;   // the window's thread only
    if (!list) {
        SHFILEINFOW sfi{};   // the list is the call's return value, not a field: the one use that fileInfo doesn't cover
        list = reinterpret_cast<HIMAGELIST>(SHGetFileInfoW(L"x", FILE_ATTRIBUTE_NORMAL, &sfi, sizeof sfi,
            SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX | SHGFI_SMALLICON));
    }
    return list;
}

// uxtheme.dll is loaded here, not imported: Windows looks for an imported DLL next to the exe first, before
// main() can restrict the search.
void setTheme(HWND control, const wchar_t* app, const wchar_t* classes) {
    HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto set = reinterpret_cast<HRESULT(WINAPI*)(HWND, LPCWSTR, LPCWSTR)>(
        reinterpret_cast<void (*)()>(ux ? GetProcAddress(ux, "SetWindowTheme") : nullptr));
    if (set) set(control, app, classes);
}

// Opened for each part: the control's own theme handle is no window's (GetWindowTheme gives none), and only the few hot
// or selected rows of a paint ask.
bool drawThemePart(HWND control, const wchar_t* classes, HDC dc, int part, int state, const RECT& r) {
    static HANDLE(WINAPI * open)(HWND, LPCWSTR) = nullptr;   // loaded once, as setTheme loads uxtheme.dll
    static HRESULT(WINAPI * draw)(HANDLE, HDC, int, int, const RECT*, const RECT*) = nullptr;
    static HRESULT(WINAPI * close)(HANDLE) = nullptr;
    if (!close) {
        HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        auto get = [ux](const char* name) { return reinterpret_cast<void (*)()>(ux ? GetProcAddress(ux, name) : nullptr); };
        open = reinterpret_cast<decltype(open)>(get("OpenThemeData"));
        draw = reinterpret_cast<decltype(draw)>(get("DrawThemeBackground"));
        close = reinterpret_cast<decltype(close)>(get("CloseThemeData"));
        if (!open || !draw || !close) return false;
    }
    HANDLE theme = open(control, classes);   // the control's theme (SetWindowTheme's), or none in high contrast
    bool drawn = theme && SUCCEEDED(draw(theme, dc, part, state, &r, nullptr));
    if (theme) close(theme);
    return drawn;
}

namespace {
struct TypeInfo {
    int icon = 0;
    std::shared_ptr<const std::wstring> type;   // given to every item of the type (Item::type)
};

std::wstring typeKey(const Item& it) { return it.isDir() ? L"\\" : extensionOf(it.name); }

// Icon and type name depend only on the extension: one shell call, with no disk access (but the type's icon handler).
TypeInfo askType(const Item& it) {
    std::wstring probe = it.isDir() ? L"folder" : L"file" + typeKey(it);
    SHFILEINFOW sfi = fileInfo(probe, it.isDir() ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL,
                               SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_TYPENAME)
                         .value_or(SHFILEINFOW{});
    return {sfi.iIcon, std::make_shared<const std::wstring>(sfi.szTypeName)};
}

// Cached for the UI thread: the folder icon, and the few items a load did not fill in (fillTypes). Not a local static:
// its guard against two threads alone links winpthreads in (35 KB).
std::unordered_map<std::wstring, TypeInfo> typeCache;

const TypeInfo& typeInfo(const Item& it) {
    auto [at, fresh] = typeCache.try_emplace(typeKey(it));
    if (fresh) at->second = askType(it);
    return at->second;
}
}  // namespace

bool hasOwnIcon(const Item& it) {
    static const wchar_t* const own[] = {L".exe", L".lnk", L".ico", L".url", L".cur",
                                         L".ani", L".msc", L".cpl", L".scr", L".appref-ms"};
    if (it.isDir()) return false;
    std::wstring ext = extensionOf(it.name);
    return std::any_of(std::begin(own), std::end(own), [&](const wchar_t* e) { return ext == e; });
}

IconBatch readOwnIcons(const std::wstring& dir, const std::vector<std::wstring>& names) {
    IconBatch batch{dir, {}};
    for (const auto& name : names) {
        if (auto sfi = fileInfo(joinPath(dir, name), 0, SHGFI_SYSICONINDEX | SHGFI_SMALLICON))
            batch.icons.emplace_back(name, sfi->iIcon);
    }
    return batch;
}

int typeIcon(const Item& it) { return typeInfo(it).icon; }

bool typeAsked(const Item& it) { return typeCache.count(typeKey(it)) > 0; }

void fillTypes(std::vector<Item>& items) {
    std::unordered_map<std::wstring, TypeInfo> seen;
    for (Item& it : items) {
        if (it.type) continue;   // a drive comes with its own
        auto [at, fresh] = seen.try_emplace(typeKey(it));
        if (fresh) at->second = askType(it);
        it.type = at->second.type;
        it.icon = at->second.icon;   // one with an icon of its own shows this until that comes (FileList::iconOf)
    }
}

int folderIcon() {
    Item dir;
    dir.attrs = FILE_ATTRIBUTE_DIRECTORY;
    return typeInfo(dir).icon;
}

std::shared_ptr<const std::wstring> sharedTypeName(const Item& it) { return typeInfo(it).type; }

std::wstring knownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    HRESULT hr = SHGetKnownFolderPath(id, 0, nullptr, &p);
    std::unique_ptr<wchar_t, CoTaskMemDeleter> owned(p);   // freed even when the call fails
    return SUCCEEDED(hr) ? p : L"";
}

// ---------------------------------------------------------------- menus

Com<IDataObject> dataObject(HWND owner, const std::wstring& path) { return shellObject<IDataObject>(owner, path); }

Com<IDataObject> dataObject(HWND owner, const std::wstring& dir, const std::vector<Item>& items) {
    return shellObject<IDataObject>(owner, dir, items);
}

Com<IContextMenu> itemMenu(HWND owner, const std::wstring& dir, const std::vector<Item>& items) {
    return shellObject<IContextMenu>(owner, dir, items);
}

Com<IContextMenu> itemMenu(HWND owner, const std::wstring& path) { return shellObject<IContextMenu>(owner, path); }

Com<IContextMenu> backgroundMenu(HWND owner, const std::wstring& dir) {
    Com<IContextMenu> cm;
    if (Com<IShellFolder> folder = shellFolder(dir))
        folder->CreateViewObject(owner, IID_PPV_ARGS(cm.put()));
    return cm;
}

namespace {
// Runs a menu's command. A program it starts works in `dir`, the items' folder, as one Enter starts does and as in
// Explorer: else Windows starts it in Qoqdir's own working folder, System32 (main) (5.8).
void invoke(HWND owner, IContextMenu* cm, CMINVOKECOMMANDINFOEX& ici, const std::wstring& dir) {
    ici.cbSize = sizeof ici;
    ici.fMask |= CMIC_MASK_UNICODE;
    ici.hwnd = owner;
    ici.nShow = SW_SHOWNORMAL;
    if (!dir.empty()) ici.lpDirectoryW = dir.c_str();
    cm->InvokeCommand(reinterpret_cast<CMINVOKECOMMANDINFO*>(&ici));
}
}  // namespace

void showMenu(HWND owner, IContextMenu* cm, POINT pt, const std::wstring& dir,
              const std::function<bool(const std::wstring&)>& intercept, const std::vector<OwnItem>& own) {
    if (!cm) return;
    Menu menu(CreatePopupMenu());
    if (!menu) return;
    for (size_t i = 0; i < own.size(); ++i)
        AppendMenuW(menu.get(), MF_STRING | (own[i].enabled ? 0 : MF_GRAYED), kOwnFirst + i, own[i].text);
    if (!own.empty()) AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    UINT flags = CMF_NORMAL | CMF_CANRENAME;
    if (GetKeyState(VK_SHIFT) < 0) flags |= CMF_EXTENDEDVERBS;
    if (FAILED(cm->QueryContextMenu(menu.get(), UINT(GetMenuItemCount(menu.get())), kFirstCmd, kLastCmd, flags))) return;

    cm->QueryInterface(IID_PPV_ARGS(g_menu2.put()));
    cm->QueryInterface(IID_PPV_ARGS(g_menu3.put()));
    UINT id = UINT(TrackPopupMenuEx(menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, owner, nullptr));
    g_menu2.reset();
    g_menu3.reset();
    if (id >= kOwnFirst && id - kOwnFirst < own.size()) return own[id - kOwnFirst].act();
    if (id < kFirstCmd) return;

    wchar_t verb[80] = {};
    if (FAILED(cm->GetCommandString(id - kFirstCmd, GCS_VERBW, nullptr, reinterpret_cast<LPSTR>(verb), 80)))
        verb[0] = 0;
    verb[79] = 0;   // a handler that fills all 80 without a terminator must not run intercept()'s wcslen off the end
    if (intercept && intercept(verb)) return;

    CMINVOKECOMMANDINFOEX ici{};
    ici.fMask = CMIC_MASK_PTINVOKE;
    if (GetKeyState(VK_CONTROL) < 0) ici.fMask |= CMIC_MASK_CONTROL_DOWN;
    if (GetKeyState(VK_SHIFT) < 0) ici.fMask |= CMIC_MASK_SHIFT_DOWN;
    ici.lpVerb = MAKEINTRESOURCEA(id - kFirstCmd);
    ici.lpVerbW = MAKEINTRESOURCEW(id - kFirstCmd);
    ici.ptInvoke = pt;
    invoke(owner, cm, ici, dir);
}

bool forwardMenuMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT* result) {
    *result = 0;
    if (g_menu3) return SUCCEEDED(g_menu3->HandleMenuMsg2(msg, wp, lp, result));
    return g_menu2 && SUCCEEDED(g_menu2->HandleMenuMsg(msg, wp, lp));
}

void invokeVerb(HWND owner, IContextMenu* cm, const char* verb, const std::wstring& dir) {
    if (!cm) return;
    Menu menu(CreatePopupMenu());
    if (!menu || FAILED(cm->QueryContextMenu(menu.get(), 0, kFirstCmd, kLastCmd, CMF_NORMAL))) return;
    std::wstring verbW(verb, verb + strlen(verb));
    CMINVOKECOMMANDINFOEX ici{};
    ici.lpVerb = verb;
    ici.lpVerbW = verbW.c_str();
    invoke(owner, cm, ici, dir);
}

// ---------------------------------------------------------------- file operations

namespace {

// A copy of the bytes, as a data object or the clipboard takes them; null if there is no room.
HGLOBAL globalCopy(const void* bytes, size_t size) {
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, size);
    void* p = h ? GlobalLock(h) : nullptr;
    if (!p) {
        if (h) GlobalFree(h);
        return nullptr;
    }
    CopyMemory(p, bytes, size);
    GlobalUnlock(h);
    return h;
}

}  // namespace

bool setData(IDataObject* data, UINT format, const void* bytes, size_t size) {
    FORMATETC fmt{CLIPFORMAT(format), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM med{};
    med.tymed = TYMED_HGLOBAL;
    med.hGlobal = globalCopy(bytes, size);
    if (!med.hGlobal) return false;
    if (SUCCEEDED(data->SetData(&fmt, &med, TRUE))) return true;
    ReleaseStgMedium(&med);
    return false;
}

bool copyToClipboard(HWND owner, const std::wstring& dir, const std::vector<Item>& items, bool cut) {
    Com<IDataObject> obj = shellObject<IDataObject>(owner, dir, items);
    if (!obj) return false;
    // Tells the paste target whether to move (cut) or copy; a copy also allows Paste shortcut.
    DWORD effect = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY | DROPEFFECT_LINK;
    setData(obj.get(), RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), &effect, sizeof(effect));
    return SUCCEEDED(OleSetClipboard(obj.get()));
}

bool pasteInto(HWND owner, const std::wstring& dir, bool shortcuts) {
    if (dir.empty()) return true;
    // Windows' paste tries again and again to open a clipboard another program holds open, on this thread, for a good
    // part of a second, and then does nothing without a word: asked once first, it says so at once (4.1, 4.4).
    if (!OpenClipboard(owner)) return false;
    CloseClipboard();
    // Same code path as Explorer's Paste (and Paste shortcut), with Windows' progress UI.
    invokeVerb(owner, backgroundMenu(owner, dir).get(), shortcuts ? "pastelink" : "paste", dir);
    return true;
}

namespace {
// The shell's answers for names that could be a device's, asked on the UI thread (App::refused). Not a local static:
// see typeCache.
std::unordered_map<std::wstring, bool> deviceAnswers;
}  // namespace

bool takenForDevice(const std::wstring& name) {
    // Asked with the name in the root of Windows' own drive, where no file of it needs to be: the shell's parse
    // refuses a device's name (ERROR_BAD_DEVICE) before it looks for the file. Which names those are depends on the
    // Windows version: Windows Server 2022's shell refuses "COM0", Windows 11's takes it.
    auto [at, fresh] = deviceAnswers.try_emplace(toLower(name), false);
    if (fresh) {
        wchar_t windows[MAX_PATH] = {};
        UINT n = GetSystemWindowsDirectoryW(windows, MAX_PATH);
        std::wstring root = n >= 3 && n < MAX_PATH ? std::wstring(windows, 3) : L"C:\\";
        PIDLIST_ABSOLUTE id = nullptr;
        at->second = SHParseDisplayName((root + name).c_str(), nullptr, &id, 0, nullptr) ==
                     HRESULT_FROM_WIN32(ERROR_BAD_DEVICE);
        CoTaskMemFree(id);
    }
    return at->second;
}

bool canPaste() {
    // Files, or items with no file path that Windows' Paste takes too: from inside a zip, on a phone, or attachments
    // another program offers as files.
    for (UINT format : {UINT(CF_HDROP), RegisterClipboardFormatW(CFSTR_SHELLIDLIST),
                        RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW)})
        if (IsClipboardFormatAvailable(format)) return true;
    return false;
}

// One IFileOperation: Windows shows progress, conflict and error dialogs, and records undo.
bool deleteItems(HWND owner, const std::wstring& dir, const std::vector<Item>& items, bool permanently) {
    Com<IDataObject> obj = shellObject<IDataObject>(owner, dir, items);
    Com<IFileOperation> op;
    if (!obj || FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(op.put()))))
        return false;
    // FOF_WANTNUKEWARNING always: Windows still asks before deleting what it cannot recycle (a share, a USB stick).
    DWORD flags = FOF_WANTNUKEWARNING | (permanently ? 0 : FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION);
    op->SetOwnerWindow(owner);
    op->SetOperationFlags(flags);
    BOOL aborted = FALSE;   // the user answered No or Cancel: nothing (or not everything) was done
    return SUCCEEDED(op->DeleteItems(obj.get())) && SUCCEEDED(op->PerformOperations()) &&
           !(SUCCEEDED(op->GetAnyOperationsAborted(&aborted)) && aborted);
}

std::optional<std::wstring> renameItem(HWND owner, const std::wstring& path, const std::wstring& newName) {
    Pidl pidl = pidlFromPath(path);
    Com<IShellFolder> parent;
    PCUITEMID_CHILD child = nullptr;
    if (!pidl || FAILED(SHBindToParent(pidl.get(), IID_PPV_ARGS(parent.put()), &child))) return std::nullopt;
    constexpr SHGDNF literal = SHGDN_INFOLDER | SHGDN_FORPARSING;   // as typed, whether Explorer hides extensions or not
    PITEMID_CHILD renamed = nullptr;
    if (FAILED(parent->SetNameOf(owner, child, newName.c_str(), literal, &renamed))) return std::nullopt;
    ChildPidl made(renamed);
    STRRET name{};
    wchar_t text[MAX_PATH];
    if (!made || FAILED(parent->GetDisplayNameOf(made.get(), literal, &name)) ||
        FAILED(StrRetToBufW(&name, made.get(), text, MAX_PATH)))
        return newName;   // the name asked for if Windows said nothing
    return text;
}

namespace {
// What a worker asks of Windows: no box, and NOASYNC, as it ends right after.
constexpr ULONG kFromWorker = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;

bool shellExecute(HWND owner, ULONG mask, const wchar_t* verb, const wchar_t* file, const wchar_t* args,
                  const wchar_t* dir) {
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof sei;
    sei.fMask = mask;
    sei.hwnd = owner;
    sei.lpVerb = verb;
    sei.lpFile = file;
    sei.lpParameters = args;
    sei.lpDirectory = dir;
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}
}  // namespace

bool startProgram(HWND owner, const std::wstring& lnk) {
    // On a disk of this PC's own: a server could hold the window here, and Windows checks what comes from one, as it
    // may what is on a disk image (a CD drive).
    auto local = [](const std::wstring& path) {
        UINT type = path.size() >= 3 && path[1] == L':' ? GetDriveTypeW(path.substr(0, 3).c_str()) : DRIVE_UNKNOWN;
        return type == DRIVE_FIXED || type == DRIVE_REMOVABLE;
    };
    // Marked as downloaded, which Windows checks before it opens a file, or no telling: any answer but "no such mark",
    // or a disk that holds no marks (FAT on a stick), where Windows finds none either.
    auto marked = [](const std::wstring& file) {
        if (GetFileAttributesW((file + L":Zone.Identifier").c_str()) != INVALID_FILE_ATTRIBUTES) return true;
        DWORD error = GetLastError();
        return error != ERROR_FILE_NOT_FOUND && error != ERROR_INVALID_NAME;
    };
    // The PC's rules on which programs may run are Windows' to keep. A name ending in a period or a blank would be read
    // as another shortcut (5.4).
    if (extensionOf(lnk) != L".lnk" || losesNameEnd(lnk) || !local(lnk) || marked(lnk) ||
        SHRestricted(REST_RESTRICTRUN) || SHRestricted(REST_DISALLOWRUN))
        return false;
    Com<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.put()))))
        return false;
    Com<IPersistFile> file = link.as<IPersistFile>();
    Com<IShellLinkDataList> data = link.as<IShellLinkDataList>();
    std::wstring program(32768, L'\0'), args(32768, L'\0'), work(32768, L'\0');
    DWORD flags = 0;
    int show = SW_SHOWNORMAL;
    WORD key = 0;
    if (!file || !data || FAILED(file->Load(lnk.c_str(), STGM_READ)) || FAILED(data->GetFlags(&flags)) ||
        link->GetPath(program.data(), int(program.size()), nullptr, 0) != S_OK ||
        FAILED(link->GetArguments(args.data(), int(args.size()))) ||
        FAILED(link->GetWorkingDirectory(work.data(), int(work.size()))) || FAILED(link->GetShowCmd(&show)) ||
        FAILED(link->GetHotkey(&key)))
        return false;
    program = program.c_str();
    std::wstring in = work[0] ? expandVars(work.c_str()) : parentPath(lnk);
    // Windows' own too: run as administrator, an installer's shortcut (Office's), a compatibility layer of the
    // shortcut's, a program in a file's stream ("x.txt:tool.exe"), a program or folder on no such disk, a program
    // marked as downloaded, and one with an App Paths entry whose folders Windows adds to its PATH.
    std::wstring appPath = L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\" + leafName(program);
    if ((flags & (SLDF_RUNAS_USER | SLDF_HAS_DARWINID | SLDF_RUN_WITH_SHIMLAYER)) || extensionOf(program) != L".exe" ||
        program.find(L':', 2) != std::wstring::npos || !local(program) || !local(in) || marked(program) ||
        SHGetValueW(HKEY_CURRENT_USER, appPath.c_str(), L"Path", nullptr, nullptr, nullptr) == ERROR_SUCCESS ||
        SHGetValueW(HKEY_LOCAL_MACHINE, appPath.c_str(), L"Path", nullptr, nullptr, nullptr) == ERROR_SUCCESS)
        return false;
    std::wstring line = L"\"" + program + L"\" " + expandVars(args.c_str());
    constexpr DWORD kHasMonitor = 0x400;   // hStdOutput holds the monitor to open on: Windows' flag, named in no header
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW | STARTF_TITLEISLINKNAME | kHasMonitor | (key ? STARTF_USEHOTKEY : 0);
    si.wShowWindow = WORD(show);
    si.lpTitle = const_cast<wchar_t*>(lnk.c_str());   // the shortcut, where a console finds its look
    si.hStdInput = reinterpret_cast<HANDLE>(UINT_PTR(key));   // where the hotkey goes
    si.hStdOutput = reinterpret_cast<HANDLE>(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST));   // the window's
    PROCESS_INFORMATION pi{};
    // A console of its own, and Windows' error boxes, which Qoqdir turns off for itself (main): as Windows starts it.
    if (!CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, FALSE,
                        CREATE_NEW_CONSOLE | CREATE_DEFAULT_ERROR_MODE, nullptr, in.c_str(), &si, &pi))
        return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

void openFile(HWND owner, const std::wstring& path) {
    // Windows shows its own "open with" / error dialog. It would open another item for a name that ends in a period or
    // a blank (5.4).
    if (!losesNameEnd(path)) shellExecute(owner, 0, nullptr, path.c_str(), nullptr, parentPath(path).c_str());
}

void openInExplorer(HWND owner, const std::wstring& dir, bool search) {
    // The folder in a search-ms: link is a part of a URL: UTF-8, everything but letters, digits and -_.~ as %XX
    // ("C%3A%5CUsers").
    std::wstring file = search ? L"search-ms:crumb=location:" : dir;
    if (search)
        for (unsigned char c : toUtf8(dir)) {
            if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') file += wchar_t(c);
            else file += L'%' + std::wstring{L"0123456789ABCDEF"[c >> 4], L"0123456789ABCDEF"[c & 15]};
        }
    shellExecute(owner, 0, search ? nullptr : L"explore", file.c_str(), nullptr, nullptr);
}

namespace {
// The full path App Paths gives for a program name ("chrome", "winword"), as the Run box finds one there, or ""
// for none. The key is the name with ".exe" when it carries no extension of its own.
std::wstring appPathProgram(const std::wstring& name) {
    std::wstring key = extensionOf(name).empty() ? name + L".exe" : name;
    wchar_t out[1024];
    DWORD n = DWORD(std::size(out));
    return SUCCEEDED(AssocQueryStringW(ASSOCF_OPEN_BYEXENAME, ASSOCSTR_EXECUTABLE, key.c_str(), nullptr, out, &n))
               ? out
               : L"";
}

// Whether a name a command hands Windows (its first word, or all of it) is a folder in `dir`, or a shortcut there to
// one: Windows would open that in Explorer (4.4). A path or a web address is no name there. On a worker, as `dir` may
// be on a server.
bool namesFolder(const std::wstring& dir, const std::wstring& name) {
    if (name.find_first_of(L"\\/:") != std::wstring::npos) return false;
    std::wstring path = joinPath(dir, name);
    std::optional<ShortcutTarget> target = shortcutTarget(path);
    return isDirectory(path) || (target && target->folder);
}
}  // namespace

// The full path a bare name typed in the address bar runs, found the way the Run box finds one: the PATH, then
// App Paths. Windows would also look in the folder shown, where a program of that name could be waiting (in
// Downloads, on a USB stick), so a program name found in neither place comes back as nothing and is not run from
// there (5.3). A path or a web address (it has a slash or colon), and a document name (an extension outside
// PATHEXT, "notes.txt"), stay as typed: a document still opens the folder shown's own.
std::optional<std::wstring> commandProgram(const std::wstring& name) {
    if (name.find_first_of(L"\\/:") != std::wstring::npos) return name;
    // Windows reads a name without its quotes, and without the spaces and periods at its end: "cmd.exe." would pass
    // for a document here, and be the folder's own cmd.exe there.
    if (name.find(L'"') != std::wstring::npos || name.ends_with(L' ') || name.ends_with(L'.')) return std::nullopt;
    std::wstring own = extensionOf(name);
    // The extensions programs have, each between semicolons; blanks round one don't count. Unset, empty or only blanks:
    // the usual four (an empty one would make "cmd.exe" a document, run from the folder shown).
    std::wstring listed = toLower(expandVars(L"%PATHEXT%")), exts = L";";
    for (size_t at = 0, end; at <= listed.size(); at = end + 1) {
        end = std::min(listed.find(L';', at), listed.size());
        std::wstring_view e = trimmed(std::wstring_view(listed).substr(at, end - at), L" \t");
        if (e.size() > 1 && e.front() == L'.') (exts += e) += L';';
    }
    if (exts.size() == 1) exts = L";.com;.exe;.bat;.cmd;";
    if (!own.empty() && exts.find(L';' + own + L';') == std::wstring::npos) return name;   // a document, not a program
    // Folder by folder along the PATH, each tried with every extension, as cmd and the Run box go: a .cmd early on the
    // PATH wins over an .exe of that name further on.
    std::wstring path = expandVars(L"%PATH%"), found(32768, L'\0');
    for (size_t from = 0, semi; from <= path.size(); from = semi + 1) {
        semi = std::min(path.find(L';', from), path.size());
        std::wstring dir = path.substr(from, semi - from);
        if (dir.size() >= 2 && dir.front() == L'"' && dir.back() == L'"') dir = dir.substr(1, dir.size() - 2);
        if (dir.empty()) continue;
        for (size_t at = 0, end; (end = exts.find(L';', at)) != std::wstring::npos; at = end + 1) {
            std::wstring ext = exts.substr(at, end - at);
            if (ext.empty() || (!own.empty() && ext != own)) continue;
            DWORD n = SearchPathW(dir.c_str(), name.c_str(), ext.c_str(), DWORD(found.size()), found.data(), nullptr);
            if (n > 0 && n < found.size()) return found.substr(0, n);
        }
    }
    std::wstring app = appPathProgram(name);
    if (!app.empty()) return app;
    // A web address that ends as a program's name does ("www.example.com"): with its scheme put in front, as the Run
    // box reads it, it is no file's name in the folder shown.
    wchar_t url[2084];   // the longest a web address gets
    DWORD size = ARRAYSIZE(url);
    if (UrlApplySchemeW(name.c_str(), url, &size, URL_APPLY_GUESSSCHEME) == S_OK) return url;
    return std::nullopt;   // on neither PATH nor App Paths: not the folder shown's own file (5.3)
}

bool runCommand(HWND owner, const std::wstring& typed, const std::wstring& workDir) {
    // Blanks around what was typed are no part of it, and nor is one pair of quotes around all of it, as around a
    // path. Quotes anywhere else stay: commandProgram finds such a name nowhere.
    std::wstring_view all = trimmed(typed, L" \t");
    bool quoted = all.size() > 1 && all.front() == L'"' && all.find(L'"', 1) == all.size() - 1;   // one name, then
    if (quoted) all = trimmed(all.substr(1, all.size() - 2), L" \t");
    std::wstring command(all);
    const wchar_t* dir = workDir.empty() ? nullptr : workDir.c_str();
    auto run = [&](std::optional<std::wstring> file, const wchar_t* args) {
        // A program name on neither PATH nor App Paths is never run from the folder (5.3), nor is a folder there or a
        // shortcut to one, which Windows would open in Explorer (4.4).
        if (!file || namesFolder(workDir, *file)) return false;
        return shellExecute(owner, kFromWorker, nullptr, file->c_str(), args, dir);
    };
    // "notepad file.txt": a first word that names something is that, with the rest as its arguments: a program on the
    // PATH, or a document that opens. Only else is all of the line one name in the folder shown ("my notes.txt",
    // "v1.2 notes.txt"), and never one with a folder in it: Windows looks there first and adds .exe, so "tool sub\x"
    // would run a "<folder>\tool sub\x.exe" put there (5.3). A web address is one, blanks and all ("...?q=a b").
    size_t space = command.find(L' ');
    if (space != std::wstring::npos && !quoted && !PathIsURLW(command.c_str())) {
        std::wstring first = command.substr(0, space);
        std::optional<std::wstring> program = commandProgram(first);
        if (program && run(program, command.c_str() + space + 1)) return true;
        // A program found by its name that did not start (a no to Windows' question for it) ends it there too.
        if ((program && *program != first) || command.find_first_of(L"\\/") != std::wstring::npos) return false;
    }
    return run(commandProgram(command), nullptr);
}

Ran runFilled(HWND owner, const std::wstring& line, const std::wstring& workDir, int plain) {
    size_t space = line.find(L' ');   // fillCodes puts one between the words
    std::optional<std::wstring> program = commandProgram(line.substr(0, space));
    if (!program || namesFolder(workDir, *program)) return Ran::no;   // as in runCommand (4.4, 5.3)
    if (plain < shellOf(*program)) return Ran::shell;
    const wchar_t* args = space == line.npos ? nullptr : line.c_str() + space + 1;
    const wchar_t* dir = workDir.empty() ? nullptr : workDir.c_str();
    return shellExecute(owner, kFromWorker, nullptr, program->c_str(), args, dir) ? Ran::yes : Ran::no;
}

std::optional<Terminal> terminalProgram() {
    if (std::optional<std::wstring> wt = commandProgram(L"wt")) return Terminal{*wt, L"-d ."};   // "." is its folder
    if (std::optional<std::wstring> cmd = commandProgram(L"cmd")) return Terminal{*cmd, L""};
    return std::nullopt;
}

bool startTerminal(HWND owner, const Terminal& terminal, const std::wstring& dir) {
    const wchar_t* args = terminal.args.empty() ? nullptr : terminal.args.c_str();
    return shellExecute(owner, kFromWorker, nullptr, terminal.program.c_str(), args, dir.c_str());
}

bool copyText(HWND owner, const std::wstring& text) {
    HGLOBAL h = globalCopy(text.c_str(), (text.size() + 1) * sizeof(wchar_t));
    if (!h) return false;
    bool ok = OpenClipboard(owner);   // another program can hold it for a moment: then it fails, as Ctrl+C would
    if (ok) {
        ok = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, h);
        CloseClipboard();
    }
    if (!ok) GlobalFree(h);   // once set, the clipboard owns it
    return ok;
}

void dragOut(HWND owner, const std::wstring& dir, const std::vector<Item>& items) {
    Com<IDataObject> obj = shellObject<IDataObject>(owner, dir, items);
    if (!obj) return;
    // A drive of This PC's can be copied or linked to, as Explorer drags one, never moved: Windows gives a drive no
    // SFGAO_CANMOVE, and a drop would offer to move all of it.
    DWORD allowed = DROPEFFECT_COPY | DROPEFFECT_LINK | (dir.empty() ? 0 : DROPEFFECT_MOVE);
    DWORD effect = 0;
    SHDoDragDrop(owner, obj.get(), nullptr, allowed, &effect);
}

// ---------------------------------------------------------------- shortcuts

std::optional<ShortcutTarget> shortcutTarget(const std::wstring& lnkPath) {
    // Read by its plain path, a shortcut in a folder whose name ends in a period or a blank would be another one (5.4).
    if (extensionOf(lnkPath) != L".lnk" || losesNameEnd(lnkPath)) return std::nullopt;
    Com<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.put()))))
        return std::nullopt;
    Com<IPersistFile> file = link.as<IPersistFile>();
    if (!file || FAILED(file->Load(lnkPath.c_str(), STGM_READ))) return std::nullopt;
    std::wstring target(32768, L'\0');   // not MAX_PATH: a folder deep in a network share has a longer path
    WIN32_FIND_DATAW stored{};            // the target as it was when the shortcut was made
    if (link->GetPath(target.data(), int(target.size()), &stored, 0) == S_OK && target[0]) {
        bool folder = (stored.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        target.resize(target.find(L'\0'));
        // A target on a drive letter that is gone (a flash drive that came back under another letter) is looked for
        // where the shortcut says it is relative to itself: Windows stores that for one made on the target's drive.
        // No search, no box, and no disk is asked: a drive that is there is left to the loader, since a sleeping
        // disk or a server that is off would freeze the UI thread (a drag over the tree asks here).
        bool onDrive = target.size() >= 3 && target[1] == L':';
        if (onDrive && GetDriveTypeW(target.substr(0, 3).c_str()) == DRIVE_NO_ROOT_DIR &&
            link->Resolve(nullptr, SLR_NO_UI | SLR_NOSEARCH | SLR_NOTRACK | SLR_NOLINKINFO | SLR_NOUPDATE) == S_OK) {
            std::wstring found(32768, L'\0');
            if (link->GetPath(found.data(), int(found.size()), nullptr, 0) == S_OK) target = found.c_str();
        }
        return ShortcutTarget{normalizePath(target), folder};
    }
    // No path: This PC is the one such target this app can show itself (as ""); Windows opens the rest.
    PIDLIST_ABSOLUTE p = nullptr;
    if (FAILED(link->GetIDList(&p)) || !p) return std::nullopt;
    Pidl pidl(p), pc = pidlFromPath(L"");
    if (!pc || !ILIsEqual(pidl.get(), pc.get())) return std::nullopt;
    return ShortcutTarget{L"", true};
}

namespace {
// A shortcut to `folder` ("" for This PC) at `lnk`, made from the path and find data that say "folder": the
// shortcut then says so too, even for a folder that can't be reached now.
bool writeFolderShortcut(const std::wstring& lnk, const std::wstring& folder) {
    if (losesNameEnd(folder)) return false;   // it would lead to another folder, or none (5.4)
    if (lnk.size() >= MAX_PATH) return false;   // Save would cut a longer path short and write under the cut name
    Com<IFileSystemBindData> known;
    Com<IBindCtx> bind = findDataBind(known);
    WIN32_FIND_DATAW fd{};
    fd.dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY;
    leafName(folder).copy(fd.cFileName, MAX_PATH - 1);
    if (bind) known->SetFindData(&fd);
    PIDLIST_ABSOLUTE p = nullptr;
    if (!folder.empty() && bind) SHParseDisplayName(folder.c_str(), bind.get(), &p, 0, nullptr);
    Pidl pidl = folder.empty() ? pidlFromPath(folder) : Pidl(p);
    Com<IShellLinkW> link;
    Com<IPersistFile> file;
    return pidl &&
           SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.put()))) &&
           SUCCEEDED(link->SetIDList(pidl.get())) && (file = link.as<IPersistFile>()) &&
           SUCCEEDED(file->Save(lnk.c_str(), TRUE));
}

// The shortcut's file name for a folder: its display name, without what a file name can't hold.
std::wstring shortcutName(const std::wstring& folder) {
    std::wstring name = displayName(folder);
    std::erase_if(name, [](wchar_t c) { return std::wstring_view(L"\\/:*?\"<>|").find(c) != std::wstring_view::npos; });
    return name + L".lnk";
}
}  // namespace

// A name can't hold a backslash, so the folder goes into it as a number: FNV-1a of its full path in lower case.
std::wstring tabSaveLock(const std::wstring& tabsDir) {
    uint64_t hash = 14695981039346656037ull;
    for (wchar_t c : toLower(normalizePath(tabsDir))) hash = (hash ^ c) * 1099511628211ull;
    std::wstring name = L"Local\\qoqdir-tabs-";
    for (int bits = 60; bits >= 0; bits -= 4) name += L"0123456789abcdef"[(hash >> bits) & 15];
    return name;
}

namespace {
// One save of a Tabs folder at a time, in every window: closing one saves here and now while Ctrl+S's worker, its
// own or another window's, may still be writing (a folder on a server that is off is slow), and the two would leave
// a mix of both sets, or neither. The later one waits and wins, and Ctrl+O reads only between saves. The windows are
// processes of their own, so the lock is a named mutex; one a window that stopped still held is free again
// (WAIT_ABANDONED). Held for this object's life, if it came within waitMs.
struct TabsLock {
    HANDLE lock;
    bool held;
    TabsLock(const std::wstring& dir, DWORD waitMs)
        : lock(CreateMutexW(nullptr, FALSE, tabSaveLock(dir).c_str())),
          held(lock && WaitForSingleObject(lock, waitMs) != WAIT_TIMEOUT) {}
    ~TabsLock() {
        if (held) ReleaseMutex(lock);
        if (lock) CloseHandle(lock);
    }
};
}  // namespace

bool saveFolderShortcuts(const std::wstring& dir, const std::vector<std::wstring>& folders, bool ask, DWORD waitMs) {
    TabsLock saving(dir, waitMs);
    if (saving.lock && !saving.held) return false;   // another save is still writing there
    // Asked while the lock is held, so that a save asked for later still waits for this one, but for 3 s at most: one
    // stuck writing to a server that is off would hold it, and the close's save waiting for it, for Windows' timeout.
    if (ask) {
        std::vector<std::wstring> asked = folders;
        asked.push_back(dir);
        if (!unanswered(asked, 3000).empty()) return false;
    }
    CreateDirectoryW(dir.c_str(), nullptr);   // fails harmlessly if it exists
    // What a save cut short left goes first: no later save would write over its ".new" shortcuts.
    for (const Item& it : listFolder(dir, true).items)
        if (!it.isDir() && toLower(it.name).ends_with(L".lnk.new")) DeleteFileW(joinPath(dir, it.name).c_str());
    // The new set is written first, each shortcut with ".new" after its name (so no shortcut's name), and takes the
    // old one's place only once all of it is there: a write that fails, or a save cut short (a shutdown doesn't wait
    // for Ctrl+S's worker), leaves the set saved before (5.7).
    std::vector<std::wstring> lnks;
    bool ok = true;
    for (size_t i = 0; i < folders.size() && ok; ++i) {
        lnks.push_back(joinPath(dir, digits(i + 1) + L" " + shortcutName(folders[i])));
        ok = writeFolderShortcut(lnks.back() + L".new", folders[i]);
    }
    // An old shortcut that can't go (read-only) is found before any goes: the save then writes nothing, rather than
    // leave both sets, or half the old one, behind (5.7).
    Listing old = listFolder(dir, true);
    auto isLink = [](const Item& it) { return !it.isDir() && extensionOf(it.name) == L".lnk"; };
    auto stuck = [&](const Item& it) { return isLink(it) && (it.attrs & FILE_ATTRIBUTE_READONLY); };
    if (!ok || std::ranges::any_of(old.items, stuck)) {
        for (const std::wstring& lnk : lnks) DeleteFileW((lnk + L".new").c_str());
        return false;
    }
    for (const Item& it : old.items)
        if (isLink(it)) ok &= DeleteFileW(joinPath(dir, it.name).c_str()) != 0;
    for (const std::wstring& lnk : lnks)
        ok &= MoveFileExW((lnk + L".new").c_str(), lnk.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    return ok;
}

bool bookmarkFolder(const std::wstring& dir, const std::wstring& folder) {
    // The shortcut's name comes from the folder's display name, so two folders can want the same one (D:\work\logs
    // and E:\logs both "logs.lnk"). Keep an existing one that already points here (bookmarking again), but give a
    // different folder the next free "name (2).lnk", as New folder numbers a clash, rather than claim it did.
    std::wstring base = shortcutName(folder);   // "<name>.lnk"
    std::wstring stem = base.substr(0, base.size() - 4);
    for (int n = 1; n <= 99; ++n) {
        std::wstring lnk = joinPath(dir, n == 1 ? base : stem + L" (" + digits(n) + L").lnk");
        // The name is taken before the shortcut is written, which can wait on the folder's server for 10 s and more:
        // a bookmark of another folder with that name meanwhile, from this window or another, takes the next one
        // instead of being written over.
        HANDLE reserved =
            CreateFileW(lnk.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (reserved != INVALID_HANDLE_VALUE) {
            CloseHandle(reserved);
            if (writeFolderShortcut(lnk, folder)) return true;
            DeleteFileW(lnk.c_str());
            return false;
        }
        if (!exists(lnk)) return false;   // nothing there, yet it can't be made
        std::optional<ShortcutTarget> target = shortcutTarget(lnk);
        if (target && target->folder && samePath(target->path, folder)) return true;   // already bookmarked
    }
    return false;
}

std::vector<std::wstring> savedFolders(const std::wstring& dir) {
    TabsLock reading(dir, INFINITE);   // not halfway through a save: the old set gone, the new not yet in place (5.7)
    Listing listing = listFolder(dir, true);
    sortItems(listing.items, SortKey::Name, true);
    std::vector<std::wstring> folders;
    for (const Item& it : listing.items) {
        std::optional<ShortcutTarget> target = shortcutTarget(joinPath(dir, it.name));
        if (target && target->folder) folders.push_back(target->path);
    }
    return folders;
}

// ---------------------------------------------------------------- background work

namespace {
DWORD WINAPI worker(void* job) {
    std::unique_ptr<std::function<void()>> work(static_cast<std::function<void()>*>(job));
    ULONG guard = 64 * 1024;   // room for the crash log if this worker overflows its stack (as the main thread has)
    SetThreadStackGuarantee(&guard);
    HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    (*work)();
    if (SUCCEEDED(co)) CoUninitialize();
    return 0;
}

// What post() handed over that no window procedure has taken yet, with its message, under Windows' own lock (a
// std::mutex links winpthreads in). Never freed: a worker can post while the process ends, after static objects go.
SRWLOCK g_handedLock = SRWLOCK_INIT;
auto& g_handed = *new std::vector<std::pair<UINT, const void*>>;
}  // namespace

// A Windows thread, not a std::thread: that goes through winpthreads, which kept a handle for each detached thread
// in its mingw-w64 14 builds (4.10).
void inBackground(std::function<void()> work) {
    auto job = std::make_unique<std::function<void()>>(std::move(work));
    HANDLE t = CreateThread(nullptr, 0, worker, job.get(), 0, nullptr);
    if (!t) abort();   // as std::thread did (no exceptions): the reply its caller waits for would never come
    job.release();   // the worker owns it now
    CloseHandle(t);
}

bool postObject(HWND window, UINT msg, WPARAM wp, const void* object) {
    AcquireSRWLockExclusive(&g_handedLock);
    g_handed.emplace_back(msg, object);   // before the message can arrive
    ReleaseSRWLockExclusive(&g_handedLock);
    // Not posted (the window is gone): taken back, it is the caller's to free.
    return PostMessageW(window, msg, wp, reinterpret_cast<LPARAM>(object)) ||
           !taken(msg, reinterpret_cast<LPARAM>(object));
}

bool taken(UINT msg, LPARAM lp) {
    AcquireSRWLockExclusive(&g_handedLock);
    auto it = std::find(g_handed.begin(), g_handed.end(), std::pair{msg, reinterpret_cast<const void*>(lp)});
    bool found = it != g_handed.end();
    if (found) g_handed.erase(it);
    ReleaseSRWLockExclusive(&g_handedLock);
    return found;
}

std::vector<std::wstring> unanswered(const std::vector<std::wstring>& paths, DWORD ms) {
    // What the workers share with the caller, kept by whichever ends last: one waiting on a server outlives this call.
    struct Asking {
        std::vector<std::wstring> paths;
        std::unique_ptr<std::atomic<bool>[]> back;   // each path's worker has come back
        std::atomic<size_t> left = 0;
        HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ~Asking() {
            if (done) CloseHandle(done);
        }
    };
    auto asking = std::make_shared<Asking>();
    for (const std::wstring& p : paths)
        if (!p.empty() && !onLocalDrive(p) && std::ranges::find(asking->paths, p) == asking->paths.end())
            asking->paths.push_back(p);
    size_t n = asking->paths.size();
    if (n == 0) return {};
    asking->back = std::make_unique<std::atomic<bool>[]>(n);
    asking->left = n;
    for (size_t i = 0; i < n; ++i)
        inBackground([asking, i] {
            GetFileAttributesW(asking->paths[i].c_str());   // found or not, an answer
            asking->back[i] = true;
            if (--asking->left == 0) SetEvent(asking->done);
        });
    WaitForSingleObject(asking->done, ms);
    std::vector<std::wstring> late;
    for (size_t i = 0; i < n; ++i)
        if (!asking->back[i]) late.push_back(asking->paths[i]);
    return late;
}

// ---------------------------------------------------------------- folder watch

namespace {
ULONG watch(HWND owner, UINT msg, const std::wstring& dir, LONG events) {
    Pidl pidl = pidlFromPath(dir);
    if (!pidl) return 0;
    SHChangeNotifyEntry entry{pidl.get(), FALSE};
    return SHChangeNotifyRegister(owner, SHCNRF_ShellLevel | SHCNRF_InterruptLevel | SHCNRF_NewDelivery, events,
                                  msg, 1, &entry);
}
}  // namespace

FolderWatch::FolderWatch(HWND owner, UINT msg, const std::wstring& dir) : msg_(msg) {
    ids_[0] = watch(owner, msg, dir,
                    SHCNE_CREATE | SHCNE_DELETE | SHCNE_MKDIR | SHCNE_RMDIR | SHCNE_RENAMEITEM | SHCNE_RENAMEFOLDER |
                        SHCNE_UPDATEITEM | SHCNE_UPDATEDIR | SHCNE_ATTRIBUTES | SHCNE_DRIVEADD | SHCNE_DRIVEREMOVED |
                        SHCNE_MEDIAINSERTED | SHCNE_MEDIAREMOVED);
    if (!dir.empty())
        ids_[1] = watch(owner, msg, parentPath(dir),
                        SHCNE_RMDIR | SHCNE_RENAMEFOLDER | SHCNE_DRIVEREMOVED | SHCNE_MEDIAREMOVED);
    if (ids_[0]) dir_ = dir;
}

FolderWatch::~FolderWatch() {
    for (ULONG id : ids_)
        if (id) SHChangeNotifyDeregister(id);
}

FolderWatch& FolderWatch::operator=(FolderWatch&& o) noexcept {
    std::swap(ids_, o.ids_);
    std::swap(msg_, o.msg_);
    std::swap(dir_, o.dir_);
    return *this;
}

std::wstring acknowledgeChange(WPARAM wp, LPARAM lp) {
    PIDLIST_ABSOLUTE* items = nullptr;
    HANDLE lock = SHChangeNotification_Lock(reinterpret_cast<HANDLE>(wp), DWORD(lp), &items, nullptr);
    std::wstring path(32768, L'\0');   // read from the item IDs alone, asking no disk or server
    if (!lock || !items || !items[0] || !SHGetPathFromIDListEx(items[0], path.data(), DWORD(path.size()), GPFIDL_DEFAULT))
        path[0] = 0;
    if (lock) SHChangeNotification_Unlock(lock);
    return path.c_str();
}

// ---------------------------------------------------------------- drag and drop

bool onLocalDrive(const std::wstring& path) {
    return path.size() >= 3 && path[1] == L':' && GetDriveTypeW(path.substr(0, 3).c_str()) != DRIVE_REMOTE;
}

std::optional<std::wstring> dropFolderOf(std::wstring path, bool shortcut) {
    if (shortcut) {
        std::optional<ShortcutTarget> target = onLocalDrive(path) ? shortcutTarget(path) : std::nullopt;
        if (!target || !target->folder) return std::nullopt;
        path = target->path;
        // A shortcut still says folder when its folder is gone: only looking tells, which costs no more than the drop
        // target does, as it reads that folder next. On the network the server is asked by a worker first.
        if (onLocalDrive(path) && !isDirectory(path)) return std::nullopt;
    }
    return path.empty() ? std::nullopt : std::optional(path);   // "": This PC
}

namespace {

// The paths of the files a drag carries, read once as it enters. None for items without one (from a zip folder or a
// phone), and none for a drag that can only make shortcuts: a shortcut may go anywhere.
std::vector<std::wstring> draggedPaths(IDataObject* data, DWORD allowed) {
    std::vector<std::wstring> paths;
    FORMATETC fmt{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM med{};
    if (!data || !(allowed & (DROPEFFECT_COPY | DROPEFFECT_MOVE)) || FAILED(data->GetData(&fmt, &med))) return paths;
    // The names one after another, read straight (DragQueryFileW(i) starts from the first name each time), and no
    // further than the memory goes: another program wrote them.
    size_t size = GlobalSize(med.hGlobal);
    if (auto* drop = size > sizeof(DROPFILES) ? static_cast<const char*>(GlobalLock(med.hGlobal)) : nullptr) {
        auto* files = reinterpret_cast<const DROPFILES*>(drop);
        if (files->pFiles < size) {
            const char* list = drop + files->pFiles;
            size_t bytes = size - files->pFiles;
            // An older program's drag has them in ANSI, in the code page: made UTF-16 in one go, nuls and all.
            std::wstring ansi;
            if (!files->fWide) {
                int n = int(std::min(bytes, size_t(0x7FFFFFFF)));
                ansi.resize(size_t(std::max(MultiByteToWideChar(CP_ACP, 0, list, n, nullptr, 0), 0)));
                MultiByteToWideChar(CP_ACP, 0, list, n, ansi.data(), int(ansi.size()));
            }
            const wchar_t* p = files->fWide ? reinterpret_cast<const wchar_t*>(list) : ansi.data();
            const wchar_t* end = p + (files->fWide ? bytes / sizeof(wchar_t) : ansi.size());
            for (const wchar_t* name = p; p < end; name = ++p) {
                while (p < end && *p) ++p;
                if (p == end || p == name) break;   // cut short, or the empty name that ends the list
                paths.push_back(normalizePath(asNamed(std::wstring(name, p))));   // "report." stays itself (5.4)
            }
        }
        GlobalUnlock(med.hGlobal);
    }
    ReleaseStgMedium(&med);
    return paths;
}

class DropTarget final : public Unknown<IDropTarget> {
public:
    DropTarget(HWND owner, DropTargetFn target) : owner_(owner), target_(std::move(target)) {
        CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(helper_.put()));
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override {
        if (data) data->AddRef();
        *data_.put() = data;
        DWORD allowed = *effect;
        dragged_ = draggedPaths(data, allowed);
        if (!aim(keys, pt, effect)) *effect = DROPEFFECT_NONE;   // still no folder (each drag starts with none)
        describe(asks(keys, allowed), *effect);
        POINT p{pt.x, pt.y};
        if (helper_) helper_->DragEnter(owner_, data, &p, *effect);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL pt, DWORD* effect) override {
        bool ask = asks(keys, *effect);
        if (!ask) clearTip();   // ours goes first: the folder puts its own
        // Over a new folder, aim() has already asked it; otherwise the same folder decides again.
        if (!aim(keys, pt, effect) && (!folder_ || FAILED(folder_->DragOver(dropKeys(keys, *effect), pt, effect))))
            *effect = DROPEFFECT_NONE;
        describe(ask, *effect);
        POINT p{pt.x, pt.y};
        if (helper_) helper_->DragOver(&p, *effect);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        if (helper_) helper_->DragLeave();
        finish();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override {
        POINT p{pt.x, pt.y};
        if (helper_) helper_->Drop(data, &p, *effect);
        Com<IDropTarget> folder = std::exchange(folder_, {});   // it gets the drop, not a DragLeave
        if (!folder || FAILED(folder->Drop(data, dropKeys(keys, *effect), pt, effect))) *effect = DROPEFFECT_NONE;
        // Only then is the drag over (e.g. remove highlights): Windows' menu (Copy here, Move here...) names no folder,
        // so the row, node or tab it goes to stays lit while that asks (5.8).
        finish();
        return S_OK;
    }

private:
    // Aims the drop at the folder under the cursor; true if it changed (that folder has been told already).
    bool aim(DWORD keys, POINTL pt, DWORD* effect) {
        POINT p{pt.x, pt.y};
        std::optional<std::wstring> dir = target_(&p, dragged_);
        // The same folder as at the last move changes nothing, and dropBack walks all the paths dragged: with
        // 10,000, once for every move of the mouse was too slow.
        if (dir == asked_) return false;
        asked_ = dir;
        if (dir && dropBack(*dir, dragged_)) dir.reset();   // never back where the files are, whoever asks (4.8)
        if (dir == dir_) return false;
        if (folder_) folder_->DragLeave();
        folder_.reset();
        dir_ = dir;
        if (dir) folder_ = shellObject<IDropTarget>(owner_, *dir);
        // A plain drag that could move files reaches the folder as a right-button drag: Windows asks (5.8).
        if (folder_ && FAILED(folder_->DragEnter(data_.get(), dropKeys(keys, *effect), pt, effect))) folder_.reset();
        if (!folder_) *effect = DROPEFFECT_NONE;
        return true;
    }
    void finish() {
        target_(nullptr, {});
        if (folder_) folder_->DragLeave();
        folder_.reset();
        asked_.reset();
        dir_.reset();
        clearTip();
        data_.reset();
        dragged_.clear();
    }

    // A drop with these keys asks with Windows' menu, and could move the files: a plain drag passed on as a
    // right-button one (dropKeys), or a right-drag (5.8).
    static bool asks(DWORD keys, DWORD allowed) {
        return (dropKeys(keys, allowed) & MK_RBUTTON) && (allowed & DROPEFFECT_MOVE);
    }
    // While a drop would ask, the drag's tip says "Copy or move to" its folder, not the folder's own "Move to", and
    // shows no icon: none of Windows' icons says that a menu comes (5.8).
    void describe(bool ask, DWORD effect) {
        if (folder_ && dir_ && effect != DROPEFFECT_NONE && ask)
            setTip(DROPIMAGE_NOIMAGE, L"Copy or move to %1", displayName(*dir_));
        else
            clearTip();
    }
    void clearTip() {   // takes ours away, so the folder's own shows again
        if (described_) setTip(DROPIMAGE_INVALID);
    }
    // Puts a tip in the drag's data for its image to show; DROPIMAGE_INVALID takes ours away.
    void setTip(DROPIMAGETYPE type, const wchar_t* message = L"", const std::wstring& insert = L"") {
        DROPDESCRIPTION tip{};
        tip.type = type;
        lstrcpynW(tip.szMessage, message, MAX_PATH);
        lstrcpynW(tip.szInsert, insert.c_str(), MAX_PATH);
        UINT format = RegisterClipboardFormatW(CFSTR_DROPDESCRIPTION);
        described_ = data_ && setData(data_.get(), format, &tip, sizeof(tip)) && type != DROPIMAGE_INVALID;
    }

    HWND owner_;
    DropTargetFn target_;
    Com<IDataObject> data_;
    std::vector<std::wstring> dragged_;   // the paths of the files it carries (draggedPaths)
    std::optional<std::wstring> asked_;   // the folder target_ gave last, before dropBack (aim)
    std::optional<std::wstring> dir_;     // the folder the drop currently goes to
    Com<IDropTarget> folder_;             // and its shell drop target
    Com<IDropTargetHelper> helper_;
    bool described_ = false;              // the drag's tip is ours (describe)
};

}  // namespace

Com<IDropTarget> newDropTarget(HWND owner, DropTargetFn target) {
    return Com<IDropTarget>::adopt(new DropTarget(owner, std::move(target)));
}

namespace {
class TextDrop final : public Unknown<IDropTarget> {
public:
    explicit TextDrop(std::function<void(const std::wstring&)> take) : take_(std::move(take)) {}
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override {
        takes_ = data && data->QueryGetData(&text_) == S_OK;
        return DragOver(keys, pt, effect);
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override {
        *effect = takes_ ? *effect & DROPEFFECT_COPY : DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        STGMEDIUM med{};
        *effect = DROPEFFECT_NONE;
        if (!data || FAILED(data->GetData(&text_, &med))) return S_OK;
        if (auto* p = static_cast<const wchar_t*>(GlobalLock(med.hGlobal))) {
            size_t size = GlobalSize(med.hGlobal) / sizeof(wchar_t), end = 0;   // no further than the memory goes
            while (end < size && p[end] && p[end] != L'\r' && p[end] != L'\n') ++end;
            take_(std::wstring(p, end));
            GlobalUnlock(med.hGlobal);
            *effect = DROPEFFECT_COPY;
        }
        ReleaseStgMedium(&med);
        return S_OK;
    }

private:
    std::function<void(const std::wstring&)> take_;
    FORMATETC text_{CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    bool takes_ = false;   // the drag over it carries text
};
}  // namespace

Com<IDropTarget> newTextDrop(std::function<void(const std::wstring&)> take) {
    return Com<IDropTarget>::adopt(new TextDrop(std::move(take)));
}

// ---------------------------------------------------------------- picked items (5.13)

std::vector<Pidl> itemIds(IDataObject* data, std::vector<std::wstring>& names) {
    std::vector<Pidl> ids;
    Com<IShellItemArray> items;
    DWORD count = 0;
    if (!data || FAILED(SHCreateShellItemArrayFromDataObject(data, IID_PPV_ARGS(items.put()))) ||
        FAILED(items->GetCount(&count)))
        return ids;
    for (DWORD i = 0; i < count; ++i) {
        Com<IShellItem> item;
        PIDLIST_ABSOLUTE id = nullptr;
        PWSTR name = nullptr;
        if (FAILED(items->GetItemAt(i, item.put())) || FAILED(SHGetIDListFromObject(item.get(), &id))) continue;
        ids.emplace_back(id);
        names.emplace_back(SUCCEEDED(item->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &name)) && name ? name : L"");
        CoTaskMemFree(name);
    }
    return ids;
}

namespace {
// The items, from wherever each is, as one array: made from their IDs, it asks no disk or server.
Com<IShellItemArray> itemArray(const std::vector<PCIDLIST_ABSOLUTE>& ids) {
    Com<IShellItemArray> items;
    if (!ids.empty())   // only read: MinGW's header leaves out the const of Windows' own
        SHCreateShellItemArrayFromIDLists(UINT(ids.size()), const_cast<PCIDLIST_ABSOLUTE*>(ids.data()), items.put());
    return items;
}
}  // namespace

bool putItems(HWND owner, const std::vector<PCIDLIST_ABSOLUTE>& ids, const std::wstring& dir, bool move) {
    Com<IShellItemArray> items = itemArray(ids);
    Pidl at = pidlFromPath(dir);
    Com<IShellItem> to;
    Com<IFileOperation> op;
    if (!items || !at || FAILED(SHCreateItemFromIDList(at.get(), IID_PPV_ARGS(to.put()))) ||
        FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(op.put()))))
        return false;
    op->SetOwnerWindow(owner);
    op->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR);
    BOOL aborted = FALSE;
    HRESULT put = move ? op->MoveItems(items.get(), to.get()) : op->CopyItems(items.get(), to.get());
    return SUCCEEDED(put) && SUCCEEDED(op->PerformOperations()) &&
           !(SUCCEEDED(op->GetAnyOperationsAborted(&aborted)) && aborted);
}

__CRT_UUID_DECL(IRichEditOleCallback, 0x00020D03, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46)   // richole.h gives it none

namespace {
class NoteAsks final : public Unknown<IRichEditOleCallback> {
public:
    explicit NoteAsks(HWND notes) : notes_(notes) {}
    HRESULT STDMETHODCALLTYPE GetNewStorage(LPSTORAGE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetInPlaceContext(LPOLEINPLACEFRAME*, LPOLEINPLACEUIWINDOW*, LPOLEINPLACEFRAMEINFO) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ShowContainerUI(WINBOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryInsertObject(LPCLSID, LPSTORAGE, LONG) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DeleteObject(LPOLEOBJECT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ContextSensitiveHelp(WINBOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetClipboardData(CHARRANGE*, DWORD, LPDATAOBJECT*) override { return E_NOTIMPL; }
    // Files dragged onto the box, or copied and pasted into it, are taken here: asked first whether they would be,
    // then, with the caret where they go, to do it. Text is the box's own to take, and notes that can only be read
    // take nothing.
    HRESULT STDMETHODCALLTYPE QueryAcceptData(LPDATAOBJECT data, CLIPFORMAT*, DWORD, WINBOOL really, HGLOBAL) override {
        std::wstring lines;
        if (!readOnly())
            for (const std::wstring& path : draggedPaths(data, DROPEFFECT_COPY)) lines += path + L"\r\n";
        if (lines.empty()) return S_OK;
        if (really) {
            // A line each: after text in a line, they start a new one.
            DWORD at = 0;
            wchar_t before[2] = {};
            SendMessageW(notes_, EM_GETSEL, reinterpret_cast<WPARAM>(&at), 0);
            TEXTRANGEW range{{LONG(at) - 1, LONG(at)}, before};
            if (at && SendMessageW(notes_, EM_GETTEXTRANGE, 0, reinterpret_cast<LPARAM>(&range)) && before[0] != L'\r')
                lines.insert(0, L"\r\n");
            SendMessageW(notes_, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(lines.c_str()));
        }
        return S_FALSE;   // taken here, not by the box
    }
    // Always a copy. A dropped file is only read: after a "move", the program it came from would delete it. And
    // dragged text stays where it was, in the notes and in another program alike.
    HRESULT STDMETHODCALLTYPE GetDragDropEffect(WINBOOL drag, DWORD, LPDWORD effect) override {
        *effect = drag || (*effect & DROPEFFECT_COPY) ? DROPEFFECT_COPY : *effect & DROPEFFECT_LINK;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetContextMenu(WORD type, LPOLEOBJECT, CHARRANGE* sel, HMENU* menu) override {
        *menu = nullptr;
        if (type & GCM_RIGHTMOUSEDROP) return E_NOTIMPL;   // a drop made with the right button: taken as any other
        UINT some = sel->cpMin != sel->cpMax ? MF_STRING : MF_GRAYED;
        UINT gone = readOnly() ? MF_GRAYED : some;   // nothing goes from notes that can only be read
        *menu = CreatePopupMenu();   // the box shows it, and frees it
        AppendMenuW(*menu, SendMessageW(notes_, EM_CANUNDO, 0, 0) ? MF_STRING : MF_GRAYED, WM_UNDO, L"Undo");
        AppendMenuW(*menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(*menu, gone, WM_CUT, L"Cut");
        AppendMenuW(*menu, some, WM_COPY, L"Copy");
        AppendMenuW(*menu, SendMessageW(notes_, EM_CANPASTE, 0, 0) ? MF_STRING : MF_GRAYED, WM_PASTE, L"Paste");
        AppendMenuW(*menu, gone, WM_CLEAR, L"Delete");
        AppendMenuW(*menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(*menu, MF_STRING, EM_SETSEL, L"Select All");
        AppendMenuW(*menu, MF_SEPARATOR, 0, nullptr);
        UINT run = GetWindowTextLengthW(notes_) ? MF_STRING : MF_GRAYED;   // notes only read run it too (Ctrl+Enter)
        AppendMenuW(*menu, run, kRunNoteLine, L"Run this line\tCtrl+Enter");
        AppendMenuW(*menu, MF_SEPARATOR, 0, nullptr);
        UINT sort = readOnly() || !GetWindowTextLengthW(notes_) ? MF_GRAYED : MF_STRING;
        AppendMenuW(*menu, sort, kSortNotes, L"Sort A to Z");
        AppendMenuW(*menu, sort, kSortNotesDown, L"Sort Z to A");
        AppendMenuW(*menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(*menu, readOnly() ? MF_GRAYED : MF_STRING, kNoteTitle, L"Change note title");
        return S_OK;
    }

private:
    bool readOnly() const { return GetWindowLongPtrW(notes_, GWL_STYLE) & ES_READONLY; }
    HWND notes_;
};
}  // namespace

void serveNotes(HWND notes) {
    Com<IRichEditOleCallback> asks = Com<IRichEditOleCallback>::adopt(new NoteAsks(notes));
    SendMessageW(notes, EM_SETOLECALLBACK, 0, reinterpret_cast<LPARAM>(asks.get()));   // the box keeps it
}

// ---------------------------------------------------------------- shell process

Com<IUnknown> holdProcess() {
    Com<IUnknown> hold;
    SHGetInstanceExplorer(hold.put());   // the ShellProcessRef main made, as Windows' own copies take it
    return hold;
}

ShellProcessRef::ShellProcessRef() : done_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
    SHSetInstanceExplorer(this);
}

ShellProcessRef::~ShellProcessRef() {
    if (done_) CloseHandle(done_);
}

void ShellProcessRef::waitForShell() {
    SHSetInstanceExplorer(nullptr);   // first, so nothing new can take a reference
    Release();                        // drop our own; background copies hold the others
    if (!done_) return;
    while (MsgWaitForMultipleObjects(1, &done_, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
}

HRESULT ShellProcessRef::QueryInterface(REFIID iid, void** out) {
    if (iid == IID_IUnknown) {
        *out = this;
        AddRef();
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

ULONG ShellProcessRef::AddRef() { return ULONG(InterlockedIncrement(&refs_)); }

ULONG ShellProcessRef::Release() {
    LONG n = InterlockedDecrement(&refs_);
    if (n == 0 && done_) SetEvent(done_);
    return ULONG(n);
}
