# Developing Qoqdir

Notes for working on the code. `SPEC.md` decides what is right: section 4
(behavior) and section 7 (tests). Section 6 lists what not to build.
`BUILDING.md` says how to build and test.

## Working rules

- A change is done when `scripts\build.ps1 -Test` passes: no compiler warnings,
  every test and check passing.
- For a bug, first add a test that fails, then fix it.
- Tests never touch the desktop: no global keys or mouse, no taking the focus, no
  dialogs, no beeps. The self-test calls `App::onKey` directly, works in its own
  folder in `%TEMP%` (never the real `qoqdir.ini` or Bookmarks), and uses
  `\\192.0.2.1\share` as a network path that never answers. What Windows must
  really start is a copy of the test exe under another name, which shows no
  window, says how it was started and ends (`launchProbe`). A step reads a
  control's colours from a `Canvas` it draws the control into (no screen
  needed), selects a row with `focusRow`, and renames through `renameTo`,
  which presses Enter only while the rename box is open. What a menu would do
  is called as the menu calls it (`pickedChoice`, `homeChoice`): the self-test
  opens no menus.

## Layout

- `util.h`: owners that free COM objects, ID lists, menus and fonts (`Com<T>`,
  `Pidl`, `Menu`, `Font`), and `kAppName`.
- `folder.cpp` (library `core`): paths, command line, a command's codes, the
  notes' page breaks, `listFolder`, sorting,
  filtering, and the small helpers everything else shares (`fileInfo` around
  `SHGetFileInfoW`, `toUtf8`, `trimmed`). No UI and no COM, so it is all unit-tested. `""`
  means This PC. Only typed text gets its `%VARS%` expanded, since a folder may
  really be named `%TEMP%`.
- `shell.cpp`: everything that talks to the Windows shell. Copy, paste, delete,
  rename, context menus, icons and type names come from Windows so they behave
  like Explorer. Don't write your own. `uiObject` looks items up through their
  parent folder once, because looking up each full path costs about 9 ms a file.
- `filelist.cpp`, `tree.cpp`: the two controls. The list's rows are drawn in
  its custom draw (`drawRow`), as Windows draws them, faster: a text that needs
  no shaping is measured by adding up the font's advances (`readFont` reads
  them and the pairs it kerns once for each font) and, if it fits, goes to
  `ExtTextOut`, spaced by `GetCharacterPlacement` only where the font kerns a
  pair; `DrawText` gets the rest.
  Its margins were measured against Windows' drawing; a self-test step keeps
  the two the same pixel for pixel (`windowsDraws` lets Windows draw). The
  rows' height comes from the list's small icon list, an empty one made that
  tall (`spaceRows`); that step gives the list Windows' icons for the moment.
  The line under the column header is drawn once Windows has drawn the header
  (`headerProc`): the header tells the list only before it draws. It does so
  for each name, and `listProc` gives them their colour then (the theme's own
  text colour for them is not used). In
  icons (`showIcons`) Windows draws them all, from its large icon list, and
  the scroll place `topRow` gives is in pixels, there being no rows. The list
  gives no column widths then: `columnWidths` keeps the details' for them.
- The main window, class `App` (`app.h`), in files by job: `app.cpp` its
  controls, messages, keys and moves from folder to folder; `tabs.cpp` the
  tabs, their bar and the title bar, and saved tabs; `notes.cpp` the notes;
  `commands.cpp` typed lines and the notes' lines that run; `settings.cpp`
  `qoqdir.ini` and Home; `picked.cpp` picked items. What they share is in
  `parts.h`. `window.cpp` includes the six and is what is compiled: compiled
  apart, each got the compiler's whole budget for inlining, and the exe grew
  by 54 KB.
- `selftest.cpp` is part
  of `App` so it can reach private state; only `qoqdir-test.exe` links it in,
  with the same compiled app code as `qoqdir.exe` (CMake's `app` object library),
  so the self-test checks the very code that ships.
- `main.cpp`: command line, the two help texts (F1's keys and `--help`), message
  loop. It turns off Windows' "No Disk" box and, after reading the command line,
  moves the working folder to System32, so the start folder can still be renamed
  or ejected.
- `crashlog.cpp`: writes `%TEMP%\qoqdir-crash.log` on a crash, a failed library
  check, a library error that would throw or `abort()`, and a line saying where
  the window's thread is when it stops answering.
- `res/qoqdir.rc`, `res/qoqdir.manifest`, `res/qoqdir.ico` (next to `src/`): the
  manifest (modern controls, high DPI, long paths), the version block and the
  icon, which `scripts/make-icon.ps1` draws (`BUILDING.md`, section 4).
- `version.h`: the version, shown in the exe's Properties, the help box and the
  crash-log lines.

## How it works

- One UI thread owns all state. Folder reads, tree children and file icons run on
  short-lived worker threads that share nothing and post their result (`Listing`,
  `TreeBatch`, `IconBatch`) to the main window as `WM_APP_*` messages.
  `post()` notes each object it hands over, and the window takes only one it
  finds there (`taken`): other programs broadcast in that range too. A reply
  that carries no object, only how it went, has `kFromWorker` in lParam.
  `FolderTree::fill()` asks Windows nothing that can block: even Desktop and
  Documents come from a worker, since one of them can live on a dead server.
  One place waits for workers instead: Yes to "Save these tabs?" asks each
  network tab's server on a worker and waits 3 s at most (`unanswered`), as
  the window can't go before the save; a worker still waiting on a server
  keeps what it shares (a `shared_ptr`) after that.
- A drag over a tab, or the list, whose folder isn't on a local drive asks a
  worker first (`mayDropOn`, `WM_APP_REACHED`): only a server that answered in
  this drag gets its folder's drop target asked for on the window thread.
- A start reads the first tab's folder as soon as the window exists, while the
  controls are made (`readAhead_`): the first `open()` takes that read over.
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
  `WM_COMMAND` numbered as the messages that do them, and the two sorts as
  `kSortNotes` and `kSortNotesDown` (a drop made with the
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
  A command's codes (`%f`, `%n`...) are text handling only, in `folder.cpp`
  (`fillCodes`): `goToTyped` hands it the line, the folder shown and the
  selected names, and gets back a line to run for each item (or one), or why
  not. Each is started by `runFilled`, which knows the program once it is
  found and gives a shell none but plain values.
  `saveNotes` writes it two seconds after the last change (`kNotesTimer`, set
  by the box's `EN_CHANGE`) and when the window goes. `hintProc` draws the
  empty box's name, as it draws the filter box's funnel.
  Several notes share the one file, a page break between each and the next
  (`splitNotes` and `joinNotes` in `folder.cpp`; `takeTitle` and `titled` a
  note's title line). The box shows one, and the others wait in `notePages_`,
  each with its title and where its caret and view were; `notesText` joins
  them, the box's text in its place, for a save. `showNote` goes to another,
  drops the one left if it is empty with no title, and saves; the strip over
  them is a plain tab control (`notesBar_`) that `showNotesBar` names with the
  notes' titles, or numbers. A title is typed in a plain edit box over the
  note's tab (`editNoteTitle`, `endNoteTitle`), a child of the strip, which
  passes its `EN_KILLFOCUS` on to the window (`tabPaintProc`); `onKey` has its
  Enter and Esc. A file of more than `kMaxNotes` is only read: a million tabs
  took the strip 40 seconds to make. A strip of another length is built anew
  with its drawing off (`WM_SETREDRAW`), as `showTabs` builds the tab bar:
  with it on, the control lays itself out again at each tab put in, and 1000
  notes took 8 seconds instead of 0.2.
- Picked items (5.13) are kept as shell IDs in `picked_` (`itemIds` in
  `shell.cpp` reads them from a drop's data or the selection's), so listing
  and dragging them ask no disk or server. The status bar takes drops
  (`newPickDrop`, which answers with a link, never a move) and, while some are
  picked, has a third part that `statusProc` turns into a drag (`dragItems`)
  or the menu; its press carries `kFromStatusBar`, as a broadcast of the
  number must open no menu and start no drag. `putPicked` hands Move and Copy
  here to one `IFileOperation` (`putItems`) on a worker, as Delete does, with
  copies of the IDs; the reply (`WM_APP_PUT`, through `taken`) unpicks what it
  put.
  After a drag they are dropped only when the target says it took them:
  Cancel in Windows' menu is a drop that does nothing (`dropTaken`). The
  self-test drops what the drag carries (`itemsObject`) on the list's drop
  target, as Windows ends a drag.
- The tabs in the title bar (5.1): `applyFrame` asks Windows for a caption in
  the tab bar's gray (`DWMWA_CAPTION_COLOR`, which only Windows 11 takes) and,
  where it takes it and no high-contrast theme is on, `WM_NCCALCSIZE` gives the
  window no caption: the client area starts at the window's top. `layout`
  sizes the tab row to Windows' caption buttons (`captionButtons`) and lays the
  frame under it (`DwmExtendFrameIntoClientArea`). Windows draws the caption
  buttons there and answers for them through `DwmDefWindowProc`, which is asked
  about the mouse's non-client messages only: asked about every message, it
  took the window's own notices too, and a rename in the list never ended.
  `WM_NCHITTEST` makes the rest of the row the title bar, and the tab bar
  answers "not mine" off its tabs. Over its frame Windows shows a pixel by its
  alpha, which GDI leaves at 0: everything drawn in the row goes through
  `paintOpaque` (the tab bar's own drawing, and `opaqueProc` for "+" and the
  tabs' scroll arrows), and the window paints the rest of the row black, which
  lets the frame's gray show. dwmapi.dll is loaded at run time (`dwm`).
- `ShellProcessRef` keeps the process alive after the window closes until
  background copies and Properties windows are done. `OleFlushClipboard` keeps
  copied files pasteable after Qoqdir exits.

## Conventions

- Keep it small: one mechanism rather than special cases, and nothing outside the
  spec without asking first.
- No error boxes of our own: errors go to the status bar with a beep
  (`warn(text)`), never during the self-test.
- Anything that can block (reading a folder, `SHGetFileInfoW` on a real path, any
  network path) runs on a worker thread.
- No exceptions: nothing is thrown or caught, and the build turns them off
  (`-fno-exceptions`). Where the library would throw (`bad_alloc`,
  `out_of_range`), `crashlog.cpp`'s own versions of its throw functions and of
  `operator new` log what would have been thrown and end the program with exit
  code 3, as an exception nothing caught did. Its exception runtime (with the
  type-name demangler, a second string type and winpthreads) stays out of the
  exe, some 230 KB. `_GLIBCXX_ASSERTIONS` and the signed overflow trap stay on.
- No printf of MinGW's: a whole number goes into text through `digits()`
  (`std::to_wstring` formats with MinGW's wide printf), and the crash log formats
  with Windows' own (UCRT) through `formatTo`, as the C++ headers point
  `snprintf` at MinGW's. Its two printfs and their number conversions were 37 KB.
- Link only DLLs that Windows protects (its KnownDLLs list, or comctl32 through
  the manifest). Windows looks for any other imported DLL next to the exe first:
  load it at run time from System32, as `setTheme` does with uxtheme.dll.
  `tests\exe-checks.ps1` checks each import, with a stand-in beside a copy of
  the exe for any Windows doesn't protect.
- "Qoqdir" in titles and messages, lowercase `qoqdir` in file names.
- Git stores every text file with LF line endings, whatever the PC's own setting
  (`.gitattributes`); Git for Windows shows them with CRLF in the working folder.
- 4-space indent, lines up to about 120 columns, members end in `_`. Comments
  say why, not what.
