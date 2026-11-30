# Developing Qoqdir

Notes for working on the code. `SPEC.md` decides what is right: section 4
(behavior) and section 7 (tests). Section 6 lists what not to build.
`BUILDING.md` says how to build and test.

## Working rules

- Both versions stay level, as they have since 5 October 2026: a change goes into
  `src/` and `rust/` alike, with the same self-test steps under the same names and
  in the same order. `scripts\build.ps1 -Test` checks that the two self-test logs
  match. The C++ version is the main one.
- A change is done when `scripts\build.ps1 -Test` passes: no compiler warnings,
  nothing from clippy, every test and check passing.
- For a bug, first add a test that fails, then fix it.
- Tests never touch the desktop: no global keys or mouse, no taking the focus, no
  dialogs, no beeps. The self-test calls `App::onKey` directly, works in its own
  folder in `%TEMP%` (never the real `qoqdir.ini` or Bookmarks), and uses
  `\\192.0.2.1\share` as a network path that never answers. What Windows must
  really start is a copy of the test exe under another name, which shows no
  window, says how it was started and ends (`launchProbe`).

## Layout

### C++ (`src/`)

- `util.h`: owners for Windows resources (`Com<T>`, `Pidl`, `Menu`, `Font`)
  and `kAppName`. Nothing is freed by hand.
- `folder.cpp` (library `core`): paths, command line, the notes' variables,
  `listFolder`, sorting,
  filtering, and the small helpers everything else shares (`fileInfo` around
  `SHGetFileInfoW`, `toUtf8`). No UI and no COM, so it is all unit-tested. `""`
  means This PC. Only typed text gets its `%VARS%` expanded, since a folder may
  really be named `%TEMP%`.
- `shell.cpp`: everything that talks to the Windows shell. Copy, paste, delete,
  rename, context menus, icons and type names come from Windows so they behave
  like Explorer. Don't write your own. `uiObject` looks items up through their
  parent folder once, because looking up each full path costs about 9 ms a file.
- `filelist.cpp`, `tree.cpp`: the two controls.
- `app.cpp`: main window, tabs, navigation, keys, settings. `selftest.cpp` is part
  of `App` so it can reach private state; only `qoqdir-test.exe` links it in,
  with the same compiled app code as `qoqdir.exe` (CMake's `app` object library),
  so the self-test checks the very code that ships.
- `main.cpp`: command line, help box, message loop. It turns off Windows' "No Disk"
  box and, after reading the command line, moves the working folder to System32,
  so the start folder can still be renamed or ejected.
- `crashlog.cpp`: writes `%TEMP%\qoqdir-crash.log` on a crash, a failed library
  check, an exception nothing caught or `abort()`, and a line saying where the
  window's thread is when it stops answering.
- `res/qoqdir.rc`, `res/qoqdir.manifest`, `res/qoqdir.ico` (next to `src/`): the
  manifest (modern controls, high DPI, long paths), the version block and the
  icon, which `scripts/make-icon.ps1` draws (`BUILDING.md`, section 4). The Rust
  build takes all three from there too.
- `version.h`: the version, shown in both exes' Properties and in the C++ help
  box and crash-log lines. The Rust help box and crash log take it from
  `rust/Cargo.toml`, which `scripts/release.ps1` checks against `version.h`.

### Rust (`rust/`)

The same parts, file for file, written with Microsoft's `windows` crate:

- `src/folder.rs`: paths, folder reading, sorting, filtering, with the unit tests
- `src/shell.rs`: the Windows shell: menus, clipboard, delete, rename, icons,
  drag and drop
- `src/filelist.rs`, `src/tree.rs`: the file list and the folder tree
- `src/app.rs`: main window, tabs, navigation, keys, settings
- `src/selftest.rs`: the self-test (only in a build with the `selftest` feature)
- `src/main.rs`, `src/crashlog.rs`: as in C++. The C runtime calls `main.rs`'s
  own `main` (`#![no_main]`): under Rust's start-up, a fault inside a DLL on
  the window thread ended the program before the crash log's filter saw it.
- `src/util.rs`: UTF-16 strings, DPI scaling (Windows' `MulDiv`, as in C++),
  and owners that free Windows resources
- `build.rs`: builds `../res/qoqdir.rc` with `windres`, so the exe gets the C++
  version's manifest, icon and version block

Shared state is never borrowed across a call into Windows, because Windows can
call straight back into the app. A mistake there stops the app (`panic = "abort"`)
instead of corrupting data, and the crash log says where.

## How it works

- One UI thread owns all state. Folder reads, tree children and file icons run on
  short-lived worker threads that share nothing and post their result (`Listing`,
  `TreeBatch`, `IconBatch`) to the main window as `WM_APP_*` messages.
  `post()` notes each object it hands over, and the window takes only one it
  finds there (`taken`): other programs broadcast in that range too.
  `FolderTree::fill()` asks Windows nothing that can block: even Desktop and
  Documents come from a worker, since one of them can live on a dead server.
  One place waits for workers instead: Yes to "Save these tabs?" asks each
  network tab's server on a worker and waits 3 s at most (`unanswered`), as
  the window can't go before the save; a worker still waiting on a server
  keeps what it shares (a `shared_ptr`, or a channel in Rust) after that.
- A drag over a tab, or the list, whose folder isn't on a local drive asks a
  worker first (`mayDropOn`, `WM_APP_REACHED`): only a server that answered in
  this drag gets its folder's drop target asked for on the window thread.
- The newest request wins. `open()` bumps `generation_` and older results are
  dropped (all but a tab switch's read a move took over, `kept_`, below); a
  replaced folder read stops within 256 entries. A tab's path, history
  and title change only in `onLoaded`. `refresh()` does nothing while a load is
  pending (so holding F5 starts one load); what it was asked to select is kept in
  `queued_` for the refresh that follows, if the list is still on that visit to
  the folder (`FileList::visit`).
- A tab remembers its selection, focus and scroll (`rememberView()`) when it
  leaves the screen, but only if the list shows that tab's own folder.
- The status bar's message (`setMessage`) is kept in `said_`. "Loading..." and
  "not available" go on top of it (`showLoadMessage`), and a load that lands puts
  it back, so a slow load ends as a fast one does.
- A failed Refresh or tab switch leaves the tab "not available": empty list,
  `unavailable` set, a status message, no folder watch. Background tabs start
  with that flag until they have loaded once. Paste, new folder, the empty-space
  menu and drops on the tab check it, so they never ask Windows about a server
  that is off (that can freeze for 20 to 40 s). A failed Back or Forward drops the
  dead history entry; a typed path that is a file gets opened. A move that takes
  over from a tab switch keeps the switch's read going (`kept_`, which
  `loading()` counts): `onLoaded` applies what it finds as the switch as soon as
  it is back, while the move still loads or after it failed. A cleared list
  (`FileList::clear`) shows no folder: compare with `shows()`, not `dir()`.
- Own icons (a program's, a shortcut's) are read only for the rows the list
  draws. `LVN_GETDISPINFO` notes a drawn row that lacks one and posts
  `WM_APP_WANTICONS` once; `readWantedIcons()` then reads them on a worker, one
  read at a time for the folder shown, and `setIcons()` adds what it found.
  Until then the row shows its type's icon, which the loader asked for with the
  type names (`fillTypes`), so drawing asks Windows nothing.
- The right-click menu is modal, so Qoqdir's own commands in it only act if the
  folder and the selection are the same as when it opened.
- Live updates: `FolderWatch` posts a number from `WM_APP_CHANGED` on, another for
  each watch, so a notice the old one sent before it went can't pass for the new
  one's. A burst of changes becomes one refresh after 400 ms, which waits while a
  rename or a load runs. Each request says what it is about (`queueRefresh`), and
  `onTimer` drops one about a folder no longer shown, except a watch's when going
  up to the folder it was in. `onLoaded` replaces the watch only when it does not
  watch the folder shown (`FolderWatch::watches`). A second watch on the Bookmarks
  folder posts `WM_APP_BOOKMARKS`, which re-reads its tree node at once. A drive
  coming or going re-reads only This PC in the tree.
- The file list is virtual (`LVS_OWNERDATA`): row i is `items_[view_[i]]`, and only
  `FileList::update` changes `view_`, rebuilding it before any ListView call.
  Hidden items are always read; Ctrl+H only shows or hides them. A read's worker
  sorts what it read (`Listing::sorted`); `setListing` sorts it again only if the
  sort has changed since.
- Tree nodes keep their path and what is known of their reads in
  `FolderTree::nodes_`, removed in `TVN_DELETEITEM`. A bookmark shortcut is read
  from the .lnk file; a target on
  a drive letter that is gone is looked for by the relative path Windows stores
  in it (`Resolve` without search or UI); a drive that is there is never asked.
  Its own icon comes later from the worker, like file icons in the list.
- Every message goes through `App::handleKey` before dispatch, but only for
  Qoqdir's own windows. `App::onKey` is the one shortcut table. A key counts for
  the window it was typed in, not for where the focus is once it is read: an input
  method's word arrives as several characters at once.
- `qoqdir.ini` is saved on close and at shutdown. A saved position on a monitor
  that is gone falls back to the default.
- Open in new window starts the exe again with `--tab=` (`tabArgument`) and
  puts the new window's place and size in its `STARTUPINFO`; `create` there
  makes the window at it, not at the saved place. `newWindow` works out what
  to start, so the self-test can check it without opening a window;
  `openInNewWindow` starts it on a worker thread, as the exe may be on a server.
- The notes (5.12) are Windows' rich edit box (`msftedit.dll`, loaded from
  System32 at run time) set to plain text, so text dragged in and out is the
  box's own doing. What the box asks its owner, `NoteAsks` in `shell.cpp`
  answers (`serveNotes`): dragged files become their paths, every drag is a
  copy, and a right click gets an edit box's menu, whose items come back as
  `WM_COMMAND` numbered as the messages that do them (a drop made with the
  right button gets no menu: the box then takes it as any other). The notes'
  file stays open with read sharing only: that makes the first window the one
  that writes the notes (`takeNotes`). A window that can't have it makes the box
  read-only; whenever it comes to the front, once more 2.5 s later, and when
  its notes get the focus, it tries to take the file and reads it
  (`followNotes`): a save may still be on its way, or the first window just
  closing. That window lets the file go in `WM_CLOSE`, before it is destroyed
  and before a copy it started is done. A file that is not UTF-8 text
  (`keepsText`) is let go again at once and never written: read as UTF-8 and
  saved back, its text would be lost. So is one with characters the box
  changes as it takes them (U+2028, a bell: `readNotes` compares the text the
  box gives back), and one that opens but can't be read (`readNotes` says so):
  a save would write the box's text over it. Before a
  line of the notes runs a command or opens a file, `mayRun` asks (a task
  dialog; in the self-test `answers_` answers in the user's place). While it is
  up, a message filter (`heldEnter`) keeps a held key's repeated Enter from
  pressing Run.
  The notes' variables are text handling only, in `folder.cpp` (`fillIn`):
  `goToTyped` hands it the line and the notes' text, and gets back the line
  with the values in, or why not. A command made that way is started by
  `runFilled`, which knows the program once it is found and gives a shell
  none but plain values.
  `saveNotes` writes it two seconds after the last change (`kNotesTimer`, set
  by the box's `EN_CHANGE`) and when the window goes. `hintProc` draws the
  empty box's name, as it draws the filter box's funnel.
- `ShellProcessRef` keeps the process alive after the window closes until
  background copies and Properties windows are done. `OleFlushClipboard` keeps
  copied files pasteable after Qoqdir exits.

## Conventions

- Keep it small: one mechanism rather than special cases, and nothing outside the
  spec without asking first.
- No message boxes of our own in normal use. Errors go to the status bar with a
  beep (`warn(text)`), never during the self-test.
- Anything that can block (reading a folder, `SHGetFileInfoW` on a real path, any
  network path) runs on a worker thread.
- No exceptions of our own: nothing is thrown or caught in the app's code. The
  build keeps them enabled, since the library still throws (`bad_alloc`,
  `out_of_range`); one nothing catches ends the program through the crash log
  with exit code 3. `_GLIBCXX_ASSERTIONS` and the signed overflow trap stay on.
- Link only DLLs that Windows protects (its KnownDLLs list, or comctl32 through
  the manifest). Windows looks for any other imported DLL next to the exe first:
  load it at run time from System32, as `setTheme` does with uxtheme.dll. The
  one exception is the `bcryptprimitives.dll` that Rust's standard library
  imports: Windows has its own loaded before the exe's imports, which
  `tests\exe-checks.ps1` proves with a stand-in beside a copy of the exe.
- "Qoqdir" in titles and messages, lowercase `qoqdir` in file names.
- Git stores every file with LF line endings, whatever the PC's own setting
  (`.gitattributes`); Git for Windows shows them with CRLF in the working folder.
- 4-space indent, lines up to about 120 columns, members end in `_`. Comments
  say why, not what.
- Each file pair has the same section headers (`// ---- name`) in the same
  order, so a function sits at the same place in both versions.
