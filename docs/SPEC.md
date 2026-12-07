# Qoqdir specification

This document describes what Qoqdir does and how it must behave, in enough detail
to build it again from an empty folder. It has no code and doesn't prescribe a
design: use the simplest one that meets every rule here.

Sections 4 (behavior) and 7 (tests) are what a build is judged against.

## 1. What Qoqdir is

A light, fast, reliable file explorer for Windows 10/11, meant to replace Explorer
for everyday work and to be started from Windows Terminal. It takes the idea of
CubicExplorer (tabs, a folder tree, a fast detail list), but it is a new and much
smaller program.

Priorities, in order:

1. Reliable: it never freezes, never loses a tab, never shows surprise popups,
   never corrupts or loses files.
2. Simple: small code, simple logic, few moving parts. Bugs are avoided by design,
   not patched one by one. When in doubt, leave a feature out.
3. Fast: faster than Explorer to start, to open folders and to filter.
4. Easy to use: keyboard first, Explorer's shortcuts, nothing new to learn.
5. Portable and easy to maintain: one exe, nothing installed, readable code.

## 2. Working rules

- Keep it small. One clear mechanism is better than several special cases. If a
  rule here would need a lot of code, look for a simpler rule first.
- Don't add features that aren't in this document (no themes, plugins, previews,
  search indexes, tabs that come back by themselves).
- Let Windows do the file work. Copy, move, delete, rename, paste, context menus,
  properties, Open With, icons and type names all come from the Windows shell, so
  they behave exactly like Explorer: progress windows, conflict questions, undo,
  Recycle Bin. No copy engine or context menu entries of our own for these.
- Tests never touch the desktop session: no global keystrokes or mouse input, no
  taking the focus, no dialogs, no sounds. They drive the app from inside its own
  process, and they never close windows or delete files they didn't create.
- Run every check (8) before calling a change done. For a bug,
  first add a test that fails, then fix it.

## 3. Hard constraints

- Platform: Windows 10 and 11, x64, with the native Win32 UI (standard Windows
  controls, so it looks like part of Windows). No web view, no UI framework, no
  .NET, no runtime to install.
- Language: C++ (see 3.1). Build tools: MinGW-w64 GCC 13 (with CMake and Ninja),
  run from its own folder, with nothing installed system-wide and no Visual
  Studio.
- Output: one `qoqdir.exe`, statically linked, with no DLLs beside it. Its
  embedded manifest asks for per-monitor DPI awareness (v2), long paths and the
  modern common controls. Well under 1 MB.
- Portable: everything it writes lives next to the exe:
  - `qoqdir.ini` for the settings, created on the first save. If the folder is
    read-only, nothing is saved, and that is not an error.
  - `Bookmarks\`, created at start if missing.
  - `qoqdir-notes.txt` for the notes (5.12), created at start if missing.
  - Nothing in the registry or AppData. The one exception is the crash log in
    `%TEMP%` (4.10).
- Names: "Qoqdir" in window titles and messages, lowercase `qoqdir` in every file
  name (`qoqdir.exe`, `qoqdir.ini`, `qoqdir-*.log`).
- Unicode everywhere: file names in any language show, sort, rename and open
  correctly. Paths over 260 characters must never crash or hang the app; they work
  as far as Windows allows (its long-path setting is off by default, and Explorer
  can't open such folders either).

### 3.1 Notes from two earlier builds

Qoqdir was first built twice, in C++ and in Rust, with the same features and tests.

- Both met every rule here at the same speed. Exe size: about 730 KB for C++,
  570 KB for Rust.
- The Rust version needed about 45% more lines (3,700 against 2,500 without
  tests), mostly Win32 calls and pointer handling through the `windows` crate.
- A clean C++ build took under a minute. Rust's first build took about 7 minutes
  (the `windows` crate), later ones about a minute.
- Rust turned one real bug (a list row pointing at an item that had just been
  replaced) into a clean stop with a message, where C++ silently misused memory.
  Rust's own trap is the other way round: Windows often calls back into the app
  while it is inside a Windows call, so shared state must never stay borrowed
  across one.
- Rust's own `dlltool` failed on the build machine, so the cargo config pointed
  at MinGW's `dlltool.exe` instead. COM objects in Rust (drop targets) also need
  the `windows-core` crate. C++ needed only MinGW, static linking and the manifest
  in a resource file.
- Two versions doubled every change and every test run, and the second version
  found only that one bug; the tests and code reviews found the rest. Both were
  kept level and shipped until 1 December 2026; since then only the C++ version
  is kept (the Rust one was taken out of the git history too). It must
  stop loudly on such mistakes, which GCC's library checks
  (`_GLIBCXX_ASSERTIONS`) and its signed overflow trap make it do.

## 4. Behavior rules

These describe what the user sees. Each must hold in every situation.

### 4.1 Never freeze
- The window stays responsive while any folder is read, however slow: a sleeping
  USB disk, a slow NAS, a network share that doesn't answer at all (Windows can
  take 20 to 60 s to give up). A key press or click reacts at once (well under
  100 ms), including Enter on such a path.
- That goes for every place a path is touched: opening a folder, the address bar
  (a command typed there too, whose program is looked up on the PATH), expanding
  the tree, a shortcut to a network folder, icons of files on a slow disk,
  refreshes, a new folder (made on a worker thread: a share that stopped
  answering after its folder was read would hold the window for Windows'
  timeout). Files dragged over a tab, or over the list, whose folder isn't on a
  drive of this PC's own are let in only once a worker has found that folder's
  server answering, asked the first time the drag comes over it: until then,
  and for one that doesn't answer, the drop is refused. The folder's own drop
  target, which a drag must be answered by at once, is asked for on the window
  thread.
- Paste, Copy, Cut, the menus, Properties (Alt+Enter), dragging items out and
  the end of a rename ask the shell about the folder on the window thread. In a
  folder not on a drive of this PC's own, its server is asked first, on a
  worker, for 1 s at most: a late one is named in the status bar ("Can't reach
  \\server\share") and the command is not done.
- Yes to "Save these tabs?" (5.7) writes them as the window closes. A tab on a
  network folder, and the Tabs folder itself, are asked about first, on
  workers, for 3 s at most (Windows calls a window not responding after 5): one
  whose server hasn't answered by then keeps the window and is named in the
  status bar, as a save that fails does. Ctrl+S's save asks the same way before
  it writes anything, so the close, which waits for a save Ctrl+S still has
  going, never waits on a server for it; and it waits for such a save 3 s at
  most (one still writing to a server that stopped meanwhile would hold it),
  then keeps the window.
- A file in a folder on the network is opened only once a worker has found it
  there: its server may have stopped answering since the folder was read.
- If a load takes more than about a quarter second, the status bar says
  "Loading…" until the folder arrives or the load is replaced. Then it says what
  it said before ("Refreshed" after F5), unless the tab moved: a move clears the
  message.
- The shell is asked about the file types in a folder (their names and icons) on
  the loader thread too: a file type's icon handler, a DLL some program
  installed, can hang, and then it hangs the load, not the window. (Explorer
  hangs on such a folder.) That holds for the type's icon a file with an icon of
  its own shows until that comes (5.4): drawing a row asks Windows nothing.
- Known limit: once a folder has loaded, its modified time is read and its
  change watch set up on the window thread, and opening a shortcut reads the
  .lnk file there. A server that stops answering in those moments holds the
  window for Windows' own timeout (about 20 s); one that was off from the start
  never does, since the load itself fails on the loader thread. One that stops
  between a worker's answer and a drop or a save (above) holds it too. The same
  goes for the notes (5.12), whose file lies next to the exe:
  it is read on the window thread each time a window that only reads them
  comes to the front, and written there each time they are saved.

### 4.2 The newest request wins
- A new navigation (another folder, Back, another tab) replaces any load still
  running, and the old result is ignored when it arrives. The one exception is
  a tab switch's own read when a move takes over from it (below).
- A tab's folder, history and title change only once its new folder has loaded.
  A failed or slow load never leaves a tab half updated. A move that takes over
  from a tab switch lets the switch's own read go on: the tab shows what that
  read finds, own icons included, as soon as it is back, as the switch would
  have, and the move then goes on from that folder. If the move fails first,
  the tab is loading until the read is back, with the move's error, and an
  automatic refresh waits; its folder is not read a second time. A message
  shown meanwhile stays, so does what the address bar holds (5.3), and a read
  that comes back with an error shows the tab not available.
- Refreshes never pile up: refreshing while the folder is still loading starts
  nothing new, so holding F5 on a slow network folder starts one load. Nor do
  the moves of a held key: a repeat of Backspace, Alt+Left, Alt+Right, Alt+Up
  or Alt+Home while the folder it went to still loads does nothing, so a held
  key goes a folder at a time, each once it is there.
- An automatic refresh (the folder changed on disk) never cancels a navigation or
  interrupts a rename. It waits until they are done.
- A rename box open when a move lands goes with the rows of the folder that
  leaves, and the name typed so far is dropped, as by Esc: the move closed the
  box, not the user, so the file keeps its name. So it is when the saved tabs
  that Ctrl+O reads come in, when a path typed before turns out to be a file
  to open, when a move fails and the filter it cleared comes back (5.4), and
  when New folder's reply clears the filter to show the folder it made (5.8):
  those move the rows. So it is when the window closes, as the question it may
  ask (5.7) would take the focus and so give the file that name.

### 4.3 Tabs keep their folder
- A tab never changes its folder by itself, but for one whose folder has become
  a file (a refresh or a tab switch finds one there): that one shows the file's
  folder with the file selected, as a tab made on a file does.
  If the folder is unavailable
  (deleted, drive removed, network not connected yet), the tab stays on it with an
  empty list, and the status bar says
  `"<folder>" is not available: <Windows error text>   (F5 tries again)`.
  When the folder is back, F5 shows it and the message goes away.
- While a folder is not available there is nothing to act on: paste, new folder
  and the empty-space menu do nothing, its tab takes no drops, and none of them
  waits on the unreachable server (asking Windows about one can block for 20 to
  40 s).
- Going to a folder that can't be opened (typed, Back, a link) doesn't move the
  tab. It stays where it was, the status bar shows the error, and it beeps.
- A history entry whose folder is gone is dropped when Back or Forward fails on
  it, so Back and Forward can move past it.

### 4.4 No surprise windows
- Qoqdir shows no message boxes of its own for errors: they go to the status
  bar with a short beep. The only dialogs are the ones Windows shows for file
  operations the user started (progress, overwrite questions, confirming a
  permanent delete, Properties, Open With), the help (F1's keys and the
  command line's), and three questions: before closing a window with four or
  more tabs (5.7), before opening many files (5.4), and before a line of the
  notes runs a command or opens a file (5.12).
- An unreachable place never causes a Windows "can't access" window. A shortcut to
  a folder on a server that is off, for example, gives the status message; it is
  not handed to Windows.
- Folders always open inside Qoqdir, never in an Explorer window. That includes
  folders opened with the context menu's Open or Open in new window, through
  shortcuts, and with a shortcut's Open file location (the target's folder, with
  the target selected).

### 4.5 Live but calm
- Changes made by other programs (files created, deleted, renamed, changed) show
  up by themselves within about half a second, keeping the selection, focus and
  scroll position. A burst of changes causes one refresh, not hundreds, and the
  watch stays while the folder shown stays. When another folder is shown, a
  refresh asked for the old one is dropped, unless the old one's changes asked for
  it and the old one is in the new one. A notice the old watch sent before it went
  reads nothing. A change made while the folder was still being read is caught
  too: the folder's own modified time is compared once the watch is in place.
- If the shown folder itself is deleted or renamed by another program, the tab
  notices and shows the "not available" state (4.3).
- Plugging in or removing a drive updates the tree and This PC.

### 4.6 Selection and focus
- Going up (or back to a parent) selects the folder you came from.
- After a delete, the item that followed the deleted ones is selected, if the
  list has stayed on their folder; a folder shown since, even that one again,
  keeps its own selection.
- After creating or renaming an item, that item is selected. A new folder is
  selected, with its name box open, if the list has stayed on its folder while
  it was made, as after a delete; the box, which waits for the folder to be made
  and read (on a slow share), opens only if the user has not gone on to type in
  a box meanwhile.
- Something in the list always has the keyboard focus, so arrow keys work at once.
- Switching tabs brings back each tab's selection, focus and scroll position.
- When the window is activated again, the focus goes back where it was.

### 4.7 Fast with big folders
Targets on an ordinary SSD laptop with a folder of 10,000 files (faster is fine):
- Open and show the folder: under 1 s.
- Filter as you type: under 0.1 s per key.
- Sort by any column: under 0.1 s. Names compare by sort
  keys made once per name, in exactly the order Explorer uses. A folder is sorted
  as it is read, off the window's thread, so showing it costs no sort.
- Copy all 10,000 selected files to the clipboard (Ctrl+C): under 3 s, without
  freezing longer than that. Starting a drag, Delete or
  the context menu on 10,000 selected files also takes a few seconds at most.
- The copy or delete itself runs at Windows' speed (minutes for 10,000 small
  files), and the window keeps responding meanwhile.
- The window shows up well under a second after start. The first folder's rows
  showed 0.32 s after start, 0.1 s of it Windows starting the process: the
  first read runs while the Bookmarks watch and the address bar's completion
  are set up, and a folder's own watch waits until its rows are drawn.
- A folder with 20,000 subfolders (`C:\Windows\WinSxS` has that many) opens in the
  tree without the window waiting half a second: they go in a part at a time,
  about 30 ms of work each, with the window answering in between. Where an
  antivirus hooks every program, each insert costs 120 us, and 10,000 at once
  kept the window waiting 1.3 s; in parts it waited at most 0.12 s, and all
  were in after 1.3 to 1.4 s.
- A folder full of programs costs only the own icons of the rows on screen:
  `C:\Windows\System32` has about 700, and reading them all took about 2 s of
  CPU on each open and refresh. The rows scrolled to get theirs a moment later
  (5.4).

### 4.8 Never lose data
- Delete goes to the Recycle Bin. Shift+Delete deletes for good, after Windows'
  own question.
- Renaming to an empty name, or to the same name, does nothing.
- Files dropped back on the folder they are in do nothing, whatever key is held
  and wherever the drag comes from (this window, another Qoqdir window,
  Explorer), and so does a folder dropped on itself or on a folder inside it.
  Dropped on a folder in it, files go into that folder (5.8). A drag that can
  only make shortcuts is let through: a shortcut may go anywhere.

### 4.9 Quiet
- It beeps only for user errors (a bad path, an impossible action), and never in
  the self-test.
- Background work started from Qoqdir (copies, Properties windows, a save of
  the tabs, a delete, a new window, a terminal or a command being started) may
  finish after the main window closes. Closing the window doesn't kill it.

### 4.10 Crashes
- On an internal bug the program stops at once instead of running on with
  corrupt memory, and when it can, it writes the reason to
  `%TEMP%\qoqdir-crash.log`, after the time and the version, on one line: the
  fault's address, the failed check, or the exception a library error would
  have thrown, with its type and message. A fault
  inside a DLL (another program's shell extension, say) stops it and is logged
  in the same way, on any thread.
- Another program's message is never taken for a reply of Qoqdir's own:
  programs broadcast numbers in the range the window uses for its workers'
  replies, with anything in them, and the window takes the object a reply
  carries only when its own worker handed that over. A reply that carries no
  object, only how it went (Ctrl+S, a bookmark, a terminal, a new window), is
  marked as its worker's own.
- A window that answers nothing for 5 s (Windows calls it not responding) gets a
  line in the same log saying where its thread is: each frame of its stack as an
  exe offset or a DLL name, so a hung shell extension names itself. The program
  goes on; one line per hang. On an ARM64 PC, where the x64 exe runs under
  emulation, the walk can't unwind past Windows' own code there, and the line
  names only that.
- Long use leaves nothing behind: opening folders and tabs again and again
  doesn't pile up handles, GDI or USER objects (Windows lets a program have
  10,000 of each kind of window object, and then drawing fails).

## 5. Features

### 5.1 Window layout, top to bottom
As in Windows' File Explorer, the tabs come first, over the toolbar.
1. The tabs, with a "+" button at the right for a new tab (5.7), flat as the
   toolbar's. On Windows 11 they are the title bar, as in Explorer: Windows'
   own minimize, maximize and close buttons follow "+" at the row's right end,
   on a frame in the tab bar's gray, and the row is as tall as they are. Where
   there is no tab and no button the row is the title bar: a drag there moves
   the window, a double-click maximizes it, a right-click gives the window's
   menu, and its top edge sizes the window; a middle-click on the bar right
   of the tabs opens a new tab, as "+" does.
   Maximized, the buttons work up to the screen's top edge, close also in its
   corner, where the mouse stops. Windows 10, which can't colour a caption,
   and a high-contrast theme keep the window's own title bar over the tabs;
   there a double-click or a middle-click on the empty part of the tab bar
   opens a new tab.
2. Toolbar: Back, Forward, Up, Refresh and Home buttons (Explorer's own icons,
   from Windows' icon font, as tall as the text; Refresh does what F5 does), the
   address bar (it stretches), and the filter box, 120 pixels wide at 100%
   scaling. The buttons are flat, as in Windows' toolbars: the icon alone on the
   window's gray. Under the mouse a button is a clear light blue in a deeper
   blue frame, and pressed all the deeper blue: the blues Windows' toolbars show
   pressed, as their own pale hover blue hardly shows on the gray (a
   high-contrast theme keeps its own look). While empty, the filter
   box shows a small pale funnel from the same icon font at its right end,
   quieter than a word; typing hides it.
   Home (and Alt+Home) opens the Home folder in this tab: the user folder,
   unless the Home button's right-click menu chose another. "Make this folder
   Home" takes the folder shown (not This PC, nor a tab whose folder is not
   available); "Reset Home to user folder" goes back (greyed while it is). The
   status bar says what Home is now. The choice is saved in `qoqdir.ini` at once
   (5.11); a window open at the time keeps its own Home until it starts again.
3. The folder tree on the left with the notes under it (5.12), a splitter, the
   file list on the right. Ctrl+B hides the tree, the notes and the splitter
   (5.5).
4. Status bar: item counts and selection size on the left, messages on the right.

The window title is the folder's name alone (`This PC` for This PC), as in
Explorer; the window's icon says which program it is. Both show on the taskbar
and in Alt+Tab, and with the tabs in the title bar there only.
Back, Forward and Up are disabled when they can't do anything. Each of the five
buttons, and the filter box, has a tooltip that names it with its key ("Back
(Alt+Left)", "Filter (Ctrl+F)"), and screen readers read the same as its name.

### 5.2 Look
- Explorer's colours, so that Qoqdir looks like a part of Windows: the list,
  the tree and the notes are white, and round them (the toolbar, the gaps
  between the panels, the current tab) a light gray, RGB(243, 243, 243)
  (`#F3F3F3`). No dark mode. A high-contrast theme's own colours replace these,
  also when the theme is turned on while Qoqdir runs.
- A pale line runs under each row of the file list, RGB(229, 229, 229), so the
  eye can follow a row across the columns: horizontal only, and none below the
  last row. A selected or hovered row has none, as its own frame marks it, nor
  has the focused row while Windows shows its dotted focus frame (it hides it
  until a key is pressed). In a high-contrast theme the line takes the theme's
  gray text colour.
- A line of that colour marks where the panels meet: one between the tree and
  the notes under it, and one between those two and the file list, each in the
  middle of the gap there. No line where a panel is hidden.
- Tabs are all the same width: 150 pixels at 100% scaling while they fit, all
  narrower together as more open, down to 80; past that the bar scrolls, with
  arrows at its right end. Another tab made current (the wheel, a click, a key)
  changes only the two names the bullet moves between, and the bar scrolls no
  further than that tab needs to show whole: no other tab moves or is drawn
  again, so a fast wheel leaves the names readable.
- Qoqdir draws its two tab bars, for folders and for notes, itself, as
  Explorer's tabs look: Windows' plain tabs drew the current one hardly whiter
  than the others. The bar is a darker gray, RGB(227, 227, 227), and goes on
  behind "+"; the tabs that are not current lie on it with their names in
  RGB(96, 96, 96), a little lighter than the current tab's black name and
  still clear on the bar. The current tab is outlined in RGB(209, 209, 209) and joined
  to what is under it, in its colour: the toolbar's gray for the folders' tabs,
  the notes' white for theirs. Its name starts with a bullet ("•"), as
  Windows' menus mark the chosen option. In a high-contrast theme the theme's
  colours replace these. While files are dragged over another tab, that tab
  shows as the current one, to show where they will go.
- Tab captions are folder names, left-aligned; long ones are cut short with "…".
- List and tree use Explorer's visual style and the system font at the current
  DPI, and everything scales right when the window moves to a monitor with a
  different DPI (fonts, row heights, column widths). The list's column header is
  Explorer's own: white as the list, the sort arrow over the column's name.

### 5.3 Places and paths
- A location is a folder path (local, `D:\`, or UNC `\\server\share\...`) or
  This PC. This PC lists the drives with label and icon, and their Type column
  shows the drive type and "· <free> free of <total>".
- The address bar shows the full path, or "This PC".
- The address bar accepts:
  - a folder path: opens it in this tab;
  - a file path: Windows opens the file, and the tab stays where it is;
  - `%VARIABLES%`, forward slashes, quotes and spaces around the text, `D:` (for
    `D:\`) and `D:work` (for `D:\work`: from the drive's root, never from a
    folder Windows keeps for the drive), "This PC", and `..` inside a path;
  - `..` (up, like the Up button) or the name of a subfolder of the current
    folder: opened in this tab. The name of a shortcut (`.lnk`) there is its
    path, so one to a folder opens that folder in this tab too;
  - a path from the root without a drive (`\Windows`): on the current folder's
    own drive or share, as in Explorer;
  - a path with `\\?\` or `\\.\` in front (`\\?\UNC\server\share` for
    `\\server\share`): the same folder, shown the plain way. One with no
    plain way stays as it is: a volume's (`\\?\Volume{...}\`), and one with
    `\\?\` in front and a name that ends in a period or a blank (`data.`, as
    WSL can make one), which the plain way would make another name. Behind
    `\\.\` Windows drops that end all the same, so there the plain way is
    the folder it opens. `.` and `..` in it go by name, never past its root.
    Up from it is the plain way again where there is one: up from
    `\\?\C:\data.` is `C:\`, with `data.` selected;
  - anything else runs as a command, the way the Windows Run box (Win+R) would:
    `cmd`, `notepad file.txt`, a web address. It runs in the current folder,
    with its `%VARIABLES%` expanded as the Run box does. On This PC, or while
    the tab's folder isn't shown (it isn't available), it runs in the home
    folder, as Ctrl+` opens there: Windows would give it Qoqdir's own working
    folder, System32. If Windows can't run it, the status bar says
    `Can't find "<text>"` and it beeps.
    While a tab switch still reads the tab's folder, the list shows none, and
    a subfolder's name could not be told from a program's: Enter on anything
    but a full path or `..` waits until the folder is shown, then goes on as
    above. Going anywhere meanwhile, or that read failing, drops it, and so
    does Esc, or going on to something else before the folder is shown: the
    address bar no longer holding what was typed, or the focus gone from it
    (from the notes, for a line of the notes). Taken up then, it would take the
    focus from where the user went, or run what they put aside.
    One difference: text that starts with a full path is always a path, so
    `"C:\Tools\app.exe" file.txt` doesn't run (`C:\Tools\app.exe` alone does).
    A program named without a folder (`cmd`, `code`) is the one on the PATH, as
    the Run box finds it, never a file of that name in the current folder, where
    Windows would look first (a stranger's `cmd.exe` in Downloads would run). A
    document's name (`notes.txt`) still opens the current folder's own. A name
    has an extension as Windows reads one: none where a blank comes after its
    period, so `Mr. Smith` is a program's name, never a `Mr. Smith.exe` there.
    With several words, a first word that names something (a program on the
    PATH, a document that opens) is that, with the rest as its arguments:
    `notepad my notes.txt`. Only else is all of the line one name in the
    current folder, a document of several words (`my notes.txt`, `v1.2
    notes.txt`), and never one with a `\` or `/` in it: Windows looks in the
    current folder first and adds `.exe`, so `tool sub\x` would run a `tool
    sub\x.exe` put in a folder named `tool sub` there. A program on the PATH
    that does not start (a no to Windows' question for it) ends it there too:
    `regedit import.reg` opens no file of that whole name. A web address is
    one, blanks and all (`https://example.com/?q=two words`). A folder in the
    current folder, or a shortcut there to one, is never a name a command
    hands Windows, as its first word or all of the line: Windows would open
    it in Explorer (4.4). So `v1.2 notes.txt` beside a folder `v1.2` opens
    the document.
    Blanks around what is typed are no part of it, and nor is one pair of
    quotes around all of it, as around a path: `"cmd.exe"` is `cmd.exe`, and
    in quotes all of the line is one name, so `"notepad notes.txt"` opens a
    document of that name. Windows also reads a name without quotes inside it and without a
    period after it, so spelled that way (`"cmd" /k`, `cmd.exe.`) a name would
    get to the folder's file all the same: it is run from nowhere, and counts
    as not found.
    A web address that ends as a program's name does (`www.example.com`) is
    found as no program: Windows gets it with its scheme in front
    (`http://www.example.com`), as the Run box reads it.
  - A line that starts with `use` and holds a `{name}` has the notes'
    variables filled in first (5.12).
  - A path that doesn't work stays selected in the box, so it can be fixed, and
    so does a command that can't run, unless the focus went elsewhere before
    Windows answered (a folder on the PATH that doesn't answer makes it late).
  - Nothing, or only blanks and quotes: Enter goes nowhere, and the path comes
    back as on Esc.
- Folder names autocomplete as you type (Windows' own autocomplete).
- Esc in the address bar puts the current path back and returns to the list.
- What is typed there stays while folders load: the address bar changes only
  when the tab goes to another folder, another tab is shown, or Esc is pressed.
- Ctrl+Backspace deletes the word before the cursor, in the address bar and the
  filter box.
- Text dragged onto the address bar, from the notes (5.12) or from another
  program, replaces what it held: its first line only, selected and with the
  focus, so that Enter goes there or runs it. The drop itself runs nothing,
  and it is a copy: the text stays where it came from.
- Ctrl+` opens a terminal in the folder shown: Windows Terminal when it is
  installed, else cmd. While a tab switch still reads the tab's folder, it opens
  in that folder. On This PC, or in a tab whose folder isn't available, it
  opens in the home folder. Like a typed command, it is found and started on a
  worker (4.1).

### 5.4 File list
- Detail view with Name, Date modified, Type and Size (size right aligned, empty
  for folders). Icons are Windows' own: the type's icon shows at once, and files
  with their own icon (programs, shortcuts, icon files) get it a moment later
  without holding up the list. Those icons are read for the rows on screen, a
  screenful at a time as the list scrolls, as Explorer does (4.7); a refresh
  keeps the icons it has while it reads them again.
- Folders always come before files.
- A name that ends in a period or a blank (`data.`, as WSL can make one) is
  listed and opens as itself: Windows reads a plain path without that end
  (`data`), so such a folder is read with `\\?\` in front (5.3). Typed in the
  address bar as a subfolder's name, or a name or `.` typed in such a folder,
  it goes with `\\?\` in front too, as named. Windows'
  shell takes the name for that other item, or for none, so it is not handed
  one: Delete, Rename, Copy, Cut, Paste, New folder, Properties, the menus, a
  drag, opening a file, and a command or terminal started in such a folder do
  nothing, and the status bar says "Windows can't take a name that ends in a
  period or a blank". A drop there is refused, and such a folder has no
  change watch (F5 reads it again) and can't be bookmarked or saved as a tab.
- A name Windows takes for a device (`CON`, `PRN`, `AUX`, `NUL`, `COM1`,
  `LPT1`; on older Windows `COM0` too), which WSL or a checkout made on Linux
  can give a file, has no item in Windows' shell either. The same commands do
  nothing with it, alone or with other items, and the status bar says
  `Windows can't take "CON", a device's name`. Which names those are, the
  shell says: a name that could be one is asked about once, in the root of
  Windows' own drive, where the shell refuses a device's name before it looks
  for a file (not in the folder shown, whose server may not answer).
- Click a column header to sort, and click again to reverse. Name and Type start A
  to Z, Date and Size start with the newest or largest. Numbers in names sort
  naturally (`file2` before `file10`), ties go by name, and Type sorts by the type
  text shown in the column. The header shows the sort arrow. What is selected
  stays selected.
- Hidden files are hidden unless "show hidden" is on (Ctrl+H; the status bar says
  "Showing hidden files" or "Hiding hidden files").
- Filter: typing a character while the list has the focus moves it into the
  filter box, which filters at once; a word from an input method goes in whole. It
  matches anywhere in the name, ignoring case; with `*` or `?` it is a wildcard
  pattern (`*.pdf`: `*` is any run of characters, `?` one), and `;` separates
  several (`*.jpg; *.png`), the blanks round each no part of it. Matches show
  from the top, except that a highlighted item that matches stays highlighted
  and in view. Esc clears the filter, Down moves to the list, and Enter opens
  the focused item. Going to another folder clears the filter as the move
  starts, and letters typed while that folder loads filter it; refreshing the
  same folder keeps it. A folder that fails to open leaves the filter of the
  folder still shown, also when that move took over from another that was
  still loading.
- The two things Explorer users don't expect are said once per run, in the
  status bar: the first time typing moves to the filter box, "Typing filters the
  list; Esc shows all again"; the first Backspace that goes up, "Up (Alt+Left
  goes back)".
- Rename in place with F2 or the context menu: the focused item when it is
  selected, else the first selected, never one the keyboard left the focus on
  without selecting it (Ctrl+Down moves the focus alone). The name is selected
  without its extension, as in Explorer. Drives can't be renamed here.
- Opening (Enter or double-click):
  - one folder opens in this tab;
  - one shortcut (`.lnk`) to a folder opens that folder in this tab (Ctrl+Enter:
    in a new background tab). A shortcut to anything else, and `.url` web links,
    are opened by Windows. The context menu's Open on a shortcut does the same.
  - files are opened by Windows; opening more than 15 at once asks first (a
    held Enter's repeat is no answer, 5.9), and a folder chosen with them
    opens in a background tab if another tab came up meanwhile (a late
    reply, such as Ctrl+O's saved tabs). A shortcut among them to a file
    opens once its file is found, looked for off the window's thread (4.1):
    one whose file is gone opens nothing and asks nothing, and the status bar
    says why, as for a shortcut opened alone (4.4);
  - several folders open in new background tabs, one each;
  - Ctrl+Enter or Ctrl+double-click opens folders in new background tabs.
- Middle-click on a folder opens it in a new background tab.
- In front of the rows and the column header is a blank strip, an icon wide.
  It is the list's empty space, as the space below the last row is: pressed
  there and moved, the mouse draws Windows' box, which picks the files it
  touches. A click there picks nothing, a double-click opens nothing, a
  right-click gives the folder's menu, and the pointer over it lights no row.
  A row past its name (its date, type or size) is the row to a click, as all
  of it is, but pressed there and moved, the mouse draws the box too, from
  where it was pressed, as in Explorer, and the box picks the rows it
  touches anywhere.
  The rows' lines (5.2) run through it, so it reads as part of the rows: under
  every row there, also a selected one. Rows meet edge to edge, as in Windows'
  own list, so there is no space between them. The header's "Name" stands over
  the icons, as each other header stands over its column.
- The status bar shows `N items` (`N items (of M)` when filtered) and, with a
  selection, `K selected  <total size of the selected files>`.
- Ctrl+Shift+C copies the full paths of the selection as text, each in quotes,
  one per line, as Explorer's Copy as path does; with nothing selected, the
  folder's own path. The status bar says "N path(s) copied".

### 5.5 Folder tree
- Roots, in order:
  1. Bookmarks, the `Bookmarks` folder next to the exe (5.6);
  2. the user's Desktop, Downloads, Documents, Pictures, Music and Videos (those
     that exist, with Windows' names and icons);
  3. This PC with the drives, expanded at start.
- Subfolders are read when a node is expanded (never blocking, 4.1) and sorted
  naturally. Hidden folders aren't shown. A node has an expand arrow until it is
  known to have no subfolders.
- Collapsing and expanding a node again shows its subfolders as they are now.
- F5 (and Ctrl+R and the Refresh button) reads again every folder whose
  subfolders are shown, every one known to have none, and an empty Bookmarks
  (which keeps its arrow, 5.6). A folder whose subfolders are the same stays as
  it is; one whose subfolders changed shows them afresh, and what was open below
  it closes (an open list changed item by item is slow: Windows repaints it for
  each).
- The tree follows the folder shown: when its subfolders (or, under Bookmarks,
  its shortcuts) change, by Qoqdir or another program, its node is read again as
  F5 would. The Bookmarks node is followed whatever is shown, so a shortcut
  dropped on it, or made in its folder by another program, shows at once (a
  group folder inside Bookmarks is followed while shown, like any other). After
  a command from a node's menu, the node's parent is read again, so a folder
  deleted there leaves the tree. Its Delete is done as the list's is (5.8), off
  the window's thread (4.7), and the parent is read again once it is done. A
  change that comes while a node is being read gets it read once more after, as
  that read may have listed the folder before the change.
- Clicking a node, or moving to it with the keyboard, opens it in this tab, and
  clicking the selected node opens it again. Middle-click opens a new background
  tab. Moving the selection with the keyboard opens a folder or a folder
  shortcut, but not a shortcut to a program or a web page: those open only on a
  click, Enter, or the menu, so arrowing through Bookmarks starts nothing. A
  shortcut that says it leads to a folder but leads to a file (a stale one, one
  saved for a tab that was a file) opens nothing when moved onto that way.
- Right-click gives Windows' context menu for that folder (Open opens here, Open
  in new tab or window opens a background tab).
- Files dropped on a folder in the tree are copied or moved there as dropping on
  that folder in Explorer would, asking first as 5.8 says; dropped on a bookmark
  shortcut to a folder that is there, they go to that folder (read from the
  shortcut alone).
  The node under the pointer lights up, and a closed folder opens after about
  0.7 s, so the folders inside it can be reached. Only folders on local drives
  take drops: not This PC, not a shortcut to a file or a web page, nothing on
  the network (a server that is off would freeze the drag), and not a folder
  the files would go back to (4.8). While the drag is over a node that refuses,
  the status bar says why: "Only a folder on this PC takes a drop", "The files
  come from there" or "A folder can't go into itself". Over a node that takes
  the drop, or once the drag is over the list or a tab, that goes. A drag
  released over the node that refuses leaves it, saying why nothing was
  dropped.
- Backspace in the tree goes up.
- The splitter sets the tree's width, which is remembered; a drag past the
  window's edge keeps the width shown, not one past it.
- Ctrl+B hides the tree and the splitter, and the list takes their place: for
  a picture of the folder alone, or for good, as it is remembered (5.11).
  Ctrl+B again shows the tree as wide as it was. The status bar says "Folder
  tree hidden; Ctrl+B shows it" or "Showing the folder tree". A hidden tree
  still follows the folder shown; the focus goes from it to the list, and Tab
  passes over it.

### 5.6 Bookmarks
- Bookmarks are ordinary files: `.lnk` shortcuts and `.url` links, and plain
  subfolders for grouping, in the `Bookmarks` folder next to `qoqdir.exe`. There
  is no bookmark database or special format: they are added, renamed and deleted
  like any file: Alt+drag a folder into Bookmarks, or choose "Bookmark this
  folder" on its tab's menu, which writes the shortcut and shows it in the tree.
  The shortcut is named after the folder; one for another folder of that name
  is "logs (2)" and so on, even while the first is still being written (on a
  server that is off that takes a while), in this window or another.
- The Bookmarks node is open at start and lists its subfolders and then its
  shortcuts; while empty it keeps its arrow, and shows the first bookmark as
  soon as it is made. A folder inside Bookmarks lists its own the same way when
  expanded, so bookmarks can be grouped. Shortcuts show the name and icon Windows
  gives them ("Work", not "Work.lnk") and have no expand arrow.
- Choosing a bookmark shortcut in the tree works like opening it in the list
  (5.4): a folder opens in this tab, anything else is opened by Windows, and an
  unreachable folder gives the status message, never a Windows popup. Choosing
  one with the keyboard opens only a folder shortcut; a program or web link
  needs a click, Enter, or the menu (5.5). Middle-click (or Open in new tab)
  opens a folder in a new background tab; on any other bookmark it does
  nothing, as on a file in the list.
- A shortcut made on the same drive as its target also remembers the way from
  itself to the target (Windows stores that). When the drive letter in the full
  path is gone, that way is tried, so bookmarks and saved tabs on a flash drive
  keep working when the drive comes back under another letter. A drive that is
  there is never asked here: a sleeping disk or a server that is off would
  freeze the window (4.1, 4.4).
- The Bookmarks folder is created if missing. If it can't be created, the app
  still runs.

### 5.7 Tabs
- Any number of tabs. Each has its own folder, Back/Forward history and
  remembered view (selection, focus, scroll). A tab shows its folder's name,
  cut with "…" where the tab is too narrow, at the left of the tab; an `&` in
  the name shows as any other character.
- New tab (Ctrl+T, "+", or a middle-click on the empty part of the tab bar,
  5.1) opens Home (5.1), as a new tab in
  Explorer opens its start page, and switches to it. "Duplicate tab" on a
  tab's menu opens that tab's folder in another. A double-click on a tab only
  presses it.
- Every new tab (Ctrl+T, "+", a middle-click, Ctrl+Enter, "Duplicate tab") goes
  at the end of the tab bar, so the newest is always the last one.
- Close a tab with Ctrl+W, a middle-click on it, or its context menu. The last
  tab can't be closed. A second middle-click at once where a closed last tab
  was opens no tab, so quick clicks that close tabs from the end open none.
- Tab context menu: "Duplicate tab", "Close tab   Ctrl+W", "Close other tabs"
  (disabled when there is only one), then "Bookmark this folder", "Save tabs
  Ctrl+S" and "Open saved tabs   Ctrl+O".
- Switch with a click (a tab becomes current as the button goes down), the mouse
  wheel over the tabs or above them up to the window's top edge, where a
  maximized window's tabs meet the screen's (up: the tab to the left; it stops
  at either end), Ctrl+Tab
  and Ctrl+Shift+Tab (they wrap around), Ctrl+1 to Ctrl+8 (that tab, or the
  last), Ctrl+9 (the last tab).
- Move a tab by dragging it along the bar: it moves past another tab once the
  pointer is beyond that tab's middle, so a slip during a click moves nothing.
  Ctrl+Shift+PgUp / Ctrl+Shift+PgDn move the current tab one place.
  A moved tab keeps its folder, history and view (nothing reloads) and stays the
  current tab. The order is the one Ctrl+S saves.
- Drop onto a tab: dragging files over a tab shows it as the current one while
  they are over it (the real current tab keeps its bullet), and dropping copies
  or moves them into that tab's folder as dropping on that folder in Explorer
  would, asking first as 5.8 says (Shift, Ctrl and Alt work as usual). Not onto
  This PC, not onto a tab whose folder hasn't loaded here yet or failed, and not
  back into the folder the files come from (4.8). A tab on the network takes
  the drop only once its server has answered in this drag (4.1).
- Tabs aren't remembered between runs by themselves. Ctrl+S saves them as
  shortcuts in `Bookmarks\Tabs`, numbered in tab order ("1 logs.lnk"); it replaces
  the shortcuts there (the status bar says so) and leaves anything else. The new
  set takes the old one's place only once all of it is written: a save that
  can't write every tab (a folder's name too long for a file name, a full disk)
  leaves the set saved before and says "Can't save every tab in
  Bookmarks\Tabs", and one cut short (a shutdown) leaves it too, perhaps with
  some of the new shortcuts beside it, named as "1 logs.lnk.new"; the next save
  removes those first. Ctrl+O
  opens their folders as tabs after the open ones, skips any already open, and
  shows the first new one. Renaming the folder keeps a set. Both work on a worker
  thread, since a folder may be on a server that is off. A save asks each tab's
  server first, for 3 s at most, as the close does (4.1): one that hasn't
  answered makes it write nothing and say "Can't save every tab in
  Bookmarks\Tabs". A held Ctrl+S saves once, at the press. Saves to one Tabs
  folder take turns, in every window and copy of Qoqdir: a later one waits for
  the one still writing and then replaces its set, and Ctrl+O reads the set
  only between saves. A save that finds an old shortcut it can't delete
  (read-only) writes nothing and keeps the old set.
- Closing a Qoqdir window with four or more tabs open asks "Save these tabs in
  Bookmarks\Tabs before closing?": Yes saves them (here and now, after any save
  Ctrl+S still has going, in this window or another, so this set is all that
  is left) and closes, No
  closes, Cancel keeps the window. If Yes can't save them all (a Bookmarks
  folder that can't be written), the window stays and the status bar says
  "Can't save every tab in Bookmarks\Tabs"; if a tab's server doesn't answer
  within 3 s (4.1), it stays and says "Can't reach \\server\share, so the tabs
  are not saved", and nothing is written. With fewer tabs it closes at once;
  a shutdown never asks (5.11). A window closed while others stay open asks
  too: the set in it would be lost all the same. The self-test never shows a
  box that waits (7.2), so the box is checked by hand, and what follows from
  each answer by the self-test.

### 5.8 File operations (all done by Windows)
- Copy, cut and paste: Ctrl+C, Ctrl+X, Ctrl+V. The clipboard works with Explorer
  both ways. Paste is Windows' own paste (progress, conflicts, undo). The status
  bar says "N item(s) copied" or "N item(s) cut".
- Delete goes to the Recycle Bin without a question; Shift+Delete deletes for
  good after Windows' question. Where there is no Recycle Bin (a network share,
  some USB sticks), Windows asks before it deletes for good.
- Rename: F2 (5.4). On a name already taken Windows asks, as in Explorer, whether
  to use "b (2).txt", and it asks about a changed extension too. The self-test
  never shows a box that waits (7.2), so those are checked by hand.
- New folder: Ctrl+Shift+N creates "New folder" (or "New folder (2)" and so on),
  off the window's thread (4.1), then selects it and starts renaming it (4.6).
  When it can't, the status bar says why.
- Context menus: right-click on items gives Windows' full context menu for the
  selection (Shift+right-click gives the extended menu). Right-click on empty
  space gives Paste and Paste shortcut (greyed when no files were copied; Paste
  does what Ctrl+V does), Open in new window (the folder in a second Qoqdir
  window, a title bar down and right of this one and the same size, maximized
  if this one is; back at the top left of the screen where it would go off
  it), Open in Explorer and Search in Explorer (Windows Search scoped to the
  folder: both for what Qoqdir leaves to Explorer, 6), then the folder's own
  menu from Windows (New, Properties...). Windows' folder menu has no Paste or
  Paste shortcut, because Explorer adds them itself, so Qoqdir adds them too. Like Explorer, Ctrl+C marks the files
  "copy or link"; otherwise Windows refuses Paste shortcut. The Menu key or
  Shift+F10 opens the menu for the focused item. Owner-drawn and cascading menus
  (Send to, New, Open with, other programs' entries) must work.
- Properties: Alt+Enter.
- Drag and drop: drag files out of the list to any program or folder (copy,
  move, link; a drive from This PC copy and link only, as in Explorer), and
  drop files from anywhere onto the list (the current folder),
  onto a tab, or onto a folder in the tree (5.5). A right-drag gives Windows'
  drop menu, and so does a plain drop into Qoqdir that could move files (Copy
  here, Move here, Create shortcuts here, Cancel), so nothing moves by accident.
  While that menu is up, the row, folder or tab the files were dropped on stays
  lit: the menu doesn't name the folder.
  With Ctrl, Shift or Alt held, a drop copies, moves or makes shortcuts at once,
  as the key says, and one that can only copy (from a zip folder or a web page)
  copies at once. Dropped outside Qoqdir, files go as that program decides.
- A folder in the list takes a drop too: while files are dragged over its row,
  the row lights up, and the drop goes into that folder, asking first as above.
  So does a shortcut to a folder on a local drive, for its target, as in the
  tree (5.5). What a drag carries is read from the drag itself, so wherever it
  comes from, a folder it carries takes no drop and its row doesn't light up,
  and over a file or the empty space of the folder the files are in, nothing
  happens (4.8).
- Over a file's row, the column header or the empty space, the folder shown
  takes the drop, as it does over a shortcut whose folder is gone. In a folder
  on the network no row takes a drop, only the folder shown: each row would be
  asked about as the pointer crosses it, and a server that stops answering
  would hold the window (4.1). The folder shown takes it once its server has
  answered in this drag (4.1).
- While a drop would ask, the tip under the dragged files says "Copy or move to"
  the folder, with no icon, not Windows' "Move to" with its arrow: none of
  Windows' icons says that a menu comes. With Ctrl, Shift or Alt held it is
  Windows' own again.
- Undo is Windows' own: Ctrl+Z on the desktop or in an Explorer window takes
  back Qoqdir's last rename, move, copy or delete too, since Windows keeps one
  undo list for the session. Windows lets no other program trigger it, so Qoqdir
  has no undo of its own.

### 5.9 Keys and mouse
Anywhere in the window:

| Keys | Action |
|---|---|
| Ctrl+T / Ctrl+W | new tab (on Home) / close tab |
| Ctrl+S / Ctrl+O | save the tabs (in the notes: the notes, 5.12) / open the saved tabs |
| Ctrl+Tab, Ctrl+Shift+Tab, Ctrl+1 to 9 | switch tab |
| Ctrl+Shift+PgUp / Ctrl+Shift+PgDn | move the tab left / right |
| Ctrl+L, Alt+D, F4 | address bar (text selected) |
| Ctrl+F, F3 | filter box |
| F5, Ctrl+R | refresh the list and the tree (5.5); the status bar says "Refreshed" |
| Ctrl+H | show or hide hidden files |
| Ctrl+B | show or hide the folder tree (5.5) |
| Ctrl+M | show or hide the notes (5.12) |
| Ctrl+` | a terminal in the folder shown (5.3) |
| Alt+Left / Alt+Right / Alt+Up | back / forward / up |
| Alt+Home | the Home folder (5.1) |
| Mouse back and forward buttons | back / forward |
| F1 | the keys help (5.10) |
| Tab, Shift+Tab | move the focus: address, filter, tree, notes, list |

In the file list:

| Keys | Action |
|---|---|
| Enter / Ctrl+Enter | open / open in a new background tab |
| Backspace | up |
| Delete / Shift+Delete | recycle / delete for good |
| F2 | rename |
| Ctrl+Shift+N | new folder |
| Ctrl+A | select all |
| Ctrl+C / Ctrl+X / Ctrl+V | copy / cut / paste |
| Ctrl+Shift+C | copy the paths of the selection, or of the folder (5.4) |
| Alt+Enter | properties of the selection, or of the folder when nothing is selected |
| Esc | clear the filter |
| any character | start filtering |

Keys are handled only for Qoqdir's own window. Dialogs opened from it
(Properties, copy progress) keep their own keys.

A held Enter repeats, and Enter (with Ctrl or Alt too) does what it does once,
at the first press: the repeats go on into nothing that takes the focus then,
such as the list after a folder opened from the address bar or the notes, or
a question Qoqdir asks then: before a line of the notes runs (5.12), or
before more than 15 files open (5.4). In the notes, Enter alone types new
lines as ever.

### 5.10 Command line
Options start with `-`, and the folder options take their folder after `=`.
No console window appears.

```
qoqdir [options] [folder ...]

  {folder}           open the folder in a tab (relative paths work: qoqdir .)
  {file}             open the file's folder in a tab, with the file selected
  --tab="{folder}"   the same: --tab="D:\logs"
  -t="{folder}"      short for --tab=: -t="D:\logs"  -t="C:\My Files"
  -h, --help, -?     print the command-line help
```

- `-t=` and `--tab=` are the safe forms for scripts: all after `=` is the
  folder, even a name that starts with `-`. `--tab=` arrives whole in cmd,
  Windows PowerShell 5.1, PowerShell 7 and Git Bash, with PowerShell's variables
  filled in; Git Bash leaves `~` after `=` as it is (`"$HOME"` works). `-t=`
  does too when the folder is quoted. Unquoted, PowerShell reads `-t=...` as a
  switch of its own: a dot ends the switch's name (`-t=my.folder` arrives as two
  arguments) and a variable in it isn't filled in. Git Bash turns an argument
  that starts with `/` into a path, so there is no `/t`.

- Each folder opens once, in the given order (the same folder twice, in any
  letter case or with a trailing backslash, gives one tab). The first is shown.
- With no folders, Home opens (5.1): the user folder, unless another was
  chosen. A chosen Home that can't be read as the window starts (a network
  drive that is off, a folder since deleted) gives way to the user folder, and
  the status bar says why; it stays Home.
- A file opens its folder with the file selected, as `explorer /select,` does.
  That it is a file is found when its tab loads, so a path on a server that is
  off still never holds the start (4.1); a folder opened in that tab before
  then is shown instead.
- `qoqdir .` opens the terminal's current folder, and `D:` means `D:\` (and
  `D:work` `D:\work`).
- A folder that can't be opened still gets its tab, in the "not available" state
  (4.3). That helps with network drives that connect later.
- `-h`, `--help` and `-?` print the command-line help and exit with 0. An
  unknown option prints "Unknown option: -x" above the help and exits with 1.
  The help goes to the output if it was sent somewhere (a file, a pipe, `nul`),
  else to the terminal it was typed in, else (a shortcut, Run) to a box titled
  with the version. cmd and PowerShell don't wait for a window program, so they
  may be waiting for the next command before the help: then the help goes below
  that line. PowerShell (powershell.exe or pwsh.exe) also gets an Enter, so a
  fresh input line follows the help: its input line would otherwise be drawn
  over the help as soon as a key is typed. The Enter is typed only at
  PowerShell's own prompt (`PS C:\> ` before the cursor), so a script's
  question (Read-Host, a confirmation) or text typed ahead never gets it. cmd
  gets none, as it draws nothing
  over the help, and nor does a `.bat` file, where a `pause` after qoqdir would
  take it.
- The command-line help is short, in plain words, at most 72 columns: version,
  usage, options, examples, notes on quotes and scripts, and the files next to
  the exe.
- F1 shows the keys help over the window: the main keys of 5.9 in three groups
  (navigation, tabs, files), the most helpful first in each, so what Explorer
  users wouldn't guess (typing to filter, Backspace for up, Alt+drag onto
  Bookmarks, saving tabs, Ctrl+H) comes before what they know. One action a
  line, named as in the menus, with its main key; "or" adds a second key only
  when it does what the first can't (Ctrl+F filters from anywhere). Explorer's
  other keys for the same things work but aren't listed, nor are Enter and
  Ctrl+C. No tab stops: a message box lines up columns in one font only. It
  ends with the command line by example and "More detail: type qoqdir --help in
  a terminal".
- When the first folder shows at start, the status bar says "F1 shows the
  keys", unless it says something else by then; a folder that fails to open
  says why instead.
- `--selftest` runs the self-test (7.2) in `qoqdir-test.exe`; the exe users get
  treats it as an unknown option. It isn't in the help.

### 5.11 Settings (`qoqdir.ini`)
Saved when the window closes or Windows shuts down, and loaded at start:
- window position and size (the normal, restored size, on the screen: a taskbar
  at the top or left doesn't move it at each start) and whether it was
  maximized (also when it was minimized from maximized). Windows maximizes a
  window only by giving it the focus, so one a script starts with no focus
  (7.3) shows at its normal place; as it closes, a saved "maximized" stays,
  unless it was maximized meanwhile;
- tree width, the notes' height, and whether the tree and the notes are shown;
- the note shown (`NotesPage`, from 1; past the last note, the last, 5.12);
- column widths (stored independent of DPI);
- sort column and direction;
- show hidden files;
- Home (`Home=`, 5.1), when one was chosen: written as it is chosen, not as the
  window closes. Before the first one is written, a file in the system's code
  page, or one saved by hand as UTF-8 with its mark, is turned into UTF-16, all
  its keys kept, so that a folder name in any script comes back whole; Windows
  then keeps the file so. By hand: a full path, in quotes or not;
- whether a line of the notes asks before it runs a command or opens a file
  (`AskNotes`, 5.12). This one is written when "Don't ask again" is chosen,
  and as a window closes only into a file that has none (as `AskNotes=1`):
  else a window that still asks would undo another one's choice as it
  closes, and one that no longer asks an `AskNotes=1` the user wrote.

Nothing else: no tabs, and no path but Home. A saved network path could be
unavailable at the next start, and a predictable start is better: one for Home
gives way to the user folder (5.10). Missing or broken values fall
back to the defaults, and a missing or read-only file is never an error. A
saved place has to be on a monitor with its size cut to what a window can
have: a width far over the screens' would reach one from anywhere. A
window started with a place and size of its own (in its `STARTUPINFO`, as Open
in new window starts one, 5.8) opens there instead of at the saved place, when
that is on a monitor.

### 5.12 Notes
- A plain text board under the folder tree: a place to type, and to keep text
  and paths. It is Windows' rich edit box set to plain text: what is typed or
  pasted has no fonts, colours or pictures. While empty it shows the word
  "Notes", as pale as the filter box's funnel (5.1).
- It is 190 pixels high at 100% scaling to start with, the strip of its notes
  (below) at the top. Dragging the line between the tree and the notes changes
  the height, which is remembered (5.11): at least 60 pixels under the strip,
  and no more than leaves the tree 100.
- Several notes. A strip of tabs names them, with a "+" last, and the box
  shows one. A note's name is its first line with text, blanks round it
  dropped and cut to 100 pixels at 100% scaling ("…" where cut); one with no
  text shows its number. The name follows the first line as the note is
  saved, two seconds after the typing rests, not at each key, so the tabs
  stand still while it goes on. A click on a tab shows that note, and the
  mouse wheel over the strip the one before or after; Ctrl+PgUp and
  Ctrl+PgDn in the notes do the same. "+", or the wheel or Ctrl+PgDn past the
  last note, shows a new one, empty; while the last note is empty, that one,
  so no empty note is made or written. A note left empty goes when another is
  shown, and the ones after it move up; the only note stays. What was typed
  in a note is saved as another is shown, and Undo starts afresh there: it
  can't bring one note's text into another. A note shown again has its caret
  and the lines in view where they were, while the window is open. The mouse
  resting on a tab shows that note's name cut at 60 characters instead
  ("Empty note" when it has none), and on "+" "New note". The note shown is
  remembered (5.11). There are 1000 notes at most: "+" makes no more.
- Text can be dragged in from another program, out to one, and from one place
  in the notes to another. Files and folders dragged in, from the file list or
  from Explorer, leave their full paths, a line each, where they are dropped:
  after text in a line, they start a new one.
  Every drag is a copy: dragged text stays where it was, and files are only
  read, never moved, whatever key is held or mouse button used (a drop made
  with the right button opens no menu). Copied files pasted into the notes
  leave their paths the same way. A path in the notes is text, and dragged out
  it is text, not the file. Dragged onto the address bar, it is put there to
  go to or to run (5.3).
- Ctrl+Enter takes the line the caret is in (with lines selected, the first of
  them) to the address bar and goes on
  from there, as if it had been typed (5.3): a folder opens, a command runs.
  It goes on from the folder shown when it was taken: when another tab came
  up while it asked, a command runs in that folder all the same, and a
  shortcut to a folder opens it in a background tab. An
  empty line, or one of only blanks and quotes, does nothing. The line is not
  left in the address bar, however it ends (a path that can't be read, a
  program not found, a no): the folder's path is back there at once, as Enter
  there would run the line unasked.
- Before such a line runs a command or opens a file, Qoqdir asks: "Run this
  line from the notes?" or "Open this file from the notes?", with the line
  shown whole, in rows of 80 characters (an emoji's two halves stay in one
  row). The user did not type it just now:
  any program can write the notes' file, and text comes into the notes by
  drag and by paste. Run (or Open), which Enter presses, goes on. Cancel or
  Esc does not, and the status bar says "Not run" (or "Not opened"). A held
  key's repeat is no answer: the Ctrl+Enter or Enter that asked, held a
  moment longer than the keyboard's repeat delay, does not answer too. A line of
  over 500 characters, more than the box shows whole, is not run: "Too long
  to run from the notes". Nor is one with a character that does not show,
  which the box could not show as it is: a control character other than a
  tab, or one that turns the writing round, as U+202E makes `txt.exe` read
  `exe.txt`, or a filler, joiner, variation selector or tag character that
  shows as nothing ("A character in it does not show: not run from the
  notes"). Both limits hold also where the notes don't ask (AskNotes=0).
  Going to a folder asks nothing. "Don't ask again"
  in the box ends the asking: it is kept as `AskNotes=0` in `qoqdir.ini`
  (5.11), and `AskNotes=1` there brings the question back.
- Variables. The notes set them in one block, in any note (all of them are
  read as one text, the page break between two ending a line): the lines
  between a line `set on` and the next line `set off` (each alone on its
  line, blanks around it aside), a line each as `kind name = value`, with
  empty lines allowed between them. A name is English letters, digits and
  `_`, told apart by letter case, and set once. The kind says what the value
  may be:
  - `number`: digits, with one period among them at most (`3`, `1.25`);
  - `name`: letters and digits of any language and `_ - .`, the first neither
    `-` nor a period (`server01`);
  - `path`: a full path as Windows itself writes it, on a drive or a share
    (`D:\my work`, `\\server\share\dir`, `E:\`): no `..`, no `/`, and none of
    the characters that no file's name has (`" < > | ? *`, a second `:`); no
    device either (`\\.\pipe\x`), and no server without a share. A
    backslash at its end is dropped, and the drive's letter is a capital.

  No value is empty, holds a quote, or starts with the `-` or `/` that makes
  an option of a word. Nor does one hold a character that Windows would hand
  an older program as a plain sign: such a program reads its command line in
  the system's code page, where a full-width quote becomes a plain one and the
  word would end there. A letter with no place in that code page does pass,
  and reaches such a program as "?": refused, Chinese folder names could be
  no values on a PC set to a Western code page.
  One line that is none of these, a name set twice, a `set on` with no
  `set off` or a second `set on`, and no variable is set at all: a value
  never comes from half a block. The status bar says what is wrong when a
  line asks for a variable: "Not a setting: nubmer tries = 3", "Not a number:
  3x" (or "name", "path"), "Set twice: proj", "\"set on\" has no \"set off\""
  (said before any other: the lines after the block are no settings), "The
  notes have a second \"set on\"".
  A line of the block itself, `set on` and `set off` among them, is nothing to
  go to or to run, and nor is one of a later block: Ctrl+Enter on it asks
  nothing, and the status bar says how the block stands, "4 variables set" or
  what is wrong in it.
- A line that starts with the word `use` and has a `{name}` in it has each
  `{name}` filled in with its value: a line of the notes (Ctrl+Enter), and
  one typed or dropped in the address bar alike, after its `%VARIABLES%`
  (5.3). A `{name}` is a name between braces; other braces are text, and so
  is a line with `use` but no `{name}`. Every one has to be set: "{porj} is
  not set". A line without `use` is as typed, but with the `{name}` of a set
  variable in it it stops, as the word was forgotten: "Put "use" in front to
  fill in {proj}". While the block is wrong, every line with a `{name}` in it
  stops, and says what is wrong there.
  - A variable in the line's first word makes the line a path: the values go
    in as they are, and it opens the folder or the file, or says "Can't
    find". It is never run as a command, so a program's name never comes from
    a variable. The first word is taken as the words below are, so one in
    quotes is all they hold (`use "my {x}" y`).
  - Else the line is a command. Its first word is the program, as typed, and
    the others are its arguments. A word ends at a blank, or is what one pair
    of quotes holds. A value stays in the word its `{name}` is in: a word with
    a blank in it gets quotes, with the backslashes it ends in doubled, so
    that Windows' rules for a command line give it back whole (`"{usb}"` of
    `E:\` is `"E:\\"`). Quotes anywhere but round a whole word are refused
    ("In a "use" line, quotes go round a whole word"), and with them a quote
    after a backslash: where a word then ends is not the same to every
    program. A value is not read again: nothing in it is a `{name}`, a quote
    or a blank to split at. `{usb}\x` of `E:\` is `E:\x`.
  - A shell reads its arguments as commands, so a program that is one gets a
    value only as one plain word: cmd, powershell, pwsh, wt and a `.bat`,
    `.cmd` or `.ps1` file when every value is letters, digits and
    `\ . _ - :`; bash, sh and wsl when it is that without the `\`. Else
    nothing runs: "Not run: a shell gets a variable only as one plain word".
    The program is known once it is found (5.3), so this comes after the
    question. No such list is complete: for a program that runs its arguments
    in a way of its own, the question is the check.
  - Such a line asks as a line of the notes does, typed in the address bar
    too: its values were not typed just now either. The question shows the
    line with the values in. Typed by hand, a line that goes no further (a
    no, or a line that can't be filled in or shown) stays in the address
    bar, selected, to be put right, as a path that doesn't work does (5.3).
    A line of the notes is not left there at all (above).
  - When a word of the command with a value in it names all of a drive, a
    share or the home folder, as Windows reads it, from its start or from
    where a value in it starts (the two slashes before a server's name with
    it, but not the `//` of a web address's `http://`): `E:\`, `E:`, `E:/*`,
    `E:\x\..`, `--out=E:\`, `E:.` and `E:*.*` (from E:'s root), and with `d`
    set to `E` and `host` to a server, `-o{d}:\` and `--to=//{host}/share`. A
    drive is a letter: `3:` is none. The word is also read as an older
    program gets it, in the system's code page (above), so a full-width `Ｅ`
    counts as E: with `d` set to `Ｅ`, `{d}:\` is all of E:\. The question
    is then "This line works on all of E:\. Run it?". It is asked after
    "Don't ask again" too, which that box does not offer, and there Cancel
    is what Enter presses.
- The text is kept in `qoqdir-notes.txt` next to the exe, as UTF-8, with a
  page break (U+000C, form feed) between each note and the next: another
  editor shows them one after another. A page break typed or pasted into a
  note is saved as a blank, as it would start another note. A byte
  order mark at its start, which some editors write, is no part of the notes:
  unseen, it would be the start of their first line. A CR, an LF or both end
  a line there, and a CR CR LF is two line ends, as other editors show it: a
  program that sends "\r\n" through a text-mode stream writes it, and the box
  would drop it, line ends and all. It is saved
  by itself two seconds after the last change, and when the window closes or
  Windows shuts down. A file that can't be written any more (its share or
  stick went and came back) is opened afresh once; a save that still fails
  says "Can't save the notes". Ctrl+S in
  the notes saves them at once and says "Notes saved": there it does not save
  the tabs (5.7), whose saved set a slip of the hand would replace. A window
  closed while its notes can't be saved stays, once, and says "Can't save the
  notes: closing again loses what was typed in them".
- A notes file that is not UTF-8 text, or has a NUL in it (another editor saved
  it as UTF-16 or in a code page), is shown to read only and never written:
  read as UTF-8 and saved back, its text would be lost. Given the focus, the
  notes say "The notes' file is not UTF-8 text: here it can only be read". So
  is a file of UTF-8 text with characters the box changes as it takes them:
  U+2028, U+2029 and a vertical tab become line ends, and a bell, U+FFFD and
  the like (U+FFF9 to U+FFFC, U+FFFE, U+FFFF, U+FDD0) blanks; saved, the
  change would be the file's. So is a file of more than 1000 notes, of which
  the first 1000 are shown: the page breaks past the last are characters the
  notes can't keep (a million notes took 40 seconds to show). There the notes
  say "The notes' file has characters the notes can't keep: here it can only
  be read". The
  file is not kept open then, so the editor can save it as UTF-8, and the
  notes are taken to write as a second window takes them (below). So it is
  with a file that opens but can't be read (another program locked it, a stick
  failed): the box would not hold what the file does, and a save would write
  over it. Given the focus, the notes say "The notes' file can't be read: here
  they can't be changed".
- One window has the notes to write: the first one started. It keeps the file
  open, so that no second window can write over its text (another program can
  read the file meanwhile, not write it). A later window shows them to read
  only: text can be copied and dragged from them, Ctrl+Enter works and each
  note can be shown, nothing can be typed or dropped, and "+" makes no new
  note. They are read from the file again each time that
  window comes to the front, and once more two and a half seconds later, when
  a change the first window had not saved yet is in the file. Given the focus,
  or on Ctrl+S or "+", they say "These notes are another Qoqdir window's: here
  they can only be read". The first window lets the notes go as it closes,
  before any copy it started is done. The next window takes them over to write when
  it comes to the front (at once, or two and a half seconds later if the first
  was still going) or when its notes get the focus, and says "The notes are
  this window's to write now". A window in a folder
  that can't be written to shows them the same way if their file is there;
  without one it has no notes, and Ctrl+M says "No notes here: this folder
  can't be written to".
- Ctrl+M hides the notes and shows them again ("Notes hidden; Ctrl+M shows
  them", "Showing the notes"), and that is remembered (5.11). They lie under
  the tree and go with it when Ctrl+B hides it; Ctrl+M then brings both back.
- In the notes, the keys and the right-click menu are an edit box's (Undo, Cut,
  Copy, Paste, Delete, Select All), and the menu ends with Sort A to Z and Sort
  Z to A, greyed while the note is empty or the notes can only be read. A sort
  takes the lines the selection touches, whole (one it only reaches the start
  of stays out), or with nothing selected all the note's lines, and sorts them
  as Excel sorts a column. A line that Excel, set to English or Chinese
  (Taiwan), takes for a number as it is typed comes first, by its value:
  digits with a decimal point, commas between groups of three and an exponent
  (`1,234.5`, `1e3`); a sign, `$`, `NT$` or `€` before them; `%` before or
  after them, but not with money; brackets round them for a negative number,
  with no sign then; full-width characters as plain ones. Then text, upper and
  lower case alike, letter by letter (`item10` before `item2`, as Excel has
  it), in the order of Office's editing language, which Excel sorts in
  (Chinese (Taiwan): Chinese by strokes), or of Windows' own without Office.
  Blank lines go last, lines of blanks too, which Excel takes for text. Dates
  and TRUE and FALSE, which Excel reads as such, are text here. Z to A gives the text from Z, then the numbers from the largest, blank lines
  still last. Lines that sort alike keep their order. The sort is one step,
  which Ctrl+Z takes back, and leaves the sorted lines selected; lines already
  in order are left as they are. Esc goes to the file list, Tab moves the
  focus on (5.9), Ctrl+PgUp and Ctrl+PgDn show the note before and after
  (above), and the keys that work anywhere in the window work here too,
  Ctrl+S apart.
- What a drag out of the notes does, the menu, the box of the question above
  and the tooltip showing over a note's tab are checked by hand: the self-test
  moves no mouse and opens no menu or box (7.2). There a test answers the
  question in the user's place.

### 5.13 Picked items
- Files and folders from several folders can be picked, and then moved or
  copied into one folder at once: one trip to the target folder instead of one
  from each place.
- "Pick" on the right-click menu of files picks the selection, and files
  dragged onto the status bar (from the list, the tree or Explorer) are picked
  too. Picking moves and copies nothing: it keeps where each item is, by
  Windows' shell ID, each once (the same path in other letter case is the same
  item). The drag is answered as a link, so its source keeps the files.
- While items are picked, the status bar has a part of its own at its right
  end: "3 items picked" ("1 item picked"). With none picked there is no such
  part, and the status bar is as it was.
- Pressed and moved, that part drags the picked items out, from wherever each
  is, to a folder in the list, the tree, a tab, Explorer or the desktop.
  Dropped there, Windows asks with its menu (Copy here, Move here, Create
  shortcuts here), in Explorer as in Qoqdir's list (5.8), so nothing moves
  unasked. Once they are dropped none are picked. Esc during the drag, a
  place that takes nothing, or Cancel in that menu leaves them picked.
- "Move picked items here" and "Copy picked items here" on a folder's
  empty-space menu put them into that folder with Windows' copy engine: its
  progress, its questions about names taken, and its undo. It works on a
  worker, as Delete does, so the window keeps answering for a big folder
  (4.7), and an item on a server that stopped answering holds only the
  worker. Done, what it put is picked no more; given up (Cancel or Skip),
  they stay picked. One goes at a time, and a folder that is no longer shown
  when the menu closes (a load landed meanwhile) gets nothing. The menu has
  these, and "Clear picked items", only while some are picked: otherwise it
  is as it was.
- A click on "3 items picked", with either button, opens a menu: the items
  (20 at most, "and 5 more" after them), each with its folder, one chosen
  showing it in its folder; then "Move here" and "Copy here" (into the folder
  shown) and "Clear picked items".
- They last while the window is open: nothing is written to disk, and each
  window has its own. Listing them and dragging them out ask no disk or
  server: they are kept by their shell IDs (4.1).

## 6. Out of scope

Not to be built: tabs or sessions that come back by themselves (saved tabs are
shortcuts, 5.7), dark mode or themes, a copy engine or progress window of our own,
previews or thumbnails, search across subfolders (the empty-space menu hands
both to Explorer, 5.8), archive browsing, dual panes,
plugins or scripting, a bookmark manager, other languages, an installer,
auto-update, telemetry.

## 7. Tests

### 7.1 Unit tests (logic only, no window)
At least these, with concrete examples:
- Paths: the parent of a path (including `C:\` to This PC, UNC share roots,
  and one with `\\?\` in front, the plain way where it has one), joining, leaf
  names, cleaning up typed input (quotes, spaces, forward slashes, `%VAR%`,
  `D:`, `D:work` and `C:..` from the root, `..`, trailing backslash, "This
  PC", `\\?\` in front, a name ending in a period there and behind `\\.\`,
  `.` and `..` joined to a volume's path, behind `\\.\` too), telling a path
  from a command, comparing paths ignoring case, and which child of A leads
  to B (used to select the folder you came from), with `\\?\` in front of one
  or both. A name that ends in a period or a blank is found anywhere in a path
  (`C:\data.\x`), and `.` and `..` are none (5.4). So are names some Windows
  take for a device's (`C:\com1\y`, `aux.log`), but not a share's server or
  share, nor behind `\\?\` (5.4).
- Command line: plain folders, `--tab=` and `-t=` (a name that starts with `-`
  too), duplicates removed (letter case, trailing backslash), `.`, `-h`, `-?`,
  `--selftest`; unknown options (`-t` without `=` among them) are errors. The
  `--tab=` a new window gets (5.8) gives its folder back whole through Windows'
  rules for splitting a command line, `D:\` included.
- Where a new window goes: a title bar down and right of the old one and the
  same size, or the top left of the work area where it would leave it (past the
  right edge, the bottom or the top; on a monitor left of the main one, with
  its taskbar at the top).
- Sorting: folders first, natural number order, each column both ways, ties by
  name, Type by the shown type text.
- Filtering: substring, ignoring case, wildcards (`*.pdf` must not match
  `x.pdf.txt`; `a?c` needs one character in the middle, and an emoji, two UTF-16
  units, is one), an empty filter, letters beyond English (`資*` finds `資料.txt`,
  `äbc*` finds `ÄBC.txt`), several patterns (`*.jpg; *.png`, blanks round them
  too), and many stars without a slow-down (`*a*a*a*a*a*a*a*b` on a name of 40
  a's).
- Listing a real folder: no `.` or `..`, a missing folder gives an error, This PC
  lists at least one drive, and a path that is a file is reported as one.
- Spotting shortcuts by extension (`.lnk`, `.url`, any letter case), and an
  extension as Windows reads one (none with a blank or a backslash after the
  period).
- Drops: a plain drag that could move files is passed on as a right-button drag
  (Windows then asks); one with Ctrl, Shift or Alt held, one that can only copy,
  a right-drag and the drop itself (no button down) are passed on as they are.
  A drop is held back on the folder the files are in, on a folder they carry
  and on a folder inside it, ignoring case and on network paths too, but not on
  a folder whose name only starts the same (`sub2` for `sub`).
- The crash log: a library error that would throw (`std::map::at` with a key
  that isn't there; the program is built without exceptions) ends it with exit
  code 3, on its own thread too, and the log line names the exception's type and
  message, on one line, as the failed check's is. A signed int that overflows ends it too,
  logged as exception
  0xC000001D, and so does a vector read past its end, with exit code 3 and the
  failed check: the build's own checks are in the code that runs.
- The parent process: a program this one started names it (its exe file name,
  lower case).
- PowerShell's own prompt (`PS C:\> `) told from a script's question
  (`(default is "Y"): `), from other text and from a line typed after it.
- The notes' variables (5.12): the block's lines, each way it can be wrong,
  what each kind may hold, and what a line of the block says of it; a `use`
  line as a command (a value with a
  blank in quotes, a backslash before the closing quote doubled, every word
  back whole through Windows' rules for a command line) and as a path (a first
  word in quotes too); a name
  that is not set; quotes that are not round a whole word; a line without
  `use`; how plain the values are, and which programs are shells; a word that
  names a whole drive, share or home folder, from its start or from where a
  value in it starts, with forward slashes too, and as an older program gets
  it (a full-width `Ｅ` is E under code page 1252); characters an older
  program would get as another (under code pages 1252, 932 and 950);
  characters that do not show.
- Several notes (5.12): their text split at its page breaks (none is one note,
  one at the end an empty note after the rest) and joined back as it was, a
  page break inside a note joined as a blank; the variables' block in a later
  note than the line; a note's name, its first line with text without the
  blanks round it, and none for a note of blanks and line ends.
- A note's lines sorted (5.12): numbers by value before text, signed, with a
  point, blanks round them, and in Excel's other forms (`1,234`, `50%`, `1e3`,
  `(5)`, `$5`, `NT$7`, `€6`, full width), while `1.2.3`, `12,34`, `1,2345678`,
  `(-5)`, `1e`, `5$` and `$5%` are text, as Excel reads them; case aside,
  `item10` before `item2`; Chinese by strokes in Chinese (Taiwan) and in
  Unicode's order in English; blank lines last both ways; alike lines in their
  order; the lines a selection touches, whole, one whose start it only reaches
  left out. On 2026-12-06 Excel (Office 16) sorted 146 test lines (70 of every
  kind, 76 of number forms) both ways as these rules do, but for the dates,
  TRUE, FALSE and the line of blanks left out above.
- Random inputs, thousands a run from a fixed seed, each against what Windows
  itself makes of them: the name sort against StrCmpLogicalW; wildcard filters
  against PathMatchSpecW, where it reads a pattern the same way (it takes a
  `.` in `*.*`, a run of stars and a `?` at the end otherwise: here a run of
  stars is one star and `?` one character); `.` and `..` resolved in a `\\?\`
  path as GetFullPathNameW resolves them in the plain one; a folder for
  `--tab=` and the values of a `use` line, back whole through
  CommandLineToArgvW; and two spellings one name in lower case exactly when
  Windows' case-blind comparison makes them one (but past U+FFFF, where it
  doesn't: Deseret's U+10400 and U+10428 are two names to Windows).

### 7.2 Self-test (`qoqdir-test --selftest`)
`qoqdir-test.exe` is the same compiled app as `qoqdir.exe` plus the self-test,
which users don't get. It runs the real app on a fresh test folder in `%TEMP%`
(for example `%TEMP%\qoqdir-selftest`) and drives it from inside the process,
through the app's own key handling and controls, never global input. It writes
one line per step (`ok` or `FAIL`, with timings) to a log next to that folder,
then the lines its crash log holds (each hang of 5 s, with where the window's
thread was and the step it came in: the folder goes at the end), and exits with
code 0 only if every step passed. It must:
- never take the focus (the window opens without activating), never beep, never
  show a window that waits for an answer, and never open an Explorer window
  (Windows' copy progress may flash up during copy steps);
- leave the real `qoqdir.ini` and Bookmarks alone (it uses a Bookmarks folder in
  the test folder);
- use the documentation address `192.0.2.1` for an unreachable network (nothing
  ever answers there), and start the steps that cancel such a load while it is
  still running. A step that must wait on such a server uses one no step before
  it has asked (`192.0.2.2` to `192.0.2.17`): for half a minute or so after
  Windows gives up on a server, it answers for that one at once;
- give each step a timeout and carry on after a failed step, but stop before a
  step while the list shows the folder the test folder is in: after a failed
  step a Backspace can take it there, and the steps after would make, rename
  and paste among the user's own files. It stops too, and says so, before a
  step while someone at the PC has minimized its window: a minimized window
  shows no rows and takes no keys, so every step after would fail for that
  alone;
- share the clipboard with whatever else runs, so the user can go on copying and
  pasting: a step that copies does it again while its files aren't there, and a
  paste step first puts its file back if another program took the clipboard.
  Windows reads the clipboard a moment after a paste starts, so a copy at that
  moment can still fail a paste step, as it would make Explorer's paste do
  nothing. A cut at that moment would bring someone's files in instead, slowly
  perhaps. So unless the step sees the test's own file arrive and nothing else,
  it fails and nothing in the test folder is deleted: the next run first moves
  the folder aside, whole (its name plus " kept"), and doesn't start while it
  can't;
- leave nothing behind but the test folder and log in `%TEMP%` (two small files
  and an empty folder in the Recycle Bin from the delete tests are fine). It may
  replace the clipboard.

The test folder starts with a few files (one with a Chinese name), a subfolder
`sub` and the test Bookmarks folder. Each scenario is an action and the expected
result:

1. Start: the test folder shows the expected item count, the status bar says
   "F1 shows the keys", and the Chinese name shows correctly. The start takes
   6 s before the window is made (as clearing a stopped run's 20,000 files and
   folders can), and the crash log gets no line for it: the window is judged
   from its message loop on (4.10).
2. Typing letters in the list moves the focus to the filter box and filters the
   list, and the status bar says so, this first time. Esc clears the filter and
   goes back to the list. (The first Backspace that goes up is said the same
   way, in scenario 6.)
3. Ctrl+C on a file puts exactly that file on the clipboard (readable by
   Explorer).
4. Filter "sub", then Enter: `sub` opens, unfiltered.
5. Ctrl+V in `sub`: Windows' copy engine pastes the file, and it shows up in the
   list by itself. Ctrl+Shift+C there copies the selected items' paths, quoted,
   one per line, and with nothing selected the folder's path.
6. Backspace goes up and selects `sub`. Alt+Left goes back, Alt+Right forward.
   Home is the user folder while no other is chosen. "Make this folder Home"
   on `sub` makes it Home and says so, and chosen in the test folder from the
   menu opened on `sub`, Home stays `sub`, the folder the menu was for; the
   Home button and Alt+Home then open it from the test folder, and "Reset
   Home to user folder" makes the user
   folder Home again. A chosen Home that can't be read as the window starts
   (its first tab's switch, made by a new tab) gives way to the user folder,
   and the status bar says why. The user's own folder is never listed: what it
   holds is the user's, not the test's.
7. Ctrl+Shift+N creates "New folder" in rename mode. Typing a name and Enter
   renames it, and the new name is selected. With a "New folder" there
   already, it makes "New folder (2)". Its reply that comes in a later visit
   to the folder (the list went on and came back meanwhile) opens no name box.
8. F2 on `name.txt` selects only `name`, and typing a new name keeps `.txt`.
   Rename on the item menu (picked as the menu would pick it), with the focus
   moved off the selected file as Ctrl+Down moves it, renames the selected file,
   and so does F2. Its own name, or none, typed in the box goes nowhere: no
   rename is handed to Windows.
9. Delete sends the file to the Recycle Bin (it holds one item more) and it
   leaves the list. A Delete
   that is done after the tab went on to `sub` leaves `sub` as it is: nothing
   is read again, and its selection stays. A delete's reply in a later visit to
   its folder leaves that visit's selection alone; in the visit it began in, it
   selects what followed the deleted items. Delete on a tree node's menu returns
   at once, and the folder goes to the Recycle Bin on a worker.
10. Another program creates a file in the shown folder: it shows up by itself.
    Twenty notices of a change from the folder's watch in one second read it
    again a few times, not once each, and at least once before the last
    notice, not only once they stop (played by the test: Windows sends one
    notice for many changes made at once).
11. Another program deletes the shown folder: the tab stays on it with an empty
    list and the "not available … (F5 tries again)" message. The folder comes
    back, and F5 shows it again without the message. So it is when another
    program renames the folder.
12. Ctrl+T in `sub` opens a second tab on Home, not on `sub` (from the end of 6
    on, Home is the test folder: a new tab never lists the user's folder);
    Ctrl+W goes back to one tab on `sub`.
13. Typing a missing path and Enter gives an error in the status bar, with one
    beep, and the tab stays where it was; F5's "Refreshed" comes with none (the
    beeps are counted: a self-test makes no sound). Enter on only blanks and
    quotes goes nowhere: the path is back in the address bar and the list has
    the focus.
14. Typing a folder path and Enter opens it, and so does that path with `\\?\` in
    front, which the address bar then shows the plain way. A folder named
    `data.` opens typed with `\\?\` in front (not `data`). Beside a `data`,
    opened from the list, it shows its own file, and so it does with `.`
    typed there, and with `data.` typed as a subfolder's name beside the
    `data`; and with a file `report.`
    beside a `report`, Delete on `report.` deletes neither, a new name typed
    for it renames nothing, Ctrl+X cuts nothing, and the status bar says why.
    So it is with files named `CON` and `com1` there: Delete on `CON`, alone or
    with `report`, deletes nothing, a new name typed for it renames nothing,
    Ctrl+X on `com1` cuts nothing, and Enter on `CON` hands Windows nothing;
    the status bar names the device's name. The shell refuses an item by its
    path for exactly the names Qoqdir takes for devices'.
15. Typing `\\192.0.2.1\share` and Enter returns within 100 ms. Opening another
    folder right away cancels it, and that folder is shown.
16. Typing `sub` and Enter opens `sub` in this tab; `..` and Enter goes back up.
    No Explorer window. So does a shortcut to `sub`, typed by its path or by
    its name alone in the folder it is in. The test folder's path without its
    drive (`\Users\...`) opens the test folder, on its own drive, and so does
    its path with no backslash after the drive's colon (`C:Users\...`).
17. Open a folder, go back, delete that folder, then press Forward and Back onto
    it: the dead entry is dropped from history and the tab doesn't get stuck.
18. Enter on a shortcut to a folder opens that folder in this tab.
19. Ctrl+Enter on that shortcut opens a new background tab with that folder, and
    the current tab doesn't change. No Explorer window.
20. In a tab whose network folder isn't available (the test may set that state
    directly, since a real failure can take minutes), Ctrl+V, Ctrl+Shift+N and
    dragging a file over the tab together return within 100 ms. With the list
    showing a network folder that stopped answering after it was read (set
    directly too), Ctrl+Shift+N keeps the window answering: for a second the
    timer's ticks never wait half a second. There Ctrl+V, Ctrl+C on a file,
    the menu of the list's empty space, Alt+Enter on a file, a drag of a file
    out of the list and the end of a rename each ask the server first and give
    up within 1.5 s, naming it, a file dragged over the list, and over a
    folder's row there, is refused within 100 ms, and a program's row drawn
    there asks for its own icon while
    the timer's ticks never wait half a second. Once Windows gives up on the share,
    the reply says why in the status bar, before any later step. A tab whose
    folder was shown, on a share whose server stopped answering since, refuses
    a file dragged over it within 100 ms while a worker asks that server; it
    takes the drop once the server has answered, in that drag only. Yes to
    saving the tabs with a tab on a share that never answers comes back within
    4 s, keeps the window and names that share. Ctrl+S with such a tab writes
    nothing and says so within a few seconds, and Yes at a close after that
    tab is closed saves the other tabs at once, not after it.
21. Enter on a shortcut to a folder that doesn't exist: the status bar names that
    folder and the tab stays where it was. No window from any program appears.
    Enter on two shortcuts to files that are gone returns at once, no window
    appears either, and the status bar says why. So it is for a file in a
    folder on the network that isn't there any more (a share of this PC's that
    doesn't exist). Enter on two shortcuts to folders made while those were
    missing, which say "file", opens those folders in background tabs, not in
    Explorer.
22. Holding F5 (20 repeats) while a folder loads starts only one load. Holding
    Backspace goes up once while the folder above loads, not at every repeat.
23. A change notification while a folder is being opened doesn't cancel the
    open, and the new folder is shown.
24. A slow refresh shows "Loading…", which goes away afterwards, and what the
    status bar said before comes back: F5 still says "Refreshed".
25. In a folder with a program in it, the program's own icon arrives later. In
    a folder of 300 shortcuts, own icons are read for a screenful of rows, a few
    more at most; scrolled to the end, the last rows get theirs too, and about
    two screenfuls were read in all. A cursor file (`.cur`, a type no step met
    before), its row drawn, shows its type's icon without the window asking
    Windows about the type.
26. Sorting by Type puts the Type column in order. A click on a column header
    (the list's own notice, as a click sends it) sorts sizes and dates largest
    and newest first, names and types A to Z, and a second click on the same
    column turns the order round. On This PC, F2 on a drive opens no rename
    box, and neither does the list's own rename.
27. The Bookmarks folder exists and is the first tree root, labelled "Bookmarks".
    While it is empty it keeps its arrow, and F5 lists a folder made in it.
28. Context menus can be built for This PC, a drive and a file. A shortcut's
    Open file location (picked as its menu would pick it) shows the target's
    folder in this tab with the target selected, from the list and from a
    bookmark in the tree. With This PC copied (an item with no file path, as a
    zip's or a phone's items are), empty space offers Paste. A tab made on a
    file, as `qoqdir <file>` makes one, shows the file's folder with the file
    selected, in one read. One whose read a failed move overtakes still shows
    that folder. A refresh that finds a file in its folder's place shows the
    folder that file is in, with the file selected and no filter.
29. Dropping a file (a drag simulated inside the process) on a second tab copies
    it into that tab's folder. While the file is over that tab, it shows as the
    current one; afterwards the real current tab does again. With Ctrl held, a
    drop that could move a file copies it at once, without asking. The menu a
    plain drop shows is checked by hand: the self-test opens no menus.
    A file dropped on the folder `sub` in the list goes into it, and the row
    lights up while the file is over it. A drag that carries `sub`, made as any
    program's would be, takes the row of another folder, but not `sub`'s own,
    nor a file's row or the tab of the test folder. A drag that can only make
    shortcuts is let through, also over the folder its file is in.
    While a drop on `sub` would ask, the drag's tip says "Copy or move to sub"
    with no icon; with Ctrl held it is Windows' own "Copy to sub", and once the
    drag has left there is none. Over the column header the drag goes to the
    test folder and no row lights up, and the row of a shortcut whose folder was
    deleted doesn't light up either.
30. Middle-click on a folder in the list opens a new background tab with that
    folder, and the current tab doesn't change. The strip in front of the rows
    is the list's: a click there picks nothing, as one on empty space does,
    and one on a file's icon picks that file. Drawn into a bitmap, the
    header's "Name" starts at most 8 pixels (at 100%) right of the icons, and
    "Type" as near its column's left edge.
31. Middle-click on a tree node opens a new background tab with that folder.
    On a bookmark of a program it starts nothing and opens no tab. Arrowing
    onto a bookmark that says folder but leads to a file starts nothing, nor
    does arrowing onto the program's bookmark, and a drag held over that
    bookmark reads nothing there (it has no subfolders).
32. The tree lists the drives under This PC. A drive coming or going (Windows'
    notice, sent by the test) reads This PC again and leaves the rest of the
    tree as it was.
33. Expanding a tree folder lists exactly its subfolders (not the hidden ones).
34. With a subfolder `one` and a shortcut `sub.lnk` in Bookmarks, rebuilding the
    tree as at startup: Bookmarks is open and lists "one", then "sub" (no `.lnk`).
35. Moving to the "sub" bookmark with the keyboard opens the `sub` folder.
36. Creating `Bookmarks\two` shows "one", "two", "sub" in the tree by itself. Of
    a subfolder and a hidden one made in `Bookmarks\one`, which no watch sees,
    collapsing and expanding it with the Left and Right keys shows the new one
    and not the hidden one. A subfolder made there while `one` is being read
    again, after that read listed the folder, shows once the read is in: the
    change gets `one` read once more.
37. A 10,000-file folder loads within the target of 4.7.
38. Filtering while scrolled to the bottom shows the matches from the top.
39. Filtering and sorting 10,000 files are within the targets of 4.7, sorting
    also with all of them selected, which then stay selected. Each speed step
    allows twice its target, as a busy PC can be slower. A folder's read
    comes back sorted, so the window does not sort it again, unless the sort
    changed while it was read: then it shows in the new order.
40. Copying 10,000 selected files to the clipboard is within the target of 4.7,
    and the clipboard then holds 10,000 files. With the clipboard held open by
    another thread, Ctrl+C says so, not "copied", and Ctrl+V, Ctrl+X and
    Ctrl+Shift+C each answer within 100 ms and say why; Ctrl+V pastes nothing.
41. With three tabs (the test folder, `sub`, This PC), Ctrl+S leaves one shortcut
    per tab in `Bookmarks\Tabs`, in tab order: an old shortcut there is gone and a
    text file there stays. After closing two tabs, Ctrl+O opens `sub` and This PC
    after the test folder (which is open already) and shows `sub`. With This
    PC's tab closed and one added on a folder whose name is too long for a
    shortcut's file name, Ctrl+S says the tabs can't all be saved and leaves the
    files there as they were. A tab on a
    folder named `R&D` shows that name with its `&`, starting where a plain
    name starts (the bar drawn into a bitmap), and it and the tabs on `A&B&C`
    and `Q&A notes` are as wide as a plain one. With a file where `Bookmarks\Tabs`
    would be, Yes to saving the tabs keeps the window and says they can't be
    saved; No lets it go and Cancel keeps it. A second save
    that starts while one is still writing waits for it, and leaves only its own
    shortcuts; so does one while another window's save holds the lock (played
    by the test), but a save to another Tabs folder doesn't wait for it; a held
    Ctrl+S saves once; Ctrl+O waits for a save; a save that can't delete a
    read-only old shortcut writes nothing; Yes at a close asks the Tabs
    folder's server too; the next one also removes a "7 left.lnk.new" that a
    save cut short would leave. While a program sends shell notices, as these
    300 shortcut saves do, Windows reports no other change to any program, and
    those changes are lost; so the test then makes a file each second until the
    list notices one.
42. With a second tab (`sub`) right of the current one, Ctrl+Shift+PgDn twice
    moves the current tab to the end, and it stays the current tab; Ctrl+Shift+PgUp
    twice moves it back to the start.
43. In the 10,000-file folder, scrolled down: a file added while the window is
    minimized is listed, and after the window comes back the list is scrolled
    where it was.
44. With three tabs (the test folder, `sub`, This PC), a press on the first tab
    that slips just into the next one moves nothing; pressing `sub` makes it
    current at once, and dragging it to the end of the bar moves it there; dragging
    it to the start puts it first. Mouse messages go straight to the tab bar.
45. The mouse wheel over the tabs, turned down (first in four small touchpad steps),
    shows the next tab each time and stops at the last; turned up, it goes back and
    stops at the first. Turned at the window's top edge above the first tab,
    it switches too. With 30 tabs, more than the bar holds, a step onto a tab
    in view moves no tab and builds none anew (a mark set on another tab stays),
    and a step onto the tab past the bar's end scrolls only as far as that tab
    needs.
46. Ctrl+T from the first tab adds the new tab at the end, after all the others.
    A worker's reply number broadcast with a stray pointer, or with the address
    of an object of its type that no worker handed over, does nothing and
    leaves the object as it was; the window's own message numbers, broadcast
    with nothing in them, close, switch or move no tab and open no menu (the
    picked items', 5.13, at the screen's corner), and the replies that
    carry no object (Ctrl+S's, a bookmark's, a terminal's, a new window's)
    say nothing in the status bar. With one tab left, a
    double-click on it opens no tab. Under the window's own title bar, a
    double-click on the empty bar right of it opens one on Home, as "+" does
    (the bar must claim that spot as its own in the hit test, or Windows hands
    the click to the window behind). A middle-click there opens one too, with
    the tabs in the title bar as well; a middle-click that closes the last tab
    and a second one at once where it was open no tab. With the tabs in the title bar (Windows 11,
    5.1), the window's client area starts at its top; the tab row is as tall
    as Windows' caption buttons and ends, "+" and all, where they start; right
    of the tabs the bar answers "not mine" and the window "title bar", a tab is
    the bar's own, and the row's top edge sizes the window; a double-click
    there maximizes the window and opens no tab, and a middle-click opens a
    tab on Home and leaves the window's size. In Windows' own
    picture of the window (as the screen shows it) the current tab has the
    toolbar's gray and the bar and "+" the bar's: drawn there as GDI draws,
    with no alpha, they would not show. Maximized without taking the focus,
    the window answers for Windows' caption buttons, which Windows draws from
    the screen's top edge, places a frame higher and no longer finds under
    the mouse: minimize, maximize and close at their middles, close also at
    the top edge and in the screen's corner, the title bar just left of them;
    the row is as tall as they are. Restored, Windows answers for them again.
47. In the tree (a drag simulated inside the process): This PC refuses a file,
    and the status bar's why stays after the drag leaves there, goes when the
    drag moves on to a folder that takes it, and goes when it moves on from the
    tree to the list; a closed folder in Bookmarks, one opened and closed before, lights up,
    opens after a moment while the drag is held over it, and a drop copies the
    file into it.
48. A drop on the bookmark shortcut to `sub` in the tree copies the file into `sub`.
    A drag of the file now in `two` is refused on `two`, and one of `sub` on
    that bookmark, and the status bar says why each time.
49. The current tab's name, and only its, starts with a bullet. A lone tab is 150
    wide (at 100% scaling). With more tabs than fit that wide (some with long
    names), all are one narrower width and the last ends inside the bar; with more
    than fit at 80, all are 80 wide and the bar shows its scroll arrows.
    Drawn into a bitmap, with three tabs, the current one is the toolbar's gray
    low in it and its outline's gray at its top, and the next one the bar's
    gray (5.2).
50. A tab the control selects by itself (as assistive tools do) switches to its
    folder, like a click.
51. The message Windows sends for a monitor with another scaling (4/3 of the
    current, with the window's new place) rescales the font, the columns and the
    tabs, the notes' strip (as high as the new tab row, the notes right under
    it) and the picked items' part of the status bar (5.13); the message for
    the old scaling restores them.
52. A file created in the 10,000-file folder while it is still being read, coming
    from This PC so that no watch covers it yet, shows up by itself. Windows
    tells the watch set up just after of that file too, so the folder's own
    time is checked apart: a read of the folder shown that says it began before
    the folder's last change (played by the test) is followed by another.
53. A word an input method types at once (its letters queued for the list
    together) goes into the filter box whole. A folder that fails to open
    leaves the filter of the folder still shown, and so does one that fails
    after taking over from another that was still loading.
54. With a broken `rundll32.exe` in the shown folder, typing `rundll32` runs
    Windows' own program: no `Can't find`. A typed command's program is looked
    up and started on a worker: with the PATH's first folder on a server that
    never answers, the key press returns within 100 ms and its `Can't find`
    comes later, and that leaves the focus where it went meanwhile. A name
    that ends as a program's does and starts with `www.` is found as a web
    address, with `http://` in front; without the `www.` it is no program. A
    name with a blank after its period is no document's name.
55. Expanding a tree folder with 10,000 subfolders: all are shown, and the window
    never waits half a second. A tree folder's read that takes a second and a
    half, as one on a server slow to answer does (played by the test), never
    holds the window either.
56. The colours for a high-contrast theme (applied directly: the test never
    switches the user's theme) replace Explorer's white and gray in the window,
    list and tree, and the white comes back after.
57. With `Bookmarks\one` open in the tree (showing `deep`): after creating
    `one\new`, F5 leaves Bookmarks as it was (`one` stays open), shows "deep",
    "new" under `one`, and the status bar says "Refreshed". Opening the empty `new`
    takes its arrow away; after creating `new\inside`, the Refresh button shows
    "inside" under `new`.
58. Ctrl+Backspace in the address bar deletes the last word (as in the filter
    box, 5.3), and Esc puts the path back and returns to the list.
59. Dragging the splitter 1000 pixels past the window's right edge sets the
    tree's width to the widest the layout allows, never one past the edge (that
    width is what gets saved); dragging it back restores the old width.
    Ctrl+B with the focus in the tree hides it: the list is as wide as the
    window and has the focus, and Shift+Tab and Tab go between it and the
    filter box. Ctrl+B again shows the tree as wide as it was.
    The notes (5.12) lie under the tree, 190 pixels high at 100% scaling with
    their strip at the top, and start empty. Dragging the line above them to the top of the window leaves
    the tree its least height, and dragging it back restores theirs. They have the tree's colour, and a pale line runs between
    the two and between them and the list, each one pixel wide in its gap
    (drawn into a bitmap). After one step of a slow drag of the tree's edge,
    the line's old place and its new one are both to be drawn again. Text typed in them is in their file two seconds after the
    last key, not before, as UTF-8. Esc there goes to the list, and Tab goes
    from the tree to the notes and on to the list. A file dragged onto them (a
    drag simulated inside the process, through the box's own drop target),
    with Shift held, leaves its path as a line and is answered with a copy at
    every step; dragged text is copied in the same way, and a file dropped
    with the right button leaves its path too, with no menu, and one whose
    name ends in a period leaves its path as itself. What was dropped
    is saved too, and another program can read the file meanwhile but not open it
    for writing. Ctrl+M with the focus in the notes hides them: the tree takes
    their place and the list the focus; with the tree hidden as well, Ctrl+M
    brings both back. (In a self-test the notes' file lies beside the test
    folder, whose files the steps count.) Ctrl+S in the notes saves what was
    typed at once, says so, and makes no `Bookmarks\Tabs`. Text of two lines
    dropped on the
    address bar leaves its first line there, with the focus, and is answered
    with a copy. Drawn into a bitmap, the empty notes show their pale name,
    and none once they hold a space. Ctrl+Enter with the caret in the second
    of three lines, the path of `sub`, opens `sub`; on a line of a tab and
    quotes it goes nowhere. With the test's file on the clipboard, a paste
    into the notes leaves its path as a line, and after text in a line the
    path starts a line of its own. WM_ENDSESSION, as Windows sends it at a
    shutdown or sign-out, saves the notes before it returns. The menu's Sort A
    to Z (its command, as the menu sends it), with nothing selected, sorts all
    the lines, numbers first and the blank line last, selects them, and one
    Undo takes it back; Sort Z to A with a selection from the end of one line
    into the next sorts those two lines and no others. After text typed
    in them, a click on "+" shows a new note, empty, with nothing to undo; the
    strip reads milk, 2, + and their file holds the first and a page break at
    once. Read on the strip itself, milk's tab made current is white down to
    the strip's foot, and 2's the strip's gray again. The wheel over the strip
    shows the note before and the one after, each with its text, as Ctrl+PgUp and Ctrl+PgDn in the notes do; past the
    last, Ctrl+PgDn shows a new one, and on that one, still empty, makes no
    other and writes nothing. A note left empty goes when another is
    shown, the one after it moving up. Text typed into the first line leaves
    the tab's name as it was until the typing rests, and then names it, an `&`
    in it doubled so that it shows as one. A note shown again has its
    caret and first line in view as they were. Asked as by a resting mouse,
    the strip's tooltip says a note's first line (one of 70 characters cut to
    60 and "…", its tab's name shorter still), "Empty note" and "New note". A
    line of one note gets the variables set in another. Picked items (5.13): a
    file picked as Pick picks the selection, and two dropped on the status
    bar's drop target, one of them picked already, make two picked, counted at
    its right end as "2 items picked"; the drop is answered as a link, the
    files stay where they are, and while picked items are dragged out a drop
    there is refused. A Move or Copy of them that Windows' copy engine gave up
    (its worker's reply, the test's: the engine's box would wait) leaves them
    picked. With their menu open, as it listed them, a Move of the first that
    ends takes it away: the second item the menu listed, chosen then, is shown
    in its folder (read by its place in the list as it is now, it was the
    wrong one, or one past the end). Copy picked items here copies both, from
    two folders, into the folder shown, on a worker, and then none are picked
    and the right
    end is gone; chosen for a folder no longer shown, it copies nothing there.
    Move picked items here moves them. What their drag carries, dropped on the
    list's drop target with Ctrl held, as Windows ends a drag there, puts
    copies of both, from two folders, into the folder shown and counts as
    taken (Windows told to copy within the drop: on a thread of its own it
    could still be copying when the next step takes the folders away); a drag
    that only left counts as none (a real drag, with the mouse, is checked by
    hand, 7.6). Read through Windows' accessibility interface,
    as a screen reader reads them, the notes' tabs give their names ("1", "+")
    and the status bar gives "2 items picked".
60. With `Bookmarks\one` shown in the list and open in the tree, a folder
    `one\later` made by another program shows up under `one` by itself.
61. A shortcut to `sub` made in `one` the same way shows up under it by itself
    too, after the subfolders, with the shortcut's own icon and no expand arrow.
62. With the list elsewhere, `later` deleted and `one` read again (as after a
    command from a node's own menu): the tree shows `deep`, `new`, `sub`.
63. With a `subst` drive letter for `pack` (a folder in the test folder), a
    shortcut made through that letter to `pack\target`; once the letter is gone,
    opening the shortcut shows `pack\target`.
64. "Bookmark this folder" for the tab showing the test folder writes
    `Bookmarks\<name>.lnk`, and the tree shows it. A shortcut made in Bookmarks
    by another program while another folder is shown appears in the tree, and
    leaves it when deleted. Of two folders named `logs`, the first on a server
    that never answers, the second bookmarked a second later while the first's
    shortcut still waits on that server, each gets a shortcut of its own (the
    second `logs (2).lnk`); a bookmark that can't be written leaves no file
    and says so. A drag held over This PC in the tree is refused, and
    the status bar says only a folder on this PC takes a drop.
65. The five toolbar buttons and the filter box carry the tooltips and
    accessible names of 5.1. Drawn into a bitmap, the five buttons and the tab
    bar's "+" are flat: at a corner the gray behind them, the window's and the
    tab bar's for "+" (one under the mouse is left out). Told by a drawing
    notice that the mouse is over Back, the window draws it into a bitmap light
    blue, 204, 232, 255, in a frame of 153, 209, 255, and pressed all 153, 209,
    255; with neither, Back draws itself. The empty filter box shows its funnel
    at its right end and no word; with text in it, no funnel. The list, drawn
    the same way, has a line under each row but the selected one, and none below
    the last row (5.2); with focus frames hidden, the focused row keeps its
    line.
66. Shown by a tab switch, This PC gets its own change watch and the folder shown
    before loses its, with a refresh only its changes asked for: This PC loads
    once, and a file made in that folder reloads nothing. A drive that comes
    while This PC is being read gets it read again, a switch that another move
    overtakes still moves the watch to the folder shown, going up keeps a
    refresh the old watch asked for, and a switch that a failed move overtakes
    still shows its tab's folder as the switch would have, with the error, from
    the switch's own read: one back while the move is still out shows at once,
    and while one is still out after the move failed the tab waits, with a
    refresh asked for meanwhile reading nothing; a message shown meanwhile
    stays, the address bar is left alone, Enter there on the name of a
    subfolder of the tab's folder opens it once that folder is read (no
    program of the name), but not after Esc there, nor once the focus went on
    to the notes; Ctrl+` then opens the terminal in that folder; a read that
    comes back with an error
    shows the tab not available at once (a chosen Home's at the start too:
    the move goes on, not the user folder), and a move that lands after the
    switch's read was shown goes on from that folder; a change that read saw is
    not read again in the move's folder, and a hint of the move still waits for
    it when that read fails first. A tab made on a file whose read a move
    overtook goes where the move goes, not to the file's folder. A refresh that
    a failed move replaced is asked for again, keeping a newer request to select
    an item; one a move replaced, or that a rename asks for while a move is
    loading, is not read again where the move lands, even on that same folder. A
    rename box opened while a move is out is gone when the move lands, and the
    name typed in it is not given to the file; so it is when the saved tabs come
    in after Ctrl+O, when a typed path fails and the filter it cleared comes
    back, and when New folder's reply clears the filter, whose new folder then
    gets the name box; with no filter to come back, a typed path that fails
    leaves the box alone. A rename that waits for a read opens no box once the
    address bar has the focus, nor when the user opened a rename box of their
    own meanwhile. Enter on 400 folders opens their 400 background
    tabs within a second, and a folder chosen with 16 files (shortcuts to the
    probe) opens in a background tab when another tab came up while "Open 16
    files?" was asked. A
    notice the old watch sent before it went reads nothing, and one from the
    watch it has now reads the folder again. A move to the folder shown
    leaves what the user types into the address bar meanwhile; a Back to that
    folder still sets the Back and Forward buttons. A This PC tab left while its
    list is emptied keeps its selection.
67. Open in new window would start this exe on the folder, a title bar down
    and right of this window, the same size and not maximized. The self-test
    checks what it would start, without starting it: that would show a window.
    The same for Ctrl+`: Windows Terminal (or cmd) in the folder shown, and in
    the home folder on This PC; the key itself is checked by hand. Windows really
    starts a copy of this exe under another name, which shows no window and says
    how it was started: Enter on it runs it in its own folder, and so does
    Enter on a bookmark of it in the tree; the call
    behind Ctrl+` passes on the arguments and the folder asked for. Its name
    typed in quotes, or with a space, a period or both after it, starts nothing
    from the folder shown; a shortcut to it named with two words, typed with a
    space after it, starts it, and so does that name in quotes with blanks
    around them, one named `v1.2 probe.lnk`, also beside a folder `v1.2`, and
    a `file:///` address of the shortcut with the blank in it. Such a folder,
    or a shortcut to it, is not handed to Windows by its name, alone or with
    arguments, nor as a `use` line's program. Ctrl+Enter on a notes line that
    names the shortcut asks first (a test answers): with a no nothing runs and
    the status bar says so, and a rename box opened in the list meanwhile
    closes without its new name; with a yes it runs. A line of over 500
    characters is not run, nor one with U+202E in it, and a path that can't be
    read leaves no line in the address bar. A held Ctrl+Enter's repeat goes
    nowhere. A line that is
    the program's path asks before the file is opened; a yes with "Don't ask
    again" opens it, and the next line runs unasked, but not one with a
    character that does not show. A `use` line whose
    variable makes it work on all of `C:\` asks all the same, and with a no
    nothing runs. With the test folder on the PATH, the copy's name typed
    with a later word that holds a folder runs the copy with that word, not a
    copy put in a folder named after the line's first words, and with a word
    that holds a lone surrogate, that word as typed; a program on the PATH
    that does not start opens no shortcut that all of the line names. Typed
    on This PC, the copy's name runs it in the home folder. When
    another tab comes up while a notes line asks (a test's answer shows it),
    the line goes on from where it was taken: one that runs the copy runs it
    in the test folder, and one that names a shortcut to a folder opens that
    folder in a background tab. A `use` line runs the copy
    with its variables filled in, the value with a blank in quotes, as the
    question showed it. Without `use` it does not run, a wrong line in the
    block stops it, and with a value that has a blank in it cmd is not
    started. Typed in the address bar, a `use` line asks as well, for a
    command and for a file's path, and with a no it stays there, selected. A variable that holds the copy's name,
    alone in a line, runs nothing, and a line that makes a folder's path
    opens it unasked. Ctrl+Enter on a line of the block asks nothing and
    says how many variables are set, or, on any line of a block with a wrong
    line in it, what is wrong. A copy that faults inside a DLL, in its window
    procedure, leaves a line in its crash log naming exception 0xC0000005
    outside the exe. A DLL loaded by name is never taken from beside the exe.
    Open in Explorer and Search in Explorer, whose windows are
    Windows' own, are checked by hand.
68. After one round to fill the caches, 25 rounds of opening `sub`, going back
    to the test folder, and opening and closing a tab on `made` leave the
    process's handles within 15, and its GDI and USER objects within 4, of
    what it held before them (a leak of one a round would be 25).
69. The notes in a window that hasn't got them to write, another window's hold
    on their file played by a handle of the test's own: Ctrl+S there says why,
    and so does "+", which makes no new note after one with text. Another
    note shown there leaves the read two and a half seconds after the window
    came to the front: a change written then is shown.
    Saved as UTF-16 through that handle and let go, they are not taken to
    write when they get the focus, the status bar says why, and the file is
    left as it is. So it is with UTF-8 text that holds characters the box
    would change (U+2028, a bell): after a change made there by a message, a
    save and the focus gone and back, the file is as it was. Saved as UTF-8
    again, the focus takes them over and the
    status bar says so. A byte order mark at the start of the file is no part
    of them, and a line end of CR CR LF there is a line end in them, as a
    CR alone and an LF alone are. A file of three notes shows three, and read
    again with two while the third is shown, it shows the second. Of 1000
    notes "+" makes no 1001st, and a file of 1001 is only read, its first 1000
    shown. Reading the 1000 and "+" hold the window well under 2 s (their strip
    once laid itself out again at each tab put in: 8 s). Locked by that handle,
    so that it opens but can't be read, the file is not taken to write, and the
    status bar says
    why. With their file swapped for one that can't be
    written, a save opens it afresh and writes it; held elsewhere as well, so
    that it can't be opened, a close leaves the window standing and says that
    the notes can't be saved, and a rename box open in the list then is
    closed, the name typed in it not given to the file.
70. A day's work, checked on disk: in a folder with a file of 70,000 bytes and
    one named in other scripts (with an emoji), each with a time of its own,
    Ctrl+C there and Ctrl+V in a second tab copies both, each with its bytes
    and time, and leaves them; Ctrl+X on the big copy and Ctrl+V in a third
    tab moves it there with its bytes and time; a new name in other scripts,
    with F2 and Enter, renames it on disk (the old name gone, the new one
    selected); and Delete puts it in the Recycle Bin: Windows' record there
    has its path, the time of the delete and its size. Pastes are guarded as
    the one in 7 (the mark beside the test folder). Picked items moved or
    copied (5.13) keep their bytes and times too.
71. A drive letter for a folder of the test, made as subst makes one (without
    telling every window, for a few seconds), is shown in a tab; removed, and
    the drive notice played as subst /d sends it, the tab stays on it, not
    available, and the folder behind it keeps its file.
72. A folder whose name ends in a blank opens from the list as itself, and
    Delete on a file whose name ends in one leaves it and says why (5.4).
    `nul` typed in the address bar starts nothing: the status bar says it
    can't find it.
73. A junction (made as mklink /J makes one) back to the folder it is in
    opens three deep as itself, and Enter on it there goes one deeper; one
    that leads to itself leaves the tab where it was, with the error and a
    beep. The window waits no longer than 100 ms in either. A path over 260
    characters, typed or reached with Enter from a folder under that length,
    opens where Windows lets this program use long paths (as it says itself),
    and elsewhere leaves the tab where it was, naming the folder in the status
    bar, with a beep (3, 4.3).
74. A program another program holds open with no sharing, and a file under a
    byte-range lock, are listed with their sizes, the program's own icon read
    ends, and F5 reads them again; the window waits no longer than 100 ms.
75. A file another thread writes every 10 ms for 3 s while its folder is shown
    has the folder read again 3 to 12 times meanwhile (Windows gathers its
    changes into a few notices a second, so this can't tell a read at every
    notice: 10 does); the selection stays, the window waits no longer
    than 100 ms, and the size shown at the end is the one on disk.
76. 100,000 files, played into a tab on an empty folder as a read hands them
    in (made on a thread of the test's own; a real folder of them took over a
    minute to make), are taken in within 0.2 s; a filter finds every match and
    a sort of all of them selected keeps them selected, each within 1 s (ten
    times 4.7's 10,000: there it is only a freeze that fails). The folder's
    own creation notice is let in first: the read it asks for would replace
    the played one.
77. A status text of 70,000 characters reads back whole.
78. Last, a window thread stuck for 7 s leaves a line in the crash log naming
    where it is (the self-test's crash log is in its own folder), with a frame
    in the exe; on an ARM64 PC, with Windows' own code only.

### 7.3 Command-line checks
Run on a copy of the exe in a temp folder. A copy that doesn't close when
asked is ended, which is a failed check, and so is one that ends with an exit
code other than 0, or logs a crash or a hang (in a temp folder of the checks'
own, so never in the user's crash log):
- `--tab=C:\Users\Public -t="c:\users\public"` (the same folder, in both forms)
  opens one window titled "Public", with one tab. Started with a request for no
  focus (`STARTF_USESHOWWINDOW` with `SW_SHOWNOACTIVATE`, as the checks start
  every window), it takes none: the checks never pull the keyboard away from
  the user.
  After closing it, `qoqdir.ini` holds no tabs or paths, and a `Bookmarks` folder
  exists next to the exe.
- No arguments: the home folder is shown.
- A file opens its folder: `"%WINDIR%\win.ini"` gives a window titled "Windows".
- With its output sent to a pipe, `--help` writes the command-line help (the
  version first, no line over 72 columns) and exits with code 0; `-x` writes the
  error, then the help, and exits with code 1.
- Started without a terminal (as from a shortcut), `-x` shows the error and the
  help in a box titled with the version,
  and exits with code 1.
- F1 in the window (a key press posted to the file list, nothing global) shows
  the keys help, which points to `qoqdir --help`.
- Its window shows up within 2 s of the start, twice the 1 s it should take
  (4.7), as the self-test's speed steps allow; not the copy's first start, as a
  virus scanner reads a new exe first.
- Printing in a terminal (5.10) is checked by hand; these checks don't type
  into one.
- With a damaged `qoqdir.ini` (a window position far off any screen, a column
  width below zero) it starts with the defaults for those. With a width far
  over any screen's, at a place only such a width reaches a screen from, the
  window still opens on a monitor.
- Started with a place and size (`STARTF_USEPOSITION` and `STARTF_USESIZE`, as
  Open in new window starts a window), it opens there and not at the place
  saved in `qoqdir.ini`. Started with no focus over a saved `Maximized=1`, it
  keeps that as it closes.
- A window closed with the tree shown saves `TreeShown=1`; with `TreeShown=0`
  in `qoqdir.ini` it starts with the tree hidden and saves that again. With
  three notes in their file and `NotesPage=2`, it starts on the second note
  and keeps `NotesPage=2` as it closes. It
  saves `AskNotes=1` to start with, and keeps an `AskNotes=0`. A window that
  closes writes no `AskNotes` over one written while it was open: neither
  an `AskNotes=0` (another window's "Don't ask again") nor an `AskNotes=1`.
- The first window has the notes to write (5.12), and a second one started
  while it is open only to read, showing what their file holds. Brought to
  the front (by the message a window gets then: nothing takes the focus)
  before the first has saved a change, the second shows the change once it is
  saved, and that message has not made it the active window (its own thread
  is asked at once: later, a click or another window closing could have). The
  first then closed while the second comes to the front, the second takes the
  notes over to write without coming to the front again. A notes file saved as UTF-16 is shown to read
  only, and is still as it was after a change tried by a message and the
  window's close. Notes changed by a message just before the window closes
  are saved as it closes, at once, before their save two seconds on.
- A command typed just before the window closes (posted to the address bar as a
  key press, once the list shows the folder: before that it would wait for the
  window's first read, 5.3) is still looked for after it: along a PATH whose
  first folder is on a server that never answers (one of `192.0.2.100` to
  `192.0.2.254`, at random: those the self-test doesn't ask), the window goes
  at once, and the process stays until the lookup is done, then ends with exit
  code 0 (4.9).
- From a folder it can't write to (as Program Files is for most users), it runs,
  closes with no error box and exit code 0, and writes nothing there.

### 7.4 Watching for popups
While the self-test runs, a script lists every new visible window from any
program, not only Qoqdir, so a Windows error window caused by the app gets
noticed. Only the test's own main window (and Windows' copy progress from the
test's process) is expected. The script only reports: it never closes or touches
another program's window, because other programs keep running and showing
windows during the test. A dialog of the test's own is named as it comes up, and
a run still going after 30 minutes (a step waiting on such a box never ends) is
ended and fails, so the report still comes.

### 7.5 Deeper checks
On every push, GitHub builds Qoqdir and runs 7.1 to 7.4 on the newest Windows of
its runners, on Windows Server 2022 (from Windows 10's line) and on Windows 11
on ARM (the x64 exe, as a user there runs it), with the GCC that builds the
releases, and once more with MSYS2's current GCC (`docs/BUILDING.md`, section 6).

By hand, after a big change and before a release (`docs/BUILDING.md`, section 3,
has the commands):
- Coverage: a build with gcov's counters runs the unit tests, the command-line
  checks and the self-test, and the lines none of them ran are read for a rule
  a test could check. On 2026-12-03, 90% of the lines of the shipped code ran.
  The rest were menus, dialogs, the mouse and other programs' windows, which
  tests may not show (7.2), the crash handlers (they run in copies that end
  there, which write no counts), and three rules that have tests since (7.2,
  scenarios 7 and 26).
- AddressSanitizer: the unit tests and the self-test, built by clang with
  AddressSanitizer, which stops the program at a read or write outside its
  memory. On 2026-12-03 it found none. Four checks fail there by design: the
  unit test that reads past a vector's end on purpose (twice: clang's library
  has no check for it, and AddressSanitizer reports it instead), the sort of
  10,000 files (slower than its limit there), and the fault inside a DLL
  (AddressSanitizer takes it before the crash log can).
- Repeated runs: the whole check 20 times in a row, the last five with half of
  the processor's cores kept busy, for a step that fails now and then. On
  2026-12-03 all 20 passed, at about 3.6 minutes each.
- Leak run: the self-test with `QOQDIR_SOAK_MINUTES=60` goes on after scenario
  68 with an hour of its rounds, the filter typed and cleared, and every tenth
  round through System32, and logs each minute what the process holds. From
  the fifth minute to the end, handles may grow by 50 at most, GDI and USER
  objects by 20, and private memory by 16 MB. On 2026-12-03, over some 55,000
  moves, handles, GDI and USER objects stayed level (649, 123, 54), and
  private memory went from 14 to 21 MB. Qoqdir's own heap stayed level all
  the while (about 500 KB, counted in a shorter run), and without the visits
  to System32 private memory stayed level too. What grew came with that
  folder, Windows' work for its thousands of icons and types or the heap round
  its 5,000-item listing, not memory Qoqdir keeps.
- Release: the zip to publish is the one the release workflow builds on GitHub
  from the version's tag, with `scripts\release.ps1`, and attests there. Its
  SHA-256 goes in the release notes and in a file beside it, and Defender finds
  nothing in it.
- Breaks on purpose: each rule of section 4, and the parts of 5.8, 5.12 and
  5.13 that keep data safe, broken in a copy of the code by one small change
  (a worker's job done on the window thread, a check or a wait left out, a
  limit raised), and the checks run on each. On 2026-12-04, 99 of 120 breaks
  were caught. 18 of the other 21 got steps and checks of their own, each seen
  failing on its break; among them were steps that named a rule but did not
  check it (a reply that comes as a message, whether its work was done on a
  worker or not). Three are left: a speed step allows twice its target, so a
  10,000-file read slowed from 0.1 to 1.6 s passes; subfolders put into the
  tree all at once take 90 ms here, where no antivirus hooks each insert; and
  Move or Copy picked items here done on the window thread, whose check would
  need a box of Windows' own. A break that would open a menu or a box that
  waits on the desktop was not made: those rules are in 7.6.
- Daily use and hostile cases (7.2, 70 to 76): copies, moves, a rename and a
  delete checked on disk, a subst drive, names that end in a blank, device
  names, junctions, files another program holds, a file written every 10 ms,
  the clipboard held, 100,000 files and paths over 260 characters. On
  2026-12-05 each new step was seen failing on a break of the code it guards
  (26 breaks; 25 caught by their own step). A read at every notice and a wait
  started again at every notice don't show with real writes, which Windows
  gathers into a few notices a second: the played burst (10) catches both.
  Two bugs came to light: Ctrl+V with the clipboard held waited up to 0.7 s
  and said nothing, and a file named `CON` did nothing on Delete without a
  word, or went with another item (5.4). Told first by Windows' path rules,
  device names were then asked of the shell, as GitHub's windows-2022 machine
  showed the two differ there (its shell refuses `COM0`). With 100,000 files
  a filter key takes up to 0.3 s and a sort 0.2 s; 4.7's targets are for
  10,000.

### 7.6 By hand, before a release
What no test may do, as it needs the screen, the keyboard and other people.
Note what goes wrong, with the step:
1. People: three who use Explorer, one at a time and without help, each doing
   five tasks in a demo folder: open a folder by typing its path; find a file
   among hundreds by typing part of its name; copy two files into the folder of
   another tab; bookmark a folder and open it again from the tree; save the
   open tabs, close Qoqdir, start it and open them again. Watch where each one
   stops, guesses or asks, and what they say. A task that two of the three get
   wrong is a finding.
2. Narrator (Ctrl+Win+Enter): Tab and Shift+Tab go through the address bar,
   the filter box, the tree, the notes and the list, and each says what it is.
   The four buttons and the filter box are read with their keys ("Back
   (Alt+Left)"), and in the list the focused item's name is read.
3. High contrast (Left Alt+Left Shift+Print Screen), turned on while Qoqdir
   runs: the theme's colours replace the gray at once, and the selected row, the
   focus, the toolbar's icons, the tab bars with their current tabs, and the
   lines between the panels and under the rows all show. On Windows 11 the
   tabs leave the title bar for a title bar of the window's own, and come back
   when the theme goes.
4. 200% scaling (Settings, System, Display), set while Qoqdir runs, then 100%
   again: fonts, icons, row heights and column widths follow, with nothing cut
   off or blurred.
5. Two monitors at different scaling (100% and 150%): the window dragged from
   one to the other and back redraws at each one's scale, sharp. Closed on the
   second and started again, it opens there; with that monitor unplugged, on
   one that is there.
6. Picked items (5.13): two files picked in two folders (right-click, Pick),
   then "2 items picked" dragged from the status bar to a folder in Explorer:
   Windows asks with its menu, and with Move here both are there and the
   status bar's right end goes. Picked again and dragged to Qoqdir's list,
   Cancel in Windows' menu leaves them picked, and so does Esc during a drag.
   A click on the part lists them; one chosen is shown in its folder. The
   folder's empty-space menu has Move, Copy and Clear picked items while some
   are picked, and none of them after Clear.
7. The focus back: with the focus in the filter box, another window clicked and
   then Qoqdir's again, the focus is in the filter box (4.6).
8. 10,000 files (a copy of a folder of that many): all selected, the right-click
   menu, a drag and Delete each come within a few seconds (4.7). Shift+Delete
   on a few asks with Windows' box before it deletes them for good (4.8).
9. Undo: a file renamed, copied and deleted in Qoqdir; Ctrl+Z in an Explorer
   window takes each back, the last first (5.8).
10. A file dragged onto the notes with the right button leaves its path there
    and opens no menu (5.12).
11. A file another program holds open (a document open in Word, a video
    playing): Delete and a new name for it bring Windows' own "File In Use"
    box; Cancel there leaves the file as it was, and Qoqdir answers all the
    while (4.1, 4.8).
12. A file no program is set for (a `README` with no extension): Enter brings
    Windows' "How do you want to open this?"; while it is up, Qoqdir's window
    still answers (4.1).
13. A junction (`mklink /J link folder`) deleted in Qoqdir goes to the Recycle
    Bin alone: the folder it led to keeps all its files (4.8).
14. The strip in front of the rows (5.4): pressed there and dragged down and
    right, Windows' box picks the files it touches; Ctrl held adds them to
    those picked. So does a drag from a row's date, type or size, the box
    starting where it was pressed, while a click there picks that row, Ctrl
    and Shift as on its name, and a drag from a name still drags the file. The
    pointer over the strip lights no row, a double-click there opens nothing,
    and a right-click gives the folder's menu. The strip is the list's colour,
    and the header's beside the header, also in a high-contrast theme, and the
    rows' lines run through it, also while the list scrolls.
15. Home (5.1): its right-click menu has "Make this folder Home", greyed on
    This PC, and "Reset Home to user folder", greyed until another is chosen.
    A folder with a Chinese name made Home: Qoqdir closed and started again
    opens it, and `qoqdir.ini`, now UTF-16, keeps its other values. With that
    folder renamed, the next start opens the user folder and says why.
16. The notes' right-click menu ends with Sort A to Z and Sort Z to A (5.12),
    greyed on an empty note and in a second window, whose notes can only be
    read. On a few lines picked with the mouse, each sorts them and Ctrl+Z
    takes it back. With Office's editing language Chinese (Taiwan), Chinese
    lines sort by strokes, as in Excel.
17. The tabs in the title bar (Windows 11, 5.1): a drag on the empty part of
    the tab row moves the window, a double-click there maximizes it and
    another restores it, a right-click gives the window's menu, and the top
    edge and its corners size the window. Windows' caption buttons light up
    under the mouse, the maximize button shows the snap layouts, and each
    does its work. Maximized, the tabs are whole at the screen's top, and with
    the taskbar set to hide it still comes up. On a second monitor of other
    scaling the row is as tall as the caption buttons there.

## 8. Build order

Build and test in this order, each step passing its tests before the next:

1. Skeleton: the exe with its manifest, an empty main window, layout, DPI
   handling, loading and saving settings, command line and help. Unit tests for
   paths and the command line.
2. Reading folders and the list: background loading where the newest request
   wins, columns, icons, sorting, filtering, status bar. Unit tests for sorting
   and filtering.
3. Navigation: address bar, Back/Forward/Up, history, the "not available" state,
   keys, and the in-process self-test.
4. Shell: context menus, clipboard, paste, delete, rename, new folder,
   properties, drag and drop, opening files and shortcuts.
5. Live updates: change notifications, drive changes, combined refreshes.
6. The tree, then tabs (with drops onto tabs and middle-click), then Bookmarks.
7. Speed: the 10,000-file scenarios; fix anything over target.
8. Finish: all self-test scenarios, the command-line checks, the popup watch, and
   a README (build steps, command line, keys, Bookmarks, which files it writes).

Done means every unit test and self-test step passes, the command-line checks
pass, the exe checks pass (one file under 1 MB, importing no DLL
that a file beside it could replace), no unexpected window appears during the
self-test, and the code is small and readable.
