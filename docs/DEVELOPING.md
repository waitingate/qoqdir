# Developing Qoqdir

Notes for working on the code. `SPEC.md` decides what's right: section 4 is
behavior, section 7 the tests, section 6 what not to build. `BUILDING.md` covers
building and testing.

## Rules

- A change is done when `scripts\build.ps1 -Test` passes: no warnings, every
  check green.
- For a bug, first add a test that fails, then fix it.
- Tests never touch the desktop: no global keys or mouse, no taking the focus,
  no dialogs, no beeps. The self-test calls `App::onKey` directly and works in
  its own folder in `%TEMP%` (never the real `qoqdir.ini` or Bookmarks).
  `\\192.0.2.1\share` is its network path that never answers.
- When Windows really has to start something, the self-test starts a copy of
  the test exe under another name, which shows no window, reports how it was
  started and exits (`launchProbe`).
- Helpers: `Canvas` draws a control into a bitmap to read its colours (no
  screen needed), `focusRow` selects a row, `renameTo` renames (it presses Enter
  only while the rename box is open). Menu items are called the way the menu
  calls them (`pickedChoice`, `homeChoice`); the self-test opens no menus.

## Layout

- `util.h`: owners for COM objects, ID lists, menus and fonts (`Com<T>`,
  `Pidl`, `Menu`, `Font`), and `kAppName`.
- `folder.cpp` (library `core`): paths, command line, command codes, the notes'
  page breaks and titles, `listFolder`, sorting, filtering, and shared helpers
  (`fileInfo` around `SHGetFileInfoW`, `toUtf8`, `trimmed`). No UI and no COM,
  so it's all unit-tested. `""` means This PC. Only typed text gets `%VARS%`
  expanded (and a bookmark's fields, as Windows expands them), since a folder
  may really be called `%TEMP%`.
- `shell.cpp`: everything that talks to the Windows shell. Copy, paste,
  delete, rename, context menus, icons and type names come from Windows so they
  behave like Explorer; don't write your own. `uiObject` looks items up
  through their parent folder once: per full path it costs about 9 ms a file.
  The one exception is `startProgram`: a bookmark to a plain program is
  started with `CreateProcess` from the shortcut's fields (their `%VARS%`
  expanded, as Windows does), since Windows' handling of shortcuts holds the
  window more than twice as long. The self-test compares what the program gets
  with what Windows gives it, field by field; whatever Windows does more for or
  checks first still goes to Windows.
- `filelist.cpp`, `tree.cpp`: the two controls.
  - The list draws its rows itself (`drawRow`), looking like Windows' drawing
    but faster. Text that needs no shaping is measured by adding up the font's
    advances (`readFont` reads them, and the pairs it kerns, once per font)
    and drawn with `ExtTextOut`, using `GetCharacterPlacement` only where a
    pair is kerned; `DrawText` gets the rest. The margins were measured
    against Windows; a self-test step keeps the two identical pixel for pixel
    (`windowsDraws` makes Windows draw).
  - Row height comes from the list's small image list, an empty one made that
    tall (`spaceRows`). The pixel-compare step swaps Windows' icons back in for
    the moment.
  - The column header's gray and the line under it are drawn after Windows
    draws the header (`headerProc`): the header tells the list only before it
    draws, and paints its own white over anything put under it. Its pixels
    are ANDed with the gray, which turns white into the gray and leaves the
    dark names dark; doing it again changes nothing.
  - In icon view (`showIcons`) Windows draws everything from its large image
    list, `topRow` is in pixels, and the list has no column widths, so
    `columnWidths` keeps the details view's.
- The main window, class `App` (`app.h`), split by job: `app.cpp` (controls,
  messages, keys, moving between folders), `tabs.cpp` (tabs, their bar, the
  title bar, saved tabs), `notes.cpp`, `commands.cpp` (typed lines and notes
  lines that run), `settings.cpp` (`qoqdir.ini` and Home), `picked.cpp`. Shared
  bits are in `parts.h`. `window.cpp` includes all six and is what gets
  compiled: compiled separately, each got its own inlining budget and the exe
  grew by 54 KB.
- `selftest.cpp` is part of `App` so it can reach private state. Only
  `qoqdir-test.exe` links it, together with the same compiled app code as
  `qoqdir.exe` (CMake's `app` object library), so the self-test checks the
  code that ships.
- `main.cpp`: command line, the two help texts (F1 and `--help`), message
  loop. It turns off Windows' "No Disk" box and, after reading the command
  line, changes the working folder to System32 so the start folder can still be
  renamed or ejected.
- `crashlog.cpp`: writes `%TEMP%\qoqdir-crash.log` on a crash, a failed library
  check, a library error that would throw or `abort()`, and a line saying where
  the UI thread is when it stops answering.
- `res/`: the manifest (common controls 6, high DPI, long paths), the version
  block and the icon, which `scripts/make-icon.ps1` draws (`BUILDING.md`
  section 4).
- `version.h`: the version, for the exe's Properties, the help box and the
  crash log.

## How it works

Threads:

- One UI thread owns all state. Folder reads, tree children and icons run on
  short-lived worker threads that share nothing and post their result
  (`Listing`, `TreeBatch`, `IconBatch`) back as `WM_APP_*` messages.
- `post()` records each object it hands over, and the window only takes one it
  finds there (`taken`), because other programs broadcast in that range too. A
  reply with no object, only a result, has `kFromWorker` in lParam.
- `FolderTree::fill()` asks Windows nothing that can block. Even Desktop and
  Documents come from a worker, since either can live on a dead server.
- The one place that waits for workers: Yes to "Save these tabs?" asks each
  network tab's server on a worker and waits 3 s at most (`unanswered`); the
  window can't close before the save. A worker still waiting keeps what it
  shares alive through a `shared_ptr`.
- A drag over a tab, the list, a folder's row or a tree folder whose folder
  isn't on a local drive asks a worker first (`mayDropOn`, `WM_APP_REACHED`).
  Only a server that answered during this drag gets its drop target asked for
  on the UI thread. `dropFolderOf` reads no shortcut on the network.
- At start, the first tab's folder is read while the controls are still being
  made (`readAhead_`); the first `open()` takes that read over.

Loading folders:

- The newest request wins. `open()` bumps `generation_` and older results are
  dropped, except a tab switch's read that a move took over (`kept_`, below).
  A replaced read stops within 256 entries. A tab's path, history and title
  change only in `onLoaded`.
- `refresh()` does nothing while a load is pending, so holding F5 starts one
  load. What it was asked to select is kept in `queued_` for the next refresh,
  if the list is still on the same visit to that folder (`FileList::visit`).
- A tab remembers its selection, focus and scroll (`rememberView()`) when it
  leaves the screen, but only if the list shows that tab's own folder.
- The status message (`setMessage`) is kept in `said_`. "Loading..." and "not
  available" go on top of it (`showLoadMessage`), and a finished load puts it
  back.
- A failed refresh or tab switch leaves the tab "not available": empty list,
  `unavailable` set, a status message, no folder watch. Background tabs start
  that way until they load once. Paste, new folder, the empty-space menu and
  drops on the tab check the flag, so they never ask Windows about a server
  that's off (that can freeze for 20 to 40 s). A failed Back or Forward drops
  the dead history entry; a typed path that is a file gets opened.
- A move that takes over from a tab switch keeps the switch's read going
  (`kept_`, counted by `loading()`): `onLoaded` applies it as the switch when it
  arrives, while the move still loads or after it failed.
- A cleared list (`FileList::clear`) shows no folder: compare with `shows()`,
  not `dir()`.
- Own icons (a program's, a shortcut's) are only read for rows the list draws.
  `LVN_GETDISPINFO` notes a drawn row without one and posts `WM_APP_WANTICONS`
  once; `readWantedIcons()` reads them on a worker, one read at a time, and
  `setIcons()` adds them. Until then the row shows its type's icon, which the
  loader fetched with the type names (`fillTypes`), so drawing asks Windows
  nothing.
- The file list is virtual (`LVS_OWNERDATA`): row i is `items_[view_[i]]`, and
  only `FileList::update` changes `view_`, rebuilding it before any ListView
  call. Hidden items are always read; Ctrl+H only shows or hides them. The
  worker sorts what it read (`Listing::sorted`); `setListing` sorts again only
  if the sort changed meanwhile.

Watching for changes:

- `FolderWatch` posts a message number from `WM_APP_CHANGED` up, a new one per
  watch, so a notice from an old watch can't pass for the new one's.
- A burst of changes becomes one refresh after 400 ms, which waits while a
  rename or a load runs. Each request says what it's about (`queueRefresh`),
  and `onTimer` drops one for a folder no longer shown (except a watch's, when
  going up to the folder it was in). `onLoaded` replaces the watch only if it
  doesn't already watch the folder shown (`FolderWatch::watches`).
- A second watch on the Bookmarks folder posts `WM_APP_BOOKMARKS`, which
  re-reads that tree node at once. A drive coming or going re-reads only This
  PC in the tree.

Other parts:

- The right-click menu is modal, so Qoqdir's own commands in it only act if the
  folder and the selection are still what they were when it opened.
- Tree nodes keep their path and read state in `FolderTree::nodes_`, removed
  in `TVN_DELETEITEM`. A bookmark shortcut is read from the .lnk file. If its
  target is on a drive letter that's gone, the relative path Windows stores in
  the link is tried (`Resolve` without search or UI); a drive that's there is
  never asked. Its own icon comes later from a worker.
- Every message goes through `App::handleKey` before dispatch, but only for
  Qoqdir's own windows. `App::onKey` is the one shortcut table. A key counts
  for the window it was typed in, not where the focus is when it's read: an
  input method's word arrives as several characters at once.
- `qoqdir.ini` is saved on close and at shutdown. A saved position on a monitor
  that's gone falls back to the default.
- Open in new window starts the exe again with `--tab=` (`tabArgument`) and
  passes the new window's place and size in its `STARTUPINFO`; `create` uses
  it instead of the saved place. `newWindow` works out what to start (so the
  self-test can check it without a window); `openInNewWindow` starts it on a
  worker, since the exe may be on a server.
- `ShellProcessRef` keeps the process alive after the window closes until
  background copies and Properties windows are done. `OleFlushClipboard` keeps
  copied files pasteable after Qoqdir exits.

The notes (5.12):

- Windows' rich edit box (`msftedit.dll`, loaded from System32 at run time) in
  plain text mode, so drag and drop of text is the box's own. `NoteAsks` in
  `shell.cpp` answers what the box asks its owner (`serveNotes`): dropped files
  become paths, every drag is a copy, and a right click gets an edit menu whose
  items come back as `WM_COMMAND` numbered as the messages that do them, plus
  `kSortNotes`, `kSortNotesDown`, `kRunNoteLine` and `kNoteTitle`. A drop with
  the right button gets no menu.
- The notes file stays open with read sharing only, which makes the first
  window the one that writes it (`takeNotes`). Any other window makes the box
  read-only and tries again to take the file and re-read it whenever it comes
  to the front, 2.5 s after that, and when the notes get the focus
  (`followNotes`). The first window lets the file go in `WM_CLOSE`, before it is
  destroyed and before a copy it started is done.
- A file that isn't UTF-8 (`keepsText`), has characters the box changes (U+2028,
  a bell: `readNotes` compares what the box gives back), or opens but can't be
  read, is left alone and never written: saving would lose text.
- Before a line runs a command or opens a file, `mayRun` asks (a task dialog;
  in the self-test `answers_` answers). While it's up, a message filter
  (`heldEnter`) keeps a held Enter from pressing Run.
- Command codes (`%f`, `%n`...) are plain text handling in `folder.cpp`
  (`fillCodes`): `goToTyped` passes the line, the folder and the selected
  names, and gets back a line per run, or the reason why not. `runFilled`
  starts each, and gives a shell only plain values.
- `saveNotes` writes two seconds after the last change (`kNotesTimer`, set on
  `EN_CHANGE`) and when the window goes. `hintProc` draws the empty box's
  word, like the filter box's funnel.
- Several notes share the file, separated by page breaks (`splitNotes`,
  `joinNotes`); `takeTitle` and `titled` handle a note's title line. The box
  shows one; the others wait in `notePages_` with their title, caret and
  scroll. `notesText` joins them for a save, with the box's text in its place.
  `showNote` switches, drops the note left if it's empty with no title, and
  saves.
- The strip is a plain tab control (`notesBar_`) that `showNotesBar` fills with
  titles or numbers. A strip of another length is rebuilt with drawing off
  (`WM_SETREDRAW`), like `showTabs`: otherwise the control lays itself out
  again for every tab, and 1000 notes took 8 s instead of 0.2. More than
  `kMaxNotes` and the file is only read (a million tabs took 40 s).
- A title is typed in an edit box over the note's tab (`editNoteTitle`,
  `endNoteTitle`), a child of the strip. The strip passes its `EN_KILLFOCUS` on
  to the window (`tabPaintProc`), and `onKey` handles its Enter and Esc.

Picked items (5.13):

- Kept as shell IDs in `picked_` (`itemIds` in `shell.cpp` reads them from a
  drop or the selection), so listing and dragging them asks no disk or server.
- The status bar takes drops (`newPickDrop`, which answers with a link, never a
  move) and, while items are picked, has a third part that `statusProc` turns
  into a drag (`dragItems`) or the menu. Its click carries `kFromStatusBar`, so
  a broadcast of that number opens no menu and starts no drag.
- `putPicked` hands Move and Copy here to one `IFileOperation` (`putItems`) on a
  worker, like Delete, with copies of the IDs; the reply (`WM_APP_PUT`, through
  `taken`) unpicks what was put. After a drag they're only unpicked if the
  target says it took them: Cancel in Windows' menu is a drop that does nothing
  (`dropTaken`). The self-test drops the drag's data (`itemsObject`) on the
  list's drop target, the way Windows ends a drag.

Tabs in the title bar (5.1):

- `applyFrame` asks for a caption in the tab bar's gray (`DWMWA_CAPTION_COLOR`,
  Windows 11 only). Where that works and no high-contrast theme is on,
  `WM_NCCALCSIZE` removes the caption, so the client area starts at the top.
- `layout` sizes the tab row to Windows' caption buttons (`captionButtons`) and
  extends the frame under it (`DwmExtendFrameIntoClientArea`). Windows draws
  the caption buttons and handles them through `DwmDefWindowProc`, which only
  gets the mouse's non-client messages: given every message, it swallowed the
  window's own notifications and a rename in the list never finished.
- `WM_NCHITTEST` makes the rest of the row the title bar, and the tab bar says
  "not mine" off its tabs.
- Over the frame Windows uses each pixel's alpha, which GDI leaves at 0. So
  everything in the row goes through `paintOpaque` (the tab bar, and
  `opaqueProc` for "+" and the scroll arrows), and the window paints the rest
  of the row black, which lets the frame's gray through. dwmapi.dll is loaded
  at run time (`dwm`).

## Conventions

- Keep it small: one mechanism rather than special cases, and nothing outside
  the spec without asking first.
- No error boxes of our own: errors go to the status bar with a beep
  (`warn(text)`), never during the self-test.
- Anything that can block (reading a folder, `SHGetFileInfoW` on a real path,
  any network path) runs on a worker thread.
- No exceptions: nothing is thrown or caught, and the build turns them off
  (`-fno-exceptions`). Where the library would throw (`bad_alloc`,
  `out_of_range`), `crashlog.cpp` replaces its throw functions and
  `operator new`, logs what would have been thrown and exits with code 3. This
  keeps the exception runtime (demangler, a second string type, winpthreads)
  out of the exe, some 230 KB. `_GLIBCXX_ASSERTIONS` and the signed overflow
  trap stay on.
- No MinGW printf: numbers go into text through `digits()` (`std::to_wstring`
  uses MinGW's wide printf), and the crash log formats with the UCRT's through
  `formatTo`. The two printfs and their number code were 37 KB.
- Only link DLLs that Windows protects (KnownDLLs, or comctl32 via the
  manifest), because Windows looks for any other imported DLL next to the exe
  first. Load the rest from System32 at run time, as `setTheme` does with
  uxtheme.dll. `tests\exe-checks.ps1` checks every import.
- "Qoqdir" in titles and messages, lowercase `qoqdir` in file names.
- Git stores text files with LF (`.gitattributes`); Git for Windows checks them
  out with CRLF.
- 4-space indent, lines up to about 120 columns, members end in `_`. Comments
  say why, not what.
