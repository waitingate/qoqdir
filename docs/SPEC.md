# Qoqdir specification

What Qoqdir does and how it must behave, in enough detail to rebuild it from an
empty folder. There's no code here and no required design: use the simplest
one that meets every rule.

A build is judged against sections 4 (behavior) and 7 (tests).

## 1. What Qoqdir is

A light, fast, reliable file explorer for Windows 10/11, meant to replace
Explorer for everyday work and to be started from Windows Terminal. The idea
(tabs, a folder tree, a fast detail list) comes from CubicExplorer, but it is a
new and much smaller program.

Priorities, in order:

1. Reliable: it never freezes, never loses a tab, never shows surprise popups,
   never damages or loses files.
2. Simple: little code, simple logic, few moving parts. Avoid bugs by design
   instead of patching them one by one. When in doubt, leave a feature out.
3. Fast: faster than Explorer to start, to open folders and to filter.
4. Easy to use: keyboard first, Explorer's shortcuts, nothing new to learn.
5. Portable and easy to maintain: one exe, nothing installed, readable code.

## 2. Working rules

- Keep it small. One clear mechanism beats several special cases. If a rule here
  would take a lot of code, look for a simpler rule first.
- No features that aren't in this document (no themes, plugins, previews,
  search indexes, tabs that come back by themselves).
- Let Windows do the file work. Copy, move, delete, rename, paste, context
  menus, Properties, Open With, icons and type names all come from the Windows
  shell, so they behave exactly as in Explorer: progress windows, conflict
  questions, undo, Recycle Bin. No copy engine or menu entries of our own for
  these.
- Tests never touch the desktop: no global keystrokes or mouse input, no taking
  the focus, no dialogs, no sounds. They drive the app from inside its own
  process, and never close windows or delete files they didn't create.
- Run every check (8) before calling a change done. For a bug, first add a test
  that fails, then fix it.

## 3. Hard constraints

- Platform: Windows 10 and 11, x64, native Win32 UI (standard Windows controls,
  so it looks like part of Windows). No web view, no UI framework, no .NET, no
  runtime to install.
- Language: C++ (see 3.1). Tools: MinGW-w64 GCC 13 with CMake and Ninja, run
  from its own folder. Nothing installed system-wide, no Visual Studio.
- Output: one `qoqdir.exe`, statically linked, no DLLs next to it, well under
  1 MB. Its embedded manifest asks for per-monitor DPI awareness (v2), long
  paths and the modern common controls.
- Portable: everything it writes is next to the exe:
  - `qoqdir.ini` for settings, created on the first save. In a read-only folder
    nothing is saved, and that is not an error.
  - `Bookmarks\`, created at start if missing.
  - `qoqdir-notes.txt` for the notes (5.12), created at start if missing.
  - Nothing in the registry or AppData. The one exception is the crash log in
    `%TEMP%` (4.10).
- Names: "Qoqdir" in window titles and messages, lowercase `qoqdir` in file
  names (`qoqdir.exe`, `qoqdir.ini`, `qoqdir-*.log`).
- Unicode everywhere: file names in any language show, sort, rename and open
  correctly. Paths over 260 characters never crash or hang the app; they work as
  far as Windows allows (its long-path setting is off by default, and Explorer
  can't open such folders either).

### 3.1 Notes from two earlier builds
Qoqdir was first built twice, in C++ and in Rust, with the same features and
tests, both kept level until 1 December 2026. Since then only the C++ version
is kept (the Rust one was also taken out of the git history). Where C++ misused
memory, Rust stopped cleanly on the same bug, so the C++ build must stop loudly
on such mistakes: GCC's library checks (`_GLIBCXX_ASSERTIONS`) and its signed
overflow trap stay on.

## 4. Behavior rules

What the user sees. Each rule must hold in every situation.

### 4.1 Never freeze
- The window keeps answering while any folder is read, however slow: a sleeping
  USB disk, a slow NAS, a share that never answers (Windows can take 20 to 60 s
  to give up). A key or click reacts at once (well under 100 ms), Enter on such
  a path too.
- That covers every place a path is touched: opening a folder, the address bar
  (looking up a typed command's program on the PATH), the tree, a shortcut to a
  network folder, icons on a slow disk, refreshes, a new folder (made on a
  worker).
- Files dragged over a tab, the list, a folder's row or a tree folder whose
  folder isn't on one of this PC's own drives are accepted only once a worker
  has found that server answering. It's asked the first time the drag comes
  over; until it answers, or if it never does, the drop is refused. In the
  list the folder shown is asked first and a row after it, so a drag over a
  share that is off asks it once, not once per row crossed. The folder's drop
  target, which must answer a drag at once, is fetched on the window thread. A
  shortcut on the network is never read for a drop (that waits on its server).
- Paste, Copy, Cut, the menus, Properties, a drag out and the end of a rename
  talk to the shell on the window thread. For a folder not on this PC's drives,
  a worker asks its server first, 1 s at most; if it's late, the status bar
  says "Can't reach \\server\share" and the command isn't done.
- Yes to "Save these tabs?" (5.7) first asks each network tab's server and the
  Tabs folder's, on workers, 3 s at most (Windows calls a window not responding
  after 5). One that is silent by then keeps the window open and is named.
  Ctrl+S asks the same before writing, so a close, which waits up to 3 s for a
  Ctrl+S save still running, never waits on a server.
- A file in a network folder is opened only after a worker has found it there.
- A load taking more than about a quarter second shows "Loading…" until it
  arrives or is replaced. Then the earlier message comes back ("Refreshed" after
  F5), unless the tab moved.
- File type names and icons are fetched on the loader thread too. A type's icon
  handler (another program's DLL) can hang, and then it hangs the load, not the
  window (Explorer hangs). Drawing a row asks Windows nothing.
- Known limit: after a load, the folder's time is read and its watch set up on
  the window thread, and opening a shortcut reads the .lnk there. A server that
  stops answering at exactly that moment holds the window for Windows' timeout
  (about 20 s), and so does one that stops between a worker's answer and a drop
  or save. A server that is off from the start never does: the load fails on
  the loader thread. The notes' file (5.12), next to the exe, is read on the
  window thread when a reading window comes to the front, and written there at
  each save.

### 4.2 The newest request wins
- A new navigation (another folder, Back, another tab) replaces any load still
  running; the old result is ignored when it comes. The one exception is a tab
  switch's own read when a move takes over from it (below).
- A tab's folder, history and title change only once the new folder has
  loaded. A failed or slow load never leaves a tab half updated.
- A move that takes over from a tab switch lets the switch's read finish. The
  tab shows what it finds, own icons included, as the switch would have, and
  the move continues from that folder. If the move fails first, the tab keeps
  loading until that read is back, with the move's error showing, an automatic
  refresh waiting and the folder not read a second time. A message shown in the
  meantime stays, so does the address bar's text (5.3), and a read that comes
  back with an error shows the tab not available.
- Refreshes never pile up: F5 while the folder still loads starts nothing, so
  holding F5 on a slow share starts one load. A held Backspace, Alt+Left,
  Alt+Right, Alt+Up or Alt+Home doesn't repeat while the folder it went to
  loads: one folder at a time.
- An automatic refresh (the folder changed on disk) never cancels a navigation
  or interrupts a rename; it waits.
- A rename box that is open when a move lands goes away with the rows, and the
  name typed so far is dropped as if by Esc (the move closed it, not the user).
  The same happens when Ctrl+O's saved tabs come in, when a typed path turns
  out to be a file to open, when a failed move brings back the filter it
  cleared (5.4), when New folder's reply clears the filter (5.8), and when the
  window closes (its question, 5.7, would take the focus and give the file that
  name).

### 4.3 Tabs keep their folder
- A tab never changes its folder by itself, with one exception: if its folder
  has become a file (a refresh or tab switch finds one there), it shows the
  file's folder with the file selected, as a tab made on a file does.
- If the folder is unavailable (deleted, drive removed, network not connected
  yet), the tab stays on it with an empty list, and the status bar says
  `"<folder>" is not available: <Windows error text>   (F5 tries again)`.
  When the folder is back, F5 shows it and the message goes away.
- While a folder is unavailable there is nothing to act on: paste, new folder
  and the empty-space menu do nothing, its tab takes no drops, and none of them
  waits on the unreachable server (asking Windows about one can block for 20 to
  40 s).
- Going to a folder that can't be opened (typed, Back, a link) doesn't move the
  tab. It stays where it was, the status bar shows the error, and it beeps.
- A history entry whose folder is gone is dropped when Back or Forward fails on
  it, so Back and Forward can get past it.

### 4.4 No surprise windows
- No message boxes of our own for errors: errors go to the status bar with a
  short beep. The only dialogs are Windows' own for file operations the user
  started (progress, overwrite questions, confirming a permanent delete,
  Properties, Open With), the help (F1's keys and the command line's), and
  three questions: before closing a window with four or more tabs (5.7), before
  opening many files (5.4), and before a line of the notes runs a command or
  opens a file (5.12).
- An unreachable place never brings up a Windows "can't access" window. For
  example, a shortcut to a folder on a server that is off gives the status
  message and is not handed to Windows.
- Folders always open in Qoqdir, never in an Explorer window. That includes the
  context menu's Open and Open in new window, shortcuts, and a shortcut's Open
  file location (the target's folder, with the target selected).

### 4.5 Live but calm
- Changes by other programs (files created, deleted, renamed, changed) show up
  by themselves within about half a second, keeping the selection, focus and
  scroll position. A burst of changes causes one refresh, not hundreds, and the
  watch stays while the same folder is shown.
- When another folder is shown, a refresh asked for the old one is dropped,
  unless the old folder's own changes asked for it and it is inside the new
  one. A notice the old watch sent before it went reads nothing.
- A change made while the folder was still being read is caught too: the
  folder's modified time is compared once the watch is in place.
- A share can answer from Windows' cache for minutes after it told of a
  change (Samba's directory leases: a file made on the server took 4 minutes
  to show). So when a notice about an item in the folder brings a read that
  shows nothing new, the folder is read again after 2, 4, 8 and 16 s and then
  every 30 s, until a read shows a change or 10 minutes have passed; showing
  another folder ends it. A notice about the parent folder, or one that comes
  within 2 s of a read that showed a change (that read showed it), starts
  none.
- If another program deletes or renames the shown folder itself, the tab
  notices and shows the "not available" state (4.3).
- Plugging in or removing a drive updates the tree and This PC.

### 4.6 Selection and focus
- Going up (or back to a parent) selects the folder you came from.
- After a delete, the item that followed the deleted ones is selected, if the
  list is still on their folder. A folder shown since, even the same one again,
  keeps its own selection.
- After creating or renaming an item, that item is selected. A new folder is
  selected with its name box open, if the list stayed on its folder while it
  was made (as after a delete). The box waits until the folder is made and read
  (a slow share), and only opens if the user hasn't started typing in another
  box in the meantime.
- Something in the list always has the keyboard focus, so the arrow keys work
  at once.
- Switching tabs brings back each tab's selection, focus and scroll position;
  the list jumps there without Windows' smooth-scroll glide.
- When the window is activated again, the focus goes back where it was.

### 4.7 Fast with big folders
Targets on an ordinary SSD laptop with a folder of 10,000 files (faster is
fine):
- Open and show the folder: under 1 s.
- Filter as you type: under 0.1 s per key.
- Sort by any column: under 0.1 s. Names are compared by sort keys made once
  per name, in Explorer's order. A folder is sorted as it is read, off the
  window thread.
- Copy all 10,000 selected files to the clipboard (Ctrl+C): under 3 s. A drag,
  Delete or the menu on them: a few seconds at most.
- The copy or delete itself runs at Windows' speed, and the window keeps
  answering.
- The window shows well under a second after start (the first folder's rows
  after about 0.2 s): the first read runs while the controls are made, and the
  Bookmarks watch, the address bar's completion and the folder's own watch wait
  until its rows are drawn.
- A tree folder with 20,000 subfolders (`C:\Windows\WinSxS`) is filled a part
  at a time, about 30 ms of work each, so the window never waits half a second
  (with an antivirus hooking every insert, 10,000 at once held it 1.3 s).
- A folder full of programs only reads the own icons of the rows on screen
  (5.4): reading all 700 of `C:\Windows\System32` at once took 2 s of CPU.

### 4.8 Never lose data
- Delete goes to the Recycle Bin. Shift+Delete deletes for good, after Windows'
  own question.
- Renaming to an empty name, or to the same name, does nothing.
- Files dropped back on the folder they are in do nothing, whatever key is held
  and wherever the drag comes from (this window, another Qoqdir window,
  Explorer). So does a folder dropped on itself or on a folder inside it.
  Dropped on a folder in it, files go into that folder (5.8). A drag that can
  only make shortcuts is let through: a shortcut can go anywhere.

### 4.9 Quiet
- It beeps only for user errors (a bad path, an impossible action), and never
  in the self-test.
- Background work started from Qoqdir (copies, Properties windows, saving the
  tabs, a delete, a new window, a terminal or command being started) may finish
  after the main window closes. Closing the window doesn't kill it.

### 4.10 Crashes
- On an internal bug the program stops at once instead of running on with
  corrupt memory. When it can, it writes the reason to
  `%TEMP%\qoqdir-crash.log` on one line, after the time and the version: the
  fault's address, the failed check, or the exception a library error would
  have thrown, with its type and message. A fault inside a DLL (another
  program's shell extension, say) stops it and is logged the same way, on any
  thread.
- Another program's message is never taken for one of Qoqdir's own replies.
  Programs broadcast numbers in the range the window uses for its workers'
  replies, with anything in them, so the window only takes the object a reply
  carries when its own worker handed that object over. A reply with no object,
  only a result (Ctrl+S, a bookmark, a terminal, a new window), is marked as
  its worker's own.
- A window that answers nothing for 5 s (Windows calls it not responding) gets
  a line in the same log saying where its thread is: each stack frame as an exe
  offset or a DLL name (in UTF-8, whatever its letters), so a hung shell
  extension names itself. The program goes on; one line per hang. On an ARM64
  PC, where the x64 exe runs emulated, the walk can't get past Windows' own
  code there, and the line names only that.
- Long use leaves nothing behind: opening folders and tabs over and over
  doesn't pile up handles, GDI or USER objects (Windows allows a program 10,000
  of each kind of window object, and then drawing fails).

## 5. Features

### 5.1 Window layout, top to bottom
As in Windows' File Explorer, the tabs come first, above the toolbar.
1. The tabs, with a "+" button at the right for a new tab (5.7), flat like the
   toolbar buttons. On Windows 11 they are the title bar, as in Explorer:
   Windows' own minimize, maximize and close buttons follow "+" at the right
   end, on a frame in the tab bar's gray, and the row is as tall as those
   buttons. Where there is no tab and no button, the row is title bar: a drag
   there moves the window, a double-click maximizes it, a right-click gives the
   window menu, and its top edge resizes the window. A middle-click on the bar
   right of the tabs opens a new tab, like "+". After "+", a space half a
   caption button wide stays title bar, however many tabs there are.
   Maximized, the buttons work right up to the top edge of the screen, and
   close also in the corner where the mouse stops. Windows 10, which can't
   colour a caption, and a high-contrast theme keep the normal title bar above
   the tabs; there a double-click or middle-click on the empty part of the tab
   bar opens a new tab.
2. Toolbar: Back, Forward, Up, Refresh and Home buttons (Explorer's icons from
   Windows' icon font, as tall as the text; Refresh does what F5 does), the
   address bar (stretches), the filter box (120 pixels wide at 100% scaling),
   the view button, icons or details (5.4), and at the right end "…" (More).
   More opens a menu of what has no button, for those who don't know the
   keys: New tab, Reopen closed tab, Save tabs, Open saved tabs; New folder,
   Copy as path, Open a terminal here; Hidden files, Folder tree, Notes, each
   with a check while shown; Keyboard shortcuts. Each line shows its key and
   does just what the key does, on the list. The buttons
   are flat like Windows' toolbars: just the icon on the window's gray. Under
   the mouse a button is GitHub's hover gray, RGB(239, 242, 245), in a frame of
   its border gray, RGB(209, 217, 224), and pressed it is all the border gray
   (a high-contrast theme keeps its own look). While empty, the filter box
   shows a small pale funnel from the same icon font at its right end,
   quieter than a word; typing hides it.
   Home (and Alt+Home) opens the Home folder in this tab: the user folder,
   unless another was chosen on the Home button's right-click menu. "Make this
   folder Home" takes the folder shown (not This PC, nor a tab whose folder is
   unavailable); "Reset Home to user folder" goes back (grayed out when it
   already is). The status bar says what Home is now. The choice is saved in
   `qoqdir.ini` at once (5.11); other windows open at the time keep their own
   Home until they restart.
3. The folder tree on the left with the notes under it (5.12), a splitter, and
   the file list on the right. Ctrl+B hides the tree, the notes and the
   splitter (5.5).
4. Status bar: item counts and selection size on the left, messages on the
   right.

The window title is just the folder's name (`This PC` for This PC), as in
Explorer; the window's icon says which program it is. Both show on the taskbar
and in Alt+Tab, and when the tabs are in the title bar, only there.
Back, Forward and Up are disabled when they can't do anything. Each of the seven
buttons and the filter box has a tooltip with its name and key ("Back
(Alt+Left)", "Filter (Ctrl+F)"), and screen readers read the same name.

### 5.2 Look
- GitHub's light colours: the list, the tree and the notes are white, and
  around them (the toolbar, the gaps between the panels, the current tab)
  GitHub's light gray, RGB(246, 248, 250) (`#F6F8FA`). Windows' own controls
  keep theirs: the light blue of a selected row or node, the white of the
  address and filter boxes, the status bar's gray. No dark mode. A
  high-contrast theme's colours replace these, also when the theme is turned
  on while Qoqdir runs.
- A pale line, GitHub's RGB(223, 228, 233), runs under each row of the file
  list so the eye can follow a row across the columns. Horizontal only, and
  none below the last row. A selected or hovered row has none (its own frame
  marks it), and neither has the focused row while Windows shows its dotted
  focus frame (it hides it until a key is pressed). The same line runs under
  the column header as far as its columns go. In a high-contrast theme it uses
  the theme's gray text colour.
- Qoqdir draws the file list's rows itself, pixel for pixel as Windows draws
  them: the theme's look for a selected, hovered or highlighted row, its icons,
  margins, kerning, and "…" where text is cut. Windows' own drawing laid out
  every cell's text again on every paint, most of the cost of a page.
- A line in the same pale colour marks where the panels meet: one between the
  tree and the notes, and one between those and the file list, each in the
  middle of the gap. No line next to a hidden panel.
- All tabs have the same width: 150 pixels at 100% scaling while they fit, then
  all narrower together as more open, down to 80. Past that the bar scrolls,
  with arrows at its right end. Switching tabs (wheel, click, key) changes only
  the two names the bullet moves between, and the bar scrolls only as far as
  needed to show that tab whole. No other tab moves or is redrawn, so a fast
  wheel leaves the names readable.
- Qoqdir draws its two tab bars (folders and notes) itself, in Explorer's
  style; Windows' plain tabs drew the current one hardly whiter than the
  others. The bar is a darker gray, RGB(230, 234, 239), and continues behind
  "+". The other tabs sit on it with their names in GitHub's muted gray,
  RGB(89, 99, 110), lighter than the current tab's black and still clear on
  the bar. The current tab is outlined in GitHub's border gray,
  RGB(209, 217, 224), and joined to what is below it, in that
  colour: the toolbar's gray for folder tabs, the notes' white for note tabs.
  Its name starts with a bullet ("•"), the way Windows' menus mark the chosen
  option. A high-contrast theme's colours replace these. While files are
  dragged over another tab, that tab shows as current, to show where they'll go.
- Tab captions are folder names, left-aligned; long ones are cut with "…".
- The list and tree use Explorer's visual style and the system font at the
  current DPI. Everything scales correctly when the window moves to a monitor
  with a different DPI (fonts, row heights, column widths). The list's column
  header is Windows' own on GitHub's light gray, RGB(246, 248, 250): Windows
  paints it white, and Qoqdir turns that white gray, leaving the black names
  and the sort arrow above them. As in GitHub's file list, Date, Type and Size
  are written in gray, RGB(89, 99, 110), and the names in black, so the names
  stand out. In a high-contrast theme, the theme's colours.
- The list's rows and the tree's nodes are 5 pixels taller (at 100% scaling)
  than Windows makes them for the font and icons, so they look less cramped;
  the icon and text stay centered in the row.

### 5.3 Places and paths
- A location is a folder path (local, `D:\`, or UNC `\\server\share\...`) or
  This PC, which lists the drives with label and icon, and as their Type
  "<drive type> · <free> free of <total>". The address bar shows the full path,
  or "This PC".
- The address bar accepts:
  - a folder path: opens in this tab; a file path: Windows opens the file and
    the tab stays;
  - `%VARIABLES%`, `/`, quotes and blanks around the text, `D:` (`D:\`),
    `D:work` (`D:\work`, from the root, never a folder Windows remembers for the
    drive), "This PC", and `..` inside a path;
  - `..` (up), or a subfolder's name: opens in this tab. A shortcut's name there
    counts as its path, so one to a folder opens it here too;
  - a path from the root without a drive (`\Windows`): on the current folder's
    drive or share, as in Explorer;
  - a path starting with `\\?\` or `\\.\`: the same folder, shown the plain way,
    unless it has no plain way (a volume's `\\?\Volume{...}\`, or `\\?\` with a
    name ending in a period or blank, which the plain way would rename; after
    `\\.\` Windows drops that ending anyway). `.` and `..` there go by name,
    never past the root; going up from the root uses the plain way where there
    is one (up from `\\?\C:\data.` is `C:\`, with `data.` selected);
  - anything else runs as a command, as the Run box (Win+R) would (`cmd`,
    `notepad file.txt`, a web address), in the current folder, with
    `%VARIABLES%` expanded. On This PC, or while the tab's folder isn't shown,
    it runs in the home folder (Windows would give it System32). If it can't
    run: `Can't find "<text>"` and a beep.
    While a tab switch is reading the tab's folder, Enter on anything but a
    full path or `..` waits until the folder is shown (until then a subfolder's
    name can't be told from a program's), then continues. It is dropped by
    going anywhere, the read failing, Esc, or moving on (the address bar no
    longer holding the text, or the focus gone; from the notes, for a notes
    line).
    Text that starts with a full path is a path: `"C:\Tools\app.exe" file.txt`
    doesn't run (the path alone does). A program named without a folder (`cmd`,
    `code`) is the one on the PATH, found the way the Run box finds it, never a
    file of that name in the current folder, where Windows would look first. A
    document's name (`notes.txt`) still opens the folder's own file. Extensions
    are read as Windows reads them: there's none if a blank follows the period
    (`Mr. Smith` is a program name). With several words, if the first word names
    something (a PATH program, a document), it is that and the rest are its
    arguments (`notepad my notes.txt`). Only otherwise is the whole line one
    name in the folder (`my notes.txt`), and never one containing `\` or `/`
    (Windows would run a `tool sub\x.exe` from a folder `tool sub`). A PATH
    program that doesn't start ends it there (`regedit import.reg` opens no file
    of that name). A web address is one, blanks and all. A folder in the current
    folder, or a shortcut to one, is never a command's name, first word or whole
    line, because Windows would open it in Explorer (4.4); so `v1.2 notes.txt`
    next to a folder `v1.2` opens the document. Blanks around the text don't
    count, nor does one pair of quotes around all of it (`"cmd.exe"` is
    `cmd.exe`; `"notepad notes.txt"` is one name). A name spelled so that
    Windows would still reach the folder's file (`"cmd" /k`, `cmd.exe.`) is run
    from nowhere, so it's not found. A web address that ends like a program name
    (`www.example.com`) is not a program: Windows gets it as
    `http://www.example.com`.
  - A command's codes for the selection (`%f`, `%n`...) are filled in first
    (5.12).
  - A path that doesn't work, or a command that can't run, stays selected in
    the box to be fixed, unless the focus moved before Windows answered.
  - Nothing, or only blanks and quotes: Enter goes nowhere and the path comes
    back as on Esc.
- Folder names autocomplete as you type (Windows' own). Esc puts the current
  path back and returns to the list. Typed text stays while folders load: the
  bar only changes when the tab moves, another tab shows, or on Esc.
- Ctrl+Backspace deletes the word before the cursor, in the address bar and the
  filter box.
- Text dropped on the address bar, from the notes (5.12) or another program,
  replaces what was there: its first line, selected and focused, ready for
  Enter. The drop runs nothing and is a copy.
- Ctrl+` opens a terminal in the folder shown: Windows Terminal if installed,
  otherwise cmd. During a tab switch's read it opens in that tab's folder; on
  This PC or an unavailable folder, in the home folder. It is found and started
  on a worker (4.1).

### 5.4 File list
- Detail view: Name, Date modified, Type and Size (right-aligned, empty for
  folders). Windows' own icons: the type's at once; a file's own (programs,
  shortcuts, icon files) a moment later, read for the rows on screen, a
  screenful at a time as the list scrolls (4.7). A refresh keeps the icons it
  has while it reads them again. Folders come before files.
- Icon view: the same items as Windows' 48-pixel icons in a grid, each with its
  name below, drawn by Windows (no previews of file contents, 6). Ctrl+Shift+3
  shows it and Ctrl+Shift+6 goes back to details, as in Explorer; the view
  button at the right end of the toolbar switches between them, showing a grid
  for icons and a list for details. The view belongs to the window, applies to
  every tab and is saved (5.11). Icons keep the sort from the details view (they
  have no header to click). A refresh keeps the scroll position; a tab that was
  in the other view shows its focused item instead.
- A name ending in a period or a blank (`data.`, which WSL can create) is listed
  and opens as itself, read with `\\?\` in front (a plain path drops that
  ending). Typed as a subfolder's name, or a name or `.` typed inside such a
  folder, it also goes with `\\?\`. Windows' shell takes such a name for a
  different item or none, so it is never handed one: Delete, Rename, Copy, Cut,
  Paste, New folder, Properties, the menus, a drag, opening a file, and a
  command or terminal started in such a folder do nothing and say "Windows
  can't take a name that ends in a period or a blank". A drop there is refused.
  Such a folder has no change watch (F5 reads it) and can't be bookmarked or
  saved as a tab.
- A device name (`CON`, `PRN`, `AUX`, `NUL`, `COM1`, `LPT1`; on older Windows
  `COM0`), which WSL or a Linux checkout can give a file, has no shell item
  either. The same commands do nothing with it, alone or with other items, and
  say `Windows can't take "CON", a device's name`. The shell says which names
  those are, asked once per name in the root of Windows' own drive (not the
  folder shown, whose server may not answer).
- Clicking a column header sorts by it; clicking again reverses. Name and Type
  start A to Z, Date and Size newest or largest first. Numbers sort by value
  (`file2` before `file10`), ties by name, Type by the text shown. The header
  shows the arrow. The selection stays.
- Hidden files are hidden unless "show hidden" is on (Ctrl+H: "Showing hidden
  files", "Hiding hidden files").
- Filter: a character typed in the list goes to the filter box, which filters
  at once (an input method's word as a whole). It matches anywhere in the name,
  ignoring case. With `*` or `?` it's a wildcard pattern (`*` any run, `?` one
  character), with `;` between several (`*.jpg; *.png`) and blanks around each
  ignored. Matches show from the top, but a highlighted match stays highlighted
  and in view. Esc clears it, Down goes to the list, Enter opens the focused
  item. Moving to another folder clears it as the move starts, and letters
  typed while that loads filter the new folder; a refresh keeps it. A folder
  that fails to open leaves the filter of the folder still shown, also when
  that move took over from another one still loading.
- Said once per run in the status bar, because Explorer users don't expect
  them: on the first typing that moves to the filter, "Typing filters the list;
  Esc shows all again"; on the first Backspace that goes up, "Up (Alt+Left goes
  back)".
- Rename in place with F2 or the menu: the focused item if selected, otherwise
  the first selected one, never one that is only focused (Ctrl+Down). The name
  is selected without its extension. Drives and This PC can't be renamed here;
  the status bar says so.
- Opening (Enter or double-click):
  - one folder: in this tab. One shortcut (`.lnk`) to a folder: that folder in
    this tab (Ctrl+Enter: a background tab). Other shortcuts and `.url` links go
    to Windows (the menu's Open too);
  - files: Windows opens them. More than 15 at once asks first (a held Enter's
    repeat doesn't answer, 5.9). A folder chosen along with them opens in a
    background tab if another tab came up in the meantime. A shortcut among
    them opens once its file is found, off the window thread (4.1); one whose
    file is gone opens nothing, brings up no Windows question, and says why
    (4.4);
  - several folders: a background tab each. Ctrl+Enter or Ctrl+double-click:
    folders in background tabs.
- Middle-click on a folder opens it in a background tab.
- Pressing below the last row and moving the mouse draws Windows' selection
  box, which picks the files it touches; a click there picks nothing. A click
  on a row's date, type or size is a click on the row, but pressing there and
  moving draws the box from that point, picking rows it touches anywhere. Rows
  touch edge to edge; the header's "Name" sits above the icons, and each header
  above its column.
- Status bar: `N items` (`N items (of M)` when filtered) and, with a selection,
  `K selected  <total size of the selected files>`. No count while the folder
  is still being read or is unavailable.
- Ctrl+Shift+C copies the selection's full paths, quoted, one per line (like
  Copy as path); with nothing selected, the folder's own path. Status: "N
  path(s) copied".

### 5.5 Folder tree
- Roots, in order: Bookmarks (the `Bookmarks` folder next to the exe, 5.6); the
  user's Desktop, Downloads, Documents, Pictures, Music and Videos (those that
  exist, with Windows' names and icons); This PC with the drives, open at
  start.
- Subfolders are read when a node opens (never blocking, 4.1), sorted
  naturally, hidden ones left out. A node has an arrow until it's known to have
  no subfolders. Closed and opened again, it shows its subfolders as they are
  now.
- F5 (Ctrl+R, the Refresh button) re-reads every folder whose subfolders are
  shown, every one known to have none, and an empty Bookmarks (which keeps its
  arrow, 5.6). A node whose subfolders are unchanged stays as it is; one whose
  subfolders changed shows them fresh, closing what was open below it.
- The tree follows the folder shown: when its subfolders (for Bookmarks, its
  shortcuts) change, through Qoqdir or another program, its node is re-read.
  The Bookmarks node is followed whatever is shown, so a shortcut dropped on it
  or made there shows at once. After a command from a node's menu, its parent
  is re-read, so a deleted folder leaves the tree; that Delete works like the
  list's (5.8), off the window thread (4.7). A change during a node's read gets
  it read once more afterwards.
- Clicking a node, or moving to it with the keyboard, opens it in this tab
  (clicking the selected node opens it again); a middle-click opens a
  background tab. Moving with the keyboard opens a folder or a folder shortcut,
  never a shortcut to a program or web page (those only on a click, Enter or
  the menu), nor one that claims to be a folder but leads to a file.
- Right-click gives Windows' menu for that folder (Open opens here; Open in new
  tab or window opens a background tab).
- Files dropped on a tree folder are copied or moved there as Explorer would,
  asking as 5.8 says. On a bookmark to an existing folder they go into that
  folder (read from the shortcut alone). The node under the pointer lights up,
  and a closed folder opens after about 0.7 s. Only folders take drops, on
  this PC or, once their server has answered, on the network (4.1): not This
  PC, a shortcut to a file or web page, or the files' own folder (4.8). Over a
  node that refuses, the status bar says why ("Only a folder takes a drop",
  "The files come from there", "A folder can't go into itself"). Over one that
  accepts, or over the list or a tab, the message goes away; released over the
  refusing node, it stays, saying why nothing was dropped.
- Backspace in the tree goes up.
- The splitter sets the tree's width, which is remembered; dragged past the
  window's edge, it keeps the width shown.
- Ctrl+B hides the tree and splitter and the list takes their place,
  remembered (5.11); pressed again, the tree comes back as wide as before
  ("Folder tree hidden; Ctrl+B shows it", "Showing the folder tree"). While
  hidden it still follows the folder shown, the focus moves from it to the
  list, and Tab skips it.

### 5.6 Bookmarks
- Bookmarks are ordinary files: `.lnk` shortcuts, `.url` links, and plain
  subfolders for grouping, in the `Bookmarks` folder next to `qoqdir.exe`. No
  database or special format: they're added, renamed and deleted like any
  file. Alt+drag a folder into Bookmarks, or choose "Bookmark this folder" on
  its tab's menu, which writes the shortcut and shows it in the tree. The
  shortcut is named after the folder; one for another folder with the same name
  becomes "logs (2)" and so on, even while the first is still being written (on
  a server that is off that takes a while), in this window or another.
- The Bookmarks node is open at start and lists its subfolders, then its
  shortcuts. While empty it keeps its arrow, and shows the first bookmark as
  soon as it's made. A folder inside Bookmarks lists its own the same way when
  expanded, so bookmarks can be grouped. Shortcuts show the name and icon
  Windows gives them ("Work", not "Work.lnk") and have no expand arrow.
- Choosing a bookmark in the tree works like opening it in the list (5.4): a
  folder opens in this tab, anything else goes to Windows, and an unreachable
  folder gives the status message, never a Windows popup. With the keyboard
  only folder shortcuts open; a program or web link needs a click, Enter, or the
  menu (5.5). Middle-click (or Open in new tab) opens a folder in a new
  background tab; on any other bookmark it does nothing, as on a file in the
  list.
- A bookmark to a program (.exe), opened on its own, is started by Qoqdir as
  Windows starts it: in the shortcut's Start in folder (the shortcut's own
  folder when it names none), with its arguments and their %VARS%, its window
  state, hotkey and the window's monitor, and the shortcut's path, where a
  console finds its look. That takes less than half the time of Windows'
  handling of shortcuts. Windows starts any it does more for or checks first:
  one set to run as administrator, an installer's shortcut, one with a
  compatibility setting of its own, a shortcut or program marked as downloaded,
  one on a server or a disk image (a CD drive), a program whose App Paths entry
  adds folders to the PATH, any while the PC's rules limit which programs run,
  and any start that fails. Shortcuts outside Bookmarks are Windows' to start.
- A shortcut made on the same drive as its target also stores the relative way
  from itself to the target (Windows does this). When the drive letter in the
  full path is gone, that way is tried, so bookmarks and saved tabs on a flash
  drive keep working when it comes back under another letter. A drive that is
  there is never asked here: a sleeping disk or a server that is off would
  freeze the window (4.1, 4.4).
- The Bookmarks folder is created if missing. If it can't be, the app still
  runs.

### 5.7 Tabs
- Any number of tabs, each with its own folder, Back/Forward history and view
  (selection, focus, scroll). A tab shows its folder's name, left-aligned, cut
  with "…" when too narrow; `&` shows as a normal character.
- A new tab (Ctrl+T, "+", a middle-click on the empty part of the bar, 5.1)
  opens Home (5.1) and is shown; "Duplicate tab" on a tab's menu opens its
  folder again. A double-click on a tab only clicks it. New tabs always go at
  the end of the bar.
- Ctrl+W, a middle-click, the tab's menu or the current tab's × closes a tab;
  the last one can't be closed, and shows no ×. A second quick middle-click
  where a closed last tab was opens nothing. Only the current tab has a ×, at
  its right end, its name cut short of it; a tab that files are dragged over
  looks current meanwhile but gets none. A slip can't close a tab with it:
  the × closes only when the button goes down and comes up on it, and not
  for a double-click's time after the current tab changed, so neither the
  click that made a tab current nor a second click after a close (the next
  tab's × slid under the pointer) closes one. A press on it moves no tab.
- Ctrl+Shift+T reopens the tab closed last, where it was, with its folder,
  history and view, and shows it. The ten closed last are kept while the
  window is open, also those Close other tabs closed. After a close the
  status bar says `Closed "photos": Ctrl+Shift+T brings it back`; with none
  left, Ctrl+Shift+T says "No closed tab to reopen".
- A tab's menu: "Duplicate tab", "Close tab   Ctrl+W", "Close other tabs"
  (disabled with one tab), "Bookmark this folder", "Save tabs   Ctrl+S", "Open
  saved tabs   Ctrl+O".
- Switching: a click (the tab becomes current as the button goes down); the
  wheel over the tabs or above them up to the window's top edge (up: the tab to
  the left; stops at either end); Ctrl+Tab and Ctrl+Shift+Tab (wrapping
  around); Ctrl+1 to Ctrl+8 (that tab, or the last); Ctrl+9 (the last).
- A tab dragged along the bar passes another once the pointer is past that
  tab's middle (a slip during a click moves nothing); Ctrl+Shift+PgUp/PgDn move
  the current tab one place. A moved tab keeps its folder, history and view and
  stays current; this order is what Ctrl+S saves.
- Files dragged over a tab show it as current while over it (the real current
  tab keeps its bullet). A drop copies or moves into its folder as Explorer
  would, asking as 5.8 says. Not onto This PC, a tab not loaded here or failed,
  or the files' own folder (4.8); a network tab only once its server has
  answered during this drag (4.1).
- Tabs aren't remembered automatically. Ctrl+S saves them as shortcuts in
  `Bookmarks\Tabs`, numbered in order ("1 logs.lnk"), replacing the shortcuts
  there (and saying so) and leaving anything else alone. The new set replaces
  the old one only once all of it is written. A save that can't write every
  tab (a name too long, a full disk), or where a tab's server doesn't answer
  within 3 s (4.1), writes nothing and says "Can't save every tab in
  Bookmarks\Tabs". A save cut short (a shutdown) leaves the old set, maybe with
  new files named "1 logs.lnk.new", which the next save removes first.
- Ctrl+O opens the saved folders as tabs after the open ones, skipping any
  already open, and shows the first new one. Renaming the folder keeps a set.
  Both run on a worker (a folder may be on a server that is off). A held Ctrl+S
  saves once. Saves to the same Tabs folder take turns across windows and
  copies: a later one waits for the one writing, then replaces its set; Ctrl+O
  reads only between saves. A save that can't delete a read-only old shortcut
  writes nothing.
- Closing a window with four or more tabs asks "Save these tabs in
  Bookmarks\Tabs before closing?": Yes saves them right then (after any Ctrl+S
  still writing, in any window) and closes; No closes; Cancel keeps the window.
  If Yes can't save them all, the window stays and says "Can't save every tab in
  Bookmarks\Tabs"; if a tab's server is silent for 3 s (4.1), it stays and says
  "Can't reach \\server\share, so the tabs are not saved", writing nothing.
  With fewer tabs it closes at once; a shutdown never asks (5.11). A window
  closed while others stay open asks too. The box itself is checked by hand;
  what each answer does, by the self-test.

### 5.8 File operations (all done by Windows)
- Ctrl+C, Ctrl+X, Ctrl+V: the clipboard works with Explorer both ways; paste is
  Windows' own (progress, conflicts, undo). The status bar says "N item(s)
  copied" or "N item(s) cut".
- Delete goes to the Recycle Bin without asking. Shift+Delete deletes for good
  after Windows' question, and so does Delete where there's no Recycle Bin (a
  share, some USB sticks).
- Rename: F2 (5.4). Windows asks about a name already taken ("b (2).txt") and a
  changed extension, as in Explorer (checked by hand).
- New folder: Ctrl+Shift+N, or New > Folder on the empty space's menu
  (Windows' own would start no rename outside Explorer). It makes "New folder"
  (or "New folder (2)"...) off the window thread (4.1), then selects and
  renames it (4.6). If it can't, the status bar says why.
- Context menus: on items, Windows' full menu for the selection (with Shift,
  the extended one). On empty space: Paste and Paste shortcut (grayed out with
  no files copied; Paste is Ctrl+V), Open in new window (a second Qoqdir window,
  one title bar down and right, the same size, maximized if this one is, and at
  the screen's top left if it would go off screen), Open in Explorer and Search
  in Explorer (for what Qoqdir leaves to Explorer, 6), then Windows' folder menu
  (New, Properties...), which lacks the Paste items Explorer adds itself.
  Ctrl+C marks files "copy or link" as Explorer does, otherwise Windows refuses
  Paste shortcut. The Menu key or Shift+F10 opens the focused item's menu.
  Owner-drawn and cascading menus (Send to, New, Open with, other programs'
  entries) work. A program started from a menu runs in the items' folder, as
  with Enter and in Explorer. A folder's or shortcut's menu starts with Open in
  new tab (Ctrl+Enter), since Windows only shows its own in Explorer. The one
  item a command on Windows' menu creates (Create shortcut, Send to's zip,
  New's files; not Open, whose program may create a lock file) is selected as
  Explorer does, once it shows up within 10 s, unless the selection changed in
  the meantime.
- Properties: Alt+Enter.
- Drag and drop: files dragged from the list to any program or folder (copy,
  move, link; a This PC drive only copy and link), and dropped from anywhere on
  the list (the folder shown), a tab, or a tree folder (5.5). A right-drag, and
  a plain drop into Qoqdir that could move files, give Windows' drop menu (Copy
  here, Move here, Create shortcuts here, Cancel), so nothing moves by accident;
  while the menu is up, the drop target stays highlighted. With Ctrl, Shift or
  Alt a drop copies, moves or links at once; one that can only copy (a zip
  folder, a web page) copies at once.
- A folder's row takes a drop and is highlighted while files are over it,
  asking as above; so does a shortcut to a local folder, for its target (5.5).
  What a drag carries is read from the drag itself, so a folder being dragged
  takes no drop and isn't highlighted, and over a file or the empty space of
  the files' own folder nothing happens (4.8).
- Over a file's row, the header, the empty space or a shortcut whose folder is
  gone, the folder shown takes the drop. In a network folder the folder shown
  and a folder's row take one once their server has answered during this drag
  (4.1); a shortcut's row there is not read, so the folder shown takes it.
- When a drop would ask, the drag tip says "Copy or move to" the folder, with
  no icon (none of Windows' icons means "a menu will come"); with Ctrl, Shift
  or Alt it's Windows' own tip.
- Undo is Windows': Ctrl+Z on the desktop or in Explorer undoes Qoqdir's last
  rename, move, copy or delete (one undo list per session). Other programs
  can't trigger it, so Qoqdir has no undo of its own.

### 5.9 Keys and mouse
Anywhere in the window:

| Keys | Action |
|---|---|
| Ctrl+T / Ctrl+W | new tab (on Home) / close tab |
| Ctrl+Shift+T | reopen the tab closed last |
| Ctrl+S / Ctrl+O | save the tabs (in the notes: the notes, 5.12) / open the saved tabs |
| Ctrl+Tab, Ctrl+Shift+Tab, Ctrl+1 to 9 | switch tab |
| Ctrl+Shift+PgUp / Ctrl+Shift+PgDn | move the tab left / right |
| Ctrl+L, Alt+D, F4 | address bar (text selected) |
| Ctrl+F, F3 | filter box |
| F5, Ctrl+R | refresh the list and the tree (5.5); the status bar says "Refreshed" |
| Ctrl+H | show or hide hidden files |
| Ctrl+B | show or hide the folder tree (5.5) |
| Ctrl+M | show or hide the notes (5.12) |
| Ctrl+Shift+3 / Ctrl+Shift+6 | icons / details in the file list (5.4) |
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

A held Enter repeats. Enter (also with Ctrl or Alt) acts once, on the first
press; the repeats must not reach anything that gets the focus after it, such
as the list after a folder opened from the address bar or the notes, or a
question Qoqdir asks right then: before a notes line runs (5.12), or before
more than 15 files open (5.4). In the notes, Enter alone still types new lines.

### 5.10 Command line
Options start with `-`; the folder options take their folder after `=`. No
console window appears.

```
qoqdir [options] [folder ...]

  {folder}           open the folder in a tab (relative paths work: qoqdir .)
  {file}             open the file's folder in a tab, with the file selected
  --tab="{folder}"   the same: --tab="D:\logs"
  -t="{folder}"      short for --tab=: -t="D:\logs"  -t="C:\My Files"
  -h, --help, -?     print the command-line help
```

- `-t=` and `--tab=` are the safe forms for scripts: everything after `=` is
  the folder, even a name starting with `-`. `--tab=` arrives whole in cmd,
  Windows PowerShell 5.1, PowerShell 7 and Git Bash (with PowerShell's
  variables filled in; Git Bash leaves `~` after `=` alone, `"$HOME"` works).
  `-t=` too, when the folder is quoted (unquoted, PowerShell takes `-t=...` as
  its own switch: a dot splits it and variables aren't filled in). Git Bash
  turns an argument starting with `/` into a path, so there's no `/t`.
- Each folder opens once, in order (the same folder in another letter case or
  with a trailing backslash is one tab); the first is shown. With none: Home
  (5.1), the user folder unless another was chosen. A chosen Home that can't be
  read at start gives way to the user folder, saying why, and stays Home.
- A file opens its folder with the file selected (`explorer /select,`). It's
  found to be a file when its tab loads, so a server that is off never holds up
  the start (4.1); a folder opened in that tab before then is shown instead.
- `qoqdir .` opens the terminal's folder; `D:` is `D:\`, `D:work` is
  `D:\work`; `qoqdir "This PC"` opens This PC, as the address bar does.
- A folder that can't be opened still gets its tab, "not available" (4.3),
  because network drives may connect later.
- `-h`, `--help`, `-?` print the help and exit with 0; an unknown option prints
  "Unknown option: -x" above it and exits with 1. The help goes to the output
  if it's redirected (a file, a pipe, `nul`), otherwise to the terminal it was
  typed in, otherwise (a shortcut, Run) to a box titled with the version. In a
  terminal that is already waiting for its next command (cmd and PowerShell
  don't wait for a window program), it goes below that line. PowerShell then
  gets an Enter for a fresh input line, but only at its own input line (`PS
  C:\> ` before the cursor), never into a script's question or text typed
  ahead. cmd and `.bat` files get none.
- The help is short and plain, at most 72 columns: version, usage, options,
  examples, notes on quotes and scripts, the files next to the exe.
- F1 shows the keys help over the window: 5.9's main keys in three groups
  (navigation, tabs, files), plus what Explorer users wouldn't guess (typing to
  filter, Backspace for up, Alt+drag onto Bookmarks, saving tabs, Ctrl+H). One
  action per line, named as in the menus, with its main key; a second key only
  when it does something the first can't (Ctrl+F filters from anywhere).
  Explorer's other keys work but aren't listed, nor are Enter and Ctrl+C. No
  tab stops. It ends with the command line by example and "More detail: type
  qoqdir --help in a terminal".
- When the first folder shows, the status bar says "F1 shows the keys", unless
  it has something else to say; a folder that fails to open says why instead.
- `--selftest` runs the self-test (7.2) in `qoqdir-test.exe`; the exe users get
  treats it as unknown. It isn't in the help.

### 5.11 Settings (`qoqdir.ini`)
Saved when the window closes or Windows shuts down, and loaded at start:
- window position and size (the normal, restored size, in screen coordinates,
  so a taskbar at the top or left doesn't move it at every start) and whether it
  was maximized (also when it was minimized from maximized). Windows only
  maximizes a window by giving it the focus, so one a script starts without
  focus (7.3) shows at its normal place; when it closes, a saved "maximized"
  stays, unless it was maximized in the meantime;
- tree width, notes height, and whether the tree and the notes are shown;
- the note shown (`NotesPage`, from 1; past the last note means the last,
  5.12);
- column widths (stored independent of DPI), also when the window closes in
  icon view, which keeps the details' widths; a width of 0 or less means the
  default;
- sort column and direction, and whether the list shows icons (`IconView`);
- show hidden files;
- Home (`Home=`, 5.1), if one was chosen. It's written when chosen, not when
  the window closes. Before the first one is written, a file in the system's
  code page, or one saved by hand as UTF-8 with a BOM, is converted to UTF-16
  with all its keys kept, so a folder name in any script comes back whole;
  Windows then keeps the file that way. By hand: a full path, quoted or not;
- whether a notes line asks before running a command or opening a file
  (`AskNotes`, 5.12). This one is written when "Don't ask again" is chosen, and
  on close only into a file that has none (as `AskNotes=1`). Otherwise a window
  that still asks would undo another's choice as it closes, and one that no
  longer asks would undo an `AskNotes=1` the user wrote.

Nothing else: no tabs, and no paths except Home. A saved network path could be
unavailable at the next start, and a predictable start is better; a Home that
can't be read gives way to the user folder (5.10). Missing or broken values
fall back to the defaults, and a missing or read-only file is never an error.
A saved position must be on a monitor, with its size cut to what a window can
have: a width far wider than the screens would reach one from anywhere. A
window started with its own place and size (in its `STARTUPINFO`, as Open in
new window starts one, 5.8) opens there instead of at the saved place, if that
is on a monitor.

### 5.12 Notes
- A plain text board under the folder tree for keeping text and paths:
  Windows' rich edit box in plain text mode (no fonts, colours or pictures,
  typed or pasted). When empty it shows the word "Notes", as pale as the filter
  box's funnel (5.1).
- 190 pixels high at 100% scaling to start, with the strip of its notes at the
  top. The line between the tree and the notes sets the height, which is
  remembered (5.11): at least 60 pixels below the strip, and the tree keeps at
  least 100.
- Several notes: a strip of tabs numbers them, with "+" last, and the box shows
  one at a time.
  - A note can have a title, which its tab shows instead of the number. "Change
    note title" on the notes' right-click menu opens a box over the note's tab
    with its title, taking at most 20 characters so the tab stays short. Enter,
    or the focus moving elsewhere (a click on another tab), keeps what is
    typed; Esc keeps the old title; only blanks removes the title and brings
    the number back. Where the notes can only be read, the menu item is grayed
    out.
  - The file keeps a note's title as a first line `title: ` plus the title,
    before the note's text. A note whose own first line starts that way gets an
    empty title line, so its first line stays text.
  - A click on a tab shows its note; the wheel over the strip, and Ctrl+PgUp
    and Ctrl+PgDn in the notes, show the one before or after. "+", or the wheel
    or Ctrl+PgDn past the last, shows a new empty note; if the last note is
    already empty, that one, so no empty note is made or written.
  - A note left empty, with no title, is removed when another is shown, and the
    next ones move up; the only note stays. A note's text is saved when another
    is shown, and Undo starts fresh there. A note shown again has its caret and
    scroll position as before, while the window is open. The note shown is
    remembered (5.11). At most 1000 notes: "+" makes no more.
- Text can be dragged in from another program, out to one, and within the
  notes. Files and folders dragged in (from the list or Explorer) leave their
  full paths, one per line, where dropped; after text on a line they start a
  new line. Every drag is a copy, whatever key or button: text stays where it
  was and files are only read (a right-button drop opens no menu). Copied files
  pasted in leave their paths too. A path in the notes is just text, and
  dragged out it's text; dropped on the address bar it's ready to go to or run
  (5.3).
- Ctrl+Enter takes the caret's line (with lines selected, the first one) to the
  address bar and continues as if typed (5.3): a folder opens, a command runs,
  from the folder shown when the line was taken (if another tab came up while
  it asked, a command still runs there, and a shortcut to a folder opens in a
  background tab). A line of only blanks and quotes does nothing. The line is
  never left in the address bar, however it ends, because Enter there would run
  it without asking.
- Before such a line runs a command or opens a file, Qoqdir asks ("Run this
  line from the notes?", "Open this file from the notes?"), showing the whole
  line in rows of 80 characters (keeping an emoji's two halves together),
  because any program can write the notes file and text comes in by drag and
  paste. Run (or Open), the Enter button, goes ahead; Cancel or Esc says "Not
  run" ("Not opened"). A held key's repeat doesn't answer. A line over 500
  characters is not run ("Too long to run from the notes"), and neither is one
  with a character that doesn't show: a control character other than tab, one
  that reverses the text direction (U+202E makes `txt.exe` read `exe.txt`), a
  filler, joiner, variation selector or tag character ("A character in it does
  not show: not run from the notes"). Both rules apply even where the notes
  don't ask. Going to a folder asks nothing. "Don't ask again" stops the
  asking (`AskNotes=0`, 5.11; `AskNotes=1` brings it back).
- Codes. A line run from the notes, or typed or dropped in the address bar as a
  command, has these filled in from the list's selection (in its order, folders
  included), after its `%VARIABLES%` (5.3):
  - `%f`: each selected item's full path, running the line once for each;
  - `%F`: all their full paths in one run, each as its own word;
  - `%n`: each one's name, relative to the folder shown (where the line runs),
    once for each;
  - `%N`: all their names in one run, each as its own word;
  - `%b`: each name without its extension, once for each (`ffmpeg -i %n
    %b.mp4`); a name that is all extension (`.gitignore`) stays whole;
  - `%d`: the folder shown;
  - `%%`: a percent sign.

  A code followed by a letter or digit is not a code, so an unset Windows
  variable (`%NVM_HOME%`) stays as typed: `%b_small.mp4` has one, `%bsmall`
  has none. A name starting with `-` gets `.\` in front, so no program takes it
  for an option. With nothing selected, a line with a selection code runs
  nothing ("%f needs a selected item"); on This PC no code is filled in ("%d
  needs a folder: This PC is none").
  - The first word is the program, as typed: a code in it stops the line ("The
    program can't come from a code"). A word ends at a blank, or is what one
    pair of quotes holds. A value stays inside its code's word, which gets
    quotes if it contains a blank, with trailing backslashes doubled (`"%d"` in
    `E:\` is `"E:\\"`). `%F` and `%N` must be words by themselves ("%F stands
    alone, as a word of its own"). Quotes anywhere else, or after a backslash,
    are refused ("In a line with codes, quotes go round a whole word"). A value
    is not read again for codes. `%d\x` in `E:\` is `E:\x`. A line longer than
    Windows accepts runs nothing ("Too long for Windows: %F has too many
    items").
  - A shell runs its arguments as commands, so it only gets plain values: cmd,
    powershell, pwsh, wt and `.bat`, `.cmd`, `.ps1` files only when every value
    is letters, digits, blanks and `\ . _ - :`; bash, sh and wsl the same
    without `\` and blank. Otherwise nothing runs ("Not run: a shell gets only
    plain names from a code"), checked once the program is found, after any
    question. For a program that interprets its arguments its own way, the
    question is the check.
  - No value is passed with a character that Windows would hand an older
    program as a plain sign (in the system code page a full-width quote becomes
    a plain one: "An older program would get a character of ... as another"). A
    letter with no equivalent there passes, arriving as "?".
  - A line that runs more than 15 times asks first, typed lines too ("Run this
    line 16 times, once for each selected item?", showing the first run); a
    notes line that runs more than once asks that instead of its own question.
    A typed line that goes no further stays in the address bar, selected (5.3).
  - A word containing a value that names a whole drive, share or the home
    folder, as Windows reads it from where the value starts (`E:\`, `E:`,
    `E:/*`, `E:\x\..`, `--out=E:\`, `E:.`, `E:*.*`; `3:` is not a drive; also
    as an older program would get it, so `Ｅ` is E), asks "This line works on
    all of E:\. Run it?", typed lines too. This question and the one for more
    than 15 runs come even after "Don't ask again", and don't offer it; for a
    whole drive, Enter presses Cancel. A typed line that asks either question
    follows the question's rules too: over 500 characters it isn't run ("Too
    long to show in the question: not run"), nor with a character that doesn't
    show ("A character in it does not show: not run").
- The text is kept in `qoqdir-notes.txt` next to the exe, as UTF-8, with a page
  break (U+000C) between notes, so another editor shows them one after another.
  A page break typed into a note is saved as a blank. A byte order mark at the
  start is not part of the notes. A CR, an LF or both end a line, and CR CR LF
  is two line ends (as other editors show it; the box would drop it). Saved two
  seconds after the last change, and when the window closes or Windows shuts
  down. A file that can't be written any more is reopened once; a save that
  still fails says "Can't save the notes". Ctrl+S in the notes saves at once,
  says "Notes saved", and doesn't save tabs (5.7). A window closed while its
  notes can't be saved stays open once: "Can't save the notes: closing again
  loses what was typed in them".
- Shown read-only, never written: a notes file that isn't UTF-8 text or contains
  a NUL ("The notes' file is not UTF-8 text: here it can only be read"); one
  with characters the box would change (U+2028, U+2029 and a vertical tab into
  line ends; a bell, U+FFFD, U+FFF9 to U+FFFC, U+FFFE, U+FFFF, U+FDD0 into
  blanks), or with more than 1000 notes, the first 1000 shown ("The notes' file
  has characters the notes can't keep: here it can only be read"); one that
  opens but can't be read ("The notes' file can't be read: here they can't be
  changed"). Each message shows when the notes get the focus. The file isn't
  kept open then, so an editor can fix it; it's taken for writing as below.
- One window owns the notes for writing: the first one started, which keeps the
  file open so no other window writes over it (other programs can still read
  it). A later window shows them read-only: copy, drag out, Ctrl+Enter and
  switching notes work; typing, dropping and "+" don't. It re-reads the file
  each time it comes to the front, and once more 2.5 s later. When it gets the
  focus, or on Ctrl+S or "+": "These notes are another Qoqdir window's: here
  they can only be read". The first window releases them as it closes, before
  any copy it started is done; the next window takes them when it comes to the
  front (or 2.5 s later) or its notes get the focus: "The notes are this
  window's to write now". A window in a folder it can't write to shows them the
  same way if the file is there; without one it has no notes ("No notes here:
  this folder can't be written to").
- Ctrl+M hides and shows the notes ("Notes hidden; Ctrl+M shows them",
  "Showing the notes"), remembered (5.11). They hide with the tree when Ctrl+B
  hides it; Ctrl+M brings both back.
- In the notes, the keys and the right-click menu are a normal edit box's
  (Undo, Cut, Copy, Paste, Delete, Select All). The menu then has Run this line
  (Ctrl+Enter), grayed out while the note is empty; Sort A to Z and Sort Z to A,
  grayed out while it's empty or read-only; and Change note title. A sort takes
  the lines the selection touches, whole (not a line it only reaches the start
  of), or all of the note's lines, and orders them as Explorer orders file names
  (`item2` before `item10`, ignoring case); blank lines last either way; equal
  lines keep their order. It's one step that Ctrl+Z undoes, and the lines stay
  selected. Esc goes to the list, Tab moves on (5.9), Ctrl+PgUp/PgDn show the
  previous and next note, and the window's keys work here, except Ctrl+S.
- Dragging out of the notes, the menu and the question box are checked by hand
  (7.6): the self-test moves no mouse, opens no menu or box, and answers the
  question itself.

### 5.13 Picked items
- Files and folders from several folders can be picked, then moved or copied
  into one folder in one go: one trip to the target folder instead of one from
  each place.
- "Pick" on the right-click menu of files picks the selection. Picking moves
  and copies nothing: it remembers where each item is, by Windows' shell ID,
  each only once (the same path in another letter case is the same item).
- While items are picked, the status bar has its own part at the right end:
  "3 items picked" ("1 item picked"). With none picked there's no such part and
  the status bar is as before.
- "Move picked items here" and "Copy picked items here" on a folder's
  empty-space menu put them into that folder with Windows' copy engine: its
  progress, its questions about names already taken, and its undo. It runs on a
  worker, as Delete does, so the window keeps answering for a big folder (4.7),
  and an item on a server that stopped answering holds up only the worker. When
  done, what it put is no longer picked; if given up (Cancel or Skip), the items
  stay picked. One runs at a time, and a folder that's no longer shown when the
  menu closes (a load landed in the meantime) gets nothing. The menu has these,
  and "Clear picked items", only while something is picked; otherwise it's as
  before.
- Clicking "3 items picked" with either button opens a menu: "Move here" and
  "Copy here" (into the folder shown when it opens) and "Clear picked items".
- They last while the window is open: nothing is written to disk, and each
  window has its own. Picking asks no disk or server, since items are kept by
  their shell IDs (4.1).

## 6. Out of scope

Not to be built: tabs or sessions that come back by themselves (saved tabs are
shortcuts, 5.7), dark mode or themes, a copy engine or progress window of our
own, previews or thumbnails, search across subfolders (the empty-space menu
hands both to Explorer, 5.8), archive browsing, dual panes, plugins or
scripting, a bookmark manager, other languages, an installer, auto-update,
telemetry.

## 7. Tests

### 7.1 Unit tests (logic only, no window)
At least these, with concrete examples:
- Paths: parent (`C:\` to This PC, share roots, `\\?\` paths the plain way),
  joining, leaf names, cleaning typed input (quotes, blanks, `/`, `%VAR%`, `D:`,
  `D:work`, `C:..`, `..`, a trailing backslash, "This PC", `\\?\` in front, a
  name ending in a period there and after `\\.\`, `.` and `..` on a volume
  path), telling a path from a command, comparing paths ignoring case, the
  child of A that leads to B (with `\\?\` on either side). Names ending in a
  period or a blank are found anywhere in a path (`C:\data.\x`; `.` and `..`
  don't count), and so are device names (`C:\com1\y`, `aux.log`), but not in a
  share's server or share name, nor after `\\?\` (5.4).
- Command line: folders, `--tab=` and `-t=` (also a name starting with `-`),
  duplicates dropped (letter case, trailing backslash), `.`, "This PC" (blanks
  or quotes alone name nothing), `-h`, `-?`, `--selftest`; unknown options
  (`-t` without `=`) are errors. A new window's `--tab=` (5.8) gives its folder
  back whole, `D:\` included.
- A new window's place: one title bar down and right, the same size, or the
  work area's top left if it would go off it (past the right edge, the bottom
  or the top; on a monitor left of the main one with its taskbar at the top).
- Sorting: folders first, numbers by value, each column both ways, ties by
  name, Type by the type text shown.
- Filtering: substring, ignoring case, wildcards (`*.pdf` doesn't match
  `x.pdf.txt`; `a?c` needs one character, an emoji counting as one), empty,
  non-English letters (`資*`, `äbc*`), several patterns (`*.jpg; *.png`), and
  `*a*a*a*a*a*a*a*b` on 40 a's without slowing down.
- Listing a real folder: no `.` or `..`; a missing folder is an error; This PC
  lists a drive; a path that is a file says so.
- Shortcuts by extension (`.lnk`, `.url`, any case); extensions as Windows
  reads them (none if a blank or backslash follows the period).
- Drops: a plain drag that could move is passed on as a right-button drag;
  with Ctrl, Shift or Alt, copy-only, a right-drag, or the drop itself, as it
  is. A drop is refused on the files' own folder, on a folder being dragged and
  inside it (ignoring case, network paths too), but not on `sub2` for `sub`.
- The crash log: a library error that would throw (`std::map::at` with no such
  key) ends the program with exit code 3, also on another thread, the line
  naming the exception's type and message; a signed overflow ends it as
  0xC000001D, and reading past a vector's end with exit code 3 and the check.
- The parent process: a program started by this one names it (its exe, lower
  case).
- PowerShell's input line (`PS C:\> `) told apart from a script's question
  (`(default is "Y"): `), other text, and a line typed after it.
- Command codes (5.12): one run per item or one for all, names relative and
  never taken as an option, `%b` of a name that's all extension, `%%`, a code
  followed by a letter; a value with a blank in quotes, a backslash before a
  closing quote doubled, every word coming back whole (random folders and
  names too); nothing selected, This PC, `%F` inside a word, a code in the
  program's word, quotes not around a whole word, a line too long; which values
  are plain, which programs are shells; a word naming a whole drive, share or
  home folder from a value's start, also as an older program gets it (`Ｅ` is E
  under 1252); characters an older program gets as others (code pages 1252,
  932, 950); characters that don't show.
- Several notes (5.12): split at page breaks (none: one note; one at the end:
  an empty note after it) and joined back, a page break inside a note becoming a
  blank; a note's title as a first line `title: ` only for a note that has one,
  or whose own first line starts that way (an empty title), a line end in a
  title becoming a blank, and only that exact start read as a title.
- Sorting a note's lines (5.12): like file names (`file 9` before `file 10`),
  ignoring case, blank lines last both ways, equal lines in order, the lines a
  selection touches, whole, not one whose start it only reaches.
- Random inputs, thousands per run from a fixed seed, compared with Windows'
  own: the name sort with StrCmpLogicalW; filters with PathMatchSpecW where it
  reads a pattern the same way (it treats a `.` in `*.*`, a run of stars and a
  final `?` differently); `.` and `..` in a `\\?\` path with GetFullPathNameW on
  the plain path; `--tab=` folders and code values coming back whole through
  CommandLineToArgvW; two spellings being one name in lower case exactly when
  Windows' comparison says so (not past U+FFFF: U+10400 and U+10428 are two).

### 7.2 Self-test (`qoqdir-test --selftest`)
`qoqdir-test.exe` is the same compiled app as `qoqdir.exe` plus the self-test,
which users don't get. It runs the real app on a fresh test folder in `%TEMP%`
(for example `%TEMP%\qoqdir-selftest`) and drives it from inside the process,
through the app's own key handling and controls, never global input. It writes
one line per step (`ok` or `FAIL`, with timings) to a log next to that folder,
then the lines from its crash log (each 5 s hang, with where the window thread
was and the step it happened in; the folder goes at the end), and exits with
code 0 only if every step passed. It must:
- never take the focus (the window opens without activating), never beep,
  never show a window that waits for an answer, and never open an Explorer
  window (Windows' copy progress may flash up during copy steps);
- leave the real `qoqdir.ini` and Bookmarks alone (it uses a Bookmarks folder
  in the test folder);
- use the documentation address `192.0.2.1` for an unreachable network (nothing
  ever answers there), and start the steps that cancel such a load while it is
  still running. A step that must wait on such a server uses one that no
  earlier step has asked (`192.0.2.2` to `192.0.2.17`): for half a minute or so
  after Windows gives up on a server, it answers for that server at once;
- give each step a timeout and carry on after a failed step, but stop before a
  step if the list shows the folder the test folder is in: after a failed step
  a Backspace can go there, and the following steps would create, rename and
  paste among the user's own files. It also stops, and says so, before a step
  while someone at the PC has minimized its window: a minimized window shows no
  rows and gets no keys, so every following step would fail for that alone;
- share the clipboard with whatever else runs, so the user can keep copying
  and pasting: a step that copies does it again if its files aren't there, and
  a paste step first puts its file back if another program took the clipboard.
  A paste that brings in anything other than the test's own file fails, and
  nothing in the test folder is deleted: the next run first moves the whole
  folder aside (its name plus " kept"), and doesn't start until it can;
- time the window as the longest gap between two of its 16 ms ticks, minus the
  time the whole process waited for the CPU in that gap (a thread of its own
  that wakes every few ms measures that; on a quiet PC it's nothing). Things
  Windows can hold up, such as copying a program that a virus scanner reads,
  are done first on a separate thread before the timed step: a busy PC is not
  the window's fault;
- leave nothing behind except the test folder and log in `%TEMP%` (two small
  files and an empty folder in the Recycle Bin from the delete tests are fine).
  It may replace the clipboard.

The test folder starts with a few files (one with a Chinese name), a subfolder
`sub` and the test Bookmarks folder. Each scenario is an action and the
expected result:

1. Start: the test folder shows the expected item count, the status bar says
   "F1 shows the keys", and the Chinese name shows correctly. A start that takes
   6 s before its window appears leaves no line in the crash log (4.10).
2. Letters typed in the list go to the filter box and filter the list, and the
   status bar says so the first time; Esc clears the filter and goes back to
   the list.
3. Ctrl+C on a file puts exactly that file on the clipboard, readable by
   Explorer.
4. Filter "sub", then Enter: `sub` opens, unfiltered.
5. Ctrl+V in `sub` pastes the file with Windows' copy engine, and it shows up
   by itself. Ctrl+Shift+C copies the selected items' paths, quoted, one per
   line; with nothing selected, the folder's path.
6. Backspace goes up and selects `sub`, and says so the first time; Alt+Left
   goes back, Alt+Right forward. Home is the user folder until another is
   chosen; "Make this folder Home" on `sub` makes it Home and says so, also from
   a menu opened on `sub` and chosen after moving elsewhere; the Home button and
   Alt+Home open it; "Reset Home to user folder" undoes it. A Home that can't be
   read at start gives way to the user folder, and the status bar says why. The
   user's own folder is never listed.
7. Ctrl+Shift+N makes "New folder" with its name box open; a name and Enter
   rename it, and it's selected. Next to it, it makes "New folder (2)". Its
   reply arriving in a later visit to the folder opens no name box. The empty
   space's New > Folder, called the way the menu calls it, also makes "New
   folder" with its name box open.
8. F2 on `name.txt` selects only `name`; a new name keeps `.txt`. Rename on
   the item menu, with the focus moved off the selected file, renames the
   selected file, like F2. The same name, or an empty one, renames nothing.
9. Delete sends the file to the Recycle Bin (one more item there) and it leaves
   the list. One done after the tab moved on to `sub` leaves `sub` alone. Its
   reply in a later visit keeps that visit's selection; in its own visit, it
   selects the item that followed. Delete on a tree node returns at once; the
   folder goes to the Recycle Bin on a worker.
10. A file another program creates in the folder shows up by itself. Twenty
    change notices in one second read the folder a few times, at least once
    after the last one. A notice about an item whose read shows nothing new
    reads the folder again 2 s later, until a read shows the file made then;
    a notice about the parent folder, or one within 2 s of a read that showed
    a change, reads it once.
11. The folder shown is deleted by another program: the tab stays, empty, with
    "not available … (F5 tries again)"; once it's back, F5 shows it without the
    message. The same with the folder renamed.
12. Ctrl+T in `sub` opens a second tab on Home, not on `sub`; Ctrl+W goes back
    to one tab on `sub`. A second tab that went to `sub` and back, with `sub`
    selected, closed with Ctrl+W: the status bar names Ctrl+Shift+T, which
    brings the tab back second, with Forward to `sub` and `sub` selected; a
    second Ctrl+Shift+T opens none and says so.
13. A missing path typed with Enter: an error in the status bar, one beep, the
    tab stays where it was; F5's "Refreshed" doesn't beep. Enter on only blanks
    and quotes goes nowhere: the path comes back in the address bar and the list
    has the focus.
14. A typed folder path opens, also with `\\?\` in front, shown the plain way. A
    folder `data.` opens when typed with `\\?\` (not as `data`) and from the
    list next to a `data`, and also with `.` typed there and `data.` typed as a
    subfolder name. Next to `report`, a file `report.` is not deleted, renamed or
    cut (Delete leaves both), and the status bar says why; the same for `CON` and
    `com1` (Delete alone or with `report`, a new name, Ctrl+X, Enter all hand
    Windows nothing), named as device names. The shell refuses an item by its
    path for exactly the names Qoqdir treats as device names.
15. `\\192.0.2.1\share` typed with Enter returns within 100 ms; another folder
    opened right after cancels it and is shown.
16. `sub` typed opens it in this tab, `..` goes back up; no Explorer window. So
    does a shortcut to `sub`, by its path or by its name in its folder. The test
    folder's path without its drive (`\Users\...`) or without the backslash after
    the colon (`C:Users\...`) opens it, on its own drive.
17. A folder opened, gone back from, deleted, then Forward and Back onto it:
    its entry is dropped from history and the tab doesn't get stuck.
18. Enter on a shortcut to a folder opens it in this tab.
19. Ctrl+Enter on it opens a background tab there; the current tab stays. No
    Explorer window.
20. In a tab whose network folder is unavailable (set directly), Ctrl+V,
    Ctrl+Shift+N and a file dragged over the tab return within 100 ms. With the
    list on a network folder that stopped answering after it was read:
    Ctrl+Shift+N keeps the window answering (no tick waits half a second for
    1 s); Ctrl+V, Ctrl+C on a file, the empty-space menu, Alt+Enter, a drag out
    and the end of a rename each ask the server first and give up within 1.5 s,
    naming it; a file dragged over the list or a folder's row is refused within
    100 ms, and the row takes the drop once the server has answered for the
    folder shown and then for the row, in that drag only; a program's row asks
    for its own icon without holding the window.
    The reply, once Windows gives up, says why before any later step. A tab on a
    share that stopped answering refuses a drag over it within 100 ms while a
    worker asks the server, and takes the drop once it has answered, in that
    drag only. Yes to saving the tabs with one on a share that never answers
    comes back within 4 s, keeps the window open and names the share; Ctrl+S with
    such a tab writes nothing and says so within a few seconds; Yes at a close
    after that tab is closed saves the others at once.
21. Enter on a shortcut to a folder that doesn't exist: the status bar names
    it, the tab stays, no program window appears. Enter on two shortcuts to
    files that are gone, or on a file on a share of this PC's that doesn't
    exist, returns at once with the reason in the status bar. Enter on two
    shortcuts to folders created while they were missing (they say "file")
    opens them in background tabs, not in Explorer.
22. F5 held (20 repeats) while a folder loads starts one load; Backspace held
    goes up once while the folder above loads.
23. A change notice while a folder is being opened doesn't cancel the open; the
    new folder is shown.
24. A slow refresh shows "Loading…", which then goes away, and the earlier
    status message comes back; F5 still says "Refreshed".
25. A program's own icon arrives after its folder is shown. In a folder of 300
    shortcuts, own icons are read for a screenful of rows and a few more;
    scrolled to the end, the last rows get theirs, about two screenfuls in all.
    A `.cur` file's row shows its type's icon without the window asking Windows
    about the type.
26. Sorting by Type puts the column in order. Clicking a column header sorts
    sizes and dates largest and newest first, names and types A to Z; a second
    click reverses the order. On This PC, F2 on a drive opens no rename box, nor
    does the list's own rename; F2 and Rename there, and Rename on a drive or
    This PC in the tree, say they can't be renamed here.
27. The Bookmarks folder exists and is the tree's first root, "Bookmarks";
    empty, it keeps its arrow, and F5 lists a folder made in it.
28. Context menus can be built for This PC, a drive and a file. A shortcut's
    Open file location shows the target's folder in this tab with the target
    selected, from the list and from a bookmark. With This PC copied (an item
    with no file path), the empty space offers Paste. A tab made on a file
    (`qoqdir <file>`) shows its folder with the file selected, in one read,
    also when a failed move overtakes that read. A refresh that finds a file in
    its folder's place shows that file's folder with the file selected and no
    filter. Open on a program's menu starts it in its own folder, like Enter. A
    folder's menu has Open in new tab, which opens a background tab; a file's
    menu doesn't. The one item Create shortcut makes is selected once it shows
    up, but not if the selection changed in the meantime.
29. A file dropped (a drag simulated in the process) on a second tab is copied
    into its folder; while over it that tab shows as current, and afterwards
    the real one does again. With Ctrl held, a drop that could move copies at
    once without asking (the menu for a plain drop is checked by hand). A file
    dropped on `sub` in the list goes into it, and the row is highlighted while
    it's over it. A drag carrying `sub` is taken by another folder's row but not
    by `sub`'s own, a file's row or the test folder's tab; one that can only make
    shortcuts is let through, even over its file's folder. While a drop on `sub`
    would ask, the tip says "Copy or move to sub" with no icon; with Ctrl,
    Windows' own "Copy to sub"; after the drag leaves, nothing. Over the column
    header the drag goes to the test folder and no row is highlighted; a
    shortcut's row whose folder was deleted isn't highlighted.
30. Middle-click on a folder in the list opens a background tab there; the
    current tab stays. A click below the last row picks nothing; one on a file's
    icon or size picks that file. The header's "Name" starts at most 8 pixels
    (at 100%) right of the icons, and "Type" as close to its column's edge.
31. Middle-click on a tree node opens a background tab there; on a program's
    bookmark it starts nothing and opens no tab. Arrowing onto a bookmark that
    claims to be a folder but leads to a file, or onto the program's bookmark,
    starts nothing, and a drag held over that bookmark reads nothing there.
32. The tree lists the drives under This PC. A drive arriving or leaving
    (Windows' notice, sent by the test) re-reads This PC and leaves the rest as
    it was.
33. Expanding a tree folder lists exactly its subfolders, not the hidden ones.
34. With a subfolder `one` and a shortcut `sub.lnk` in Bookmarks, the tree
    rebuilt as at start: Bookmarks open, listing "one", then "sub".
35. Moving to the "sub" bookmark with the keyboard opens `sub`.
36. Creating `Bookmarks\two` shows "one", "two", "sub" by itself. Of a
    subfolder and a hidden one created in `Bookmarks\one` without any watch
    seeing it, Left and Right show the new one, not the hidden one. One created
    while `one` is read again, after that read listed it, shows once the read is
    in.
37. A 10,000-file folder loads within the target of 4.7.
38. Filtering while scrolled to the bottom shows the matches from the top.
39. Filtering and sorting 10,000 files are within the targets of 4.7, sorting
    also with all selected, which stay selected (each speed step allows twice
    its target). A folder's read comes back sorted and isn't sorted again,
    unless the sort changed in the meantime; then it shows in the new order.
40. Copying 10,000 selected files to the clipboard is within the target of 4.7,
    and the clipboard holds 10,000 files. With the clipboard held open by
    another thread, Ctrl+C says so, not "copied", and Ctrl+V, Ctrl+X and
    Ctrl+Shift+C each answer within 100 ms and say why; Ctrl+V pastes nothing.
41. With three tabs (test folder, `sub`, This PC), Ctrl+S leaves one shortcut
    per tab in `Bookmarks\Tabs`, in order: an old shortcut there is removed, a
    text file stays. After closing two tabs, Ctrl+O opens `sub` and This PC after
    the test folder and shows `sub`. A tab on a folder whose name is too long for
    a shortcut's file name: Ctrl+S says the tabs can't all be saved and leaves
    the files as they were. A tab on `R&D` shows the `&`, with its name starting
    where a plain one does, and it, `A&B&C` and `Q&A notes` are as wide as a
    plain tab. With a file where `Bookmarks\Tabs` would be, Yes to saving at a
    close keeps the window and says why; No lets it close, Cancel keeps it. A
    second save while one is writing waits for it and leaves only its own
    shortcuts, also behind another window's lock (simulated), but not one aimed
    at another Tabs folder; a held Ctrl+S saves once; Ctrl+O waits for a save; a
    save that can't delete a read-only old shortcut writes nothing; Yes at a
    close asks the Tabs folder's server too; the next save removes a "7
    left.lnk.new" that a cut-short save left. (While 300 shortcut saves send
    notices, Windows reports no other change, so the test then creates a file
    each second until the list notices one.)
42. With `sub` right of the current tab, Ctrl+Shift+PgDn twice moves the
    current tab to the end, still current; Ctrl+Shift+PgUp twice moves it back.
43. In the 10,000-file folder, a 5-row scroll asked for by the program (a tab's
    saved place) takes under 25 ms, not the glide's 50. Scrolled down: a file
    added while the window is minimized is listed, and after restoring, the list
    is scrolled where it was. Ctrl+Shift+3 shows the icons, drawn by Windows
    from its large icon list, the focused file still focused and the button
    showing a list; scrolled, a refresh keeps the place. The button goes to
    details, drawn by Qoqdir again, and back; Ctrl+Shift+6 shows details and the
    button a grid.
44. With three tabs, a press on the first tab that slips just into the next
    moves nothing; pressing `sub` makes it current at once, and dragging it to
    the end or start of the bar moves it there.
45. The wheel over the tabs, down (first in four small touchpad steps), shows
    the next tab each time and stops at the last; up goes back to the first. At
    the window's top edge above the first tab it switches too. With 30 tabs, a
    step onto a tab in view moves and rebuilds nothing, and a step past the
    bar's end scrolls only as far as that tab needs. After a double-click's
    time, a press on the current tab's × that comes up off it closes nothing;
    a click on it closes the tab, and a click at once on the next tab's ×
    there closes nothing; the status bar names Ctrl+Shift+T, which brings the
    tab back. Drawn while a drag is over another tab, the × is on the current
    tab only.
46. Ctrl+T from the first tab adds the new tab at the end. A worker reply
    number broadcast with a stray pointer, or with an object no worker handed
    over, does nothing; the window's own message numbers broadcast empty close,
    switch or move no tab and open no menu; replies that carry no object say
    nothing in the status bar. With one tab, a double-click on it opens none.
    Under Windows' title bar, a double-click or middle-click on the empty bar
    right of the tabs opens one on Home; a middle-click that closes the last tab,
    and a second one right after in the same place, open none. With the tabs in
    the title bar (Windows 11, 5.1): the client area starts at the window's top;
    the tab row is as tall as the caption buttons and ends, "+" included, where
    they start; right of the tabs the bar answers "not mine" and the window
    "title bar", a tab belongs to the bar, and the row's top edge resizes the
    window; a double-click there maximizes and opens no tab, a middle-click
    opens a tab on Home. In Windows' own picture of the window, the current tab
    has the toolbar's gray and the bar and "+" the bar's gray. Maximized, the
    window answers for the caption buttons, which Windows no longer finds under
    the mouse: minimize, maximize and close at their middles, close also at the
    top edge and the corner, title bar just left of them; restored, Windows
    answers again.
47. In the tree (a drag simulated in the process): This PC refuses a file, and
    the reason in the status bar stays after the drag leaves, and goes when it
    moves on to a folder that accepts it or to the list; a closed folder in
    Bookmarks is highlighted, opens after being held over for a moment, and a
    drop copies the file into it.
48. A drop on the bookmark to `sub` copies the file into `sub`. A drag of the
    file in `two` is refused on `two`, and one of `sub` on its bookmark, saying
    why.
49. Only the current tab's name starts with a bullet. A lone tab is 150 wide (at
    100%); with more than fit at that width, all share one narrower width that
    ends at the bar's end; below 80, all are 80 and the bar shows its arrows.
    With three tabs, the current one has the toolbar's gray low inside it and its
    outline color at its top, the next one the bar's gray (5.2).
50. A tab the control selects by itself (as assistive tools do) switches to its
    folder, like a click.
51. Windows' message for a monitor with different scaling (4/3, with the new
    place) rescales the font, the columns, the tabs, the notes' strip (as tall as
    the tab row, with the notes right below it) and the picked items' part of the
    status bar; the message for the old scaling restores them.
52. A file created in the 10,000-file folder while it's still being read, coming
    from This PC so no watch covers it yet, shows up by itself; a read of the
    folder shown that started before the folder's last change (simulated) is
    followed by another.
53. A word an input method types at once goes into the filter box whole. A
    folder that fails to open leaves the shown folder's filter, also one that
    fails after taking over from another one still loading.
54. With a broken `rundll32.exe` in the folder, typing `rundll32` runs Windows'
    own: no `Can't find`. A typed command is looked up and started on a worker:
    with the PATH's first folder on a server that never answers, the key press
    returns within 100 ms, and its `Can't find` comes later and leaves the focus
    where it went. A name ending like a program name and starting with `www.` is
    a web address, with `http://` added; without the `www.` it's not a program.
    A name with a blank after its period is not a document's.
55. A tree folder with 10,000 subfolders shows them all, and the window never
    waits half a second; nor does a tree read that takes 1.5 s (simulated).
56. A high-contrast theme's colours (applied directly, the user's theme
    untouched) replace the white and gray in the window, list and tree, and the
    white comes back afterwards.
57. With `Bookmarks\one` open in the tree (showing `deep`): after `one\new` is
    created, F5 leaves Bookmarks as it was, shows "deep", "new" under `one` and
    says "Refreshed". Opening the empty `new` removes its arrow; after
    `new\inside` is created, the Refresh button shows it under `new`.
58. Ctrl+Backspace in the address bar deletes the last word (5.3); Esc puts the
    path back and returns to the list.
59. The splitter dragged 1000 pixels past the window's right edge makes the
    tree as wide as the layout allows, never past the edge; dragged back, the
    old width. Ctrl+B in the tree hides it: the list is full width and focused,
    and Tab and Shift+Tab go between it and the filter box; pressed again, the
    tree is as wide as before.
    The notes (5.12): under the tree, 190 pixels high at 100% with their strip,
    empty at start. The line above them dragged to the window's top leaves the
    tree its minimum height; dragged back, theirs. They have the tree's colour,
    a pale one-pixel line in each gap, and a slow drag redraws both the old and
    the new line. Typed text is in their file, UTF-8, two seconds after the last
    key, not before. Esc goes to the list; Tab goes from the tree to the notes
    and on. A file dragged onto them (also with Shift) leaves its path as a line
    and is answered with a copy; text is copied the same way; a right-button
    drop leaves the path with no menu; a name ending in a period keeps it. What
    was dropped is saved, and another program can read the file but not write
    it. Ctrl+M in the notes hides them (the tree takes their place, the list
    gets the focus); with the tree hidden too, Ctrl+M brings both back. Ctrl+S
    saves at once, says so and creates no `Bookmarks\Tabs`. Two lines dropped on
    the address bar leave the first there, focused, answered with a copy. Empty,
    the notes show their pale name; with a space in them, they don't. Ctrl+Enter
    on the second of three lines, `sub`'s path, opens `sub`; on a tab and
    quotes, nothing. The test's file pasted in leaves its path as a line, after
    text on a line of its own. WM_ENDSESSION saves the notes before it returns.
    Sort A to Z with nothing selected sorts all lines, numbers first and the
    blank one last, selects them, and one Undo takes it back; Sort Z to A with a
    selection across two lines sorts only those. After typing, "+" shows a new
    empty note with nothing to undo; the strip reads 1, 2, + and the file holds
    the first note and a page break right away. The current note's tab is white
    down to the strip's bottom, the other gray. The wheel over the strip and
    Ctrl+PgUp/PgDn show the note before and after, each with its text;
    Ctrl+PgDn past the last shows a new one, and on that empty one makes none
    and writes nothing. A note left empty is removed when another is shown, and
    the next moves up. Change note title (sent the way the menu sends it) opens
    a box over the note's tab with the focus, the title, and room for 20
    characters; Enter keeps "Shopping & more", which the tab shows instead of its
    number, the note's text unchanged and the file starting `title: Shopping &
    more`; Esc keeps the old title. A click on another tab while the box is open
    keeps the typed title, and that note, emptied, stays; only blanks brings the
    number back, and a note's own first line `title: tea` stays text. A note
    shown again has its caret and first visible line as before. Ctrl+Enter on a
    line of a second note goes there too.
    Picked items (5.13): files picked by Pick, one of them twice, make two, "2
    items picked" at the right end of the status bar, the files where they were.
    A Move or Copy that Windows' copy engine gave up (its worker's reply,
    simulated) leaves them picked. Copy picked items here copies both, from two
    folders, into the folder shown, on a worker; then none are picked and the
    part goes away. Their menu's Copy here, opened on a folder no longer shown,
    copies nothing there. Move picked items here moves them. Through Windows'
    accessibility interface the notes' tabs read "1", "+" and the status bar "2
    items picked".
60. With `Bookmarks\one` shown in the list and open in the tree, `one\later`
    created by another program shows up under `one` by itself.
61. A shortcut to `sub` created in `one` the same way shows up too, after the
    subfolders, with its own icon and no arrow.
62. With the list elsewhere, `later` deleted and `one` re-read (as after a node
    menu's command): the tree shows `deep`, `new`, `sub`.
63. With a `subst` letter for `pack` and a shortcut made through it to
    `pack\target`: with the letter gone, the shortcut still opens `pack\target`.
64. "Bookmark this folder" on the test folder's tab writes
    `Bookmarks\<name>.lnk`, shown in the tree. A shortcut another program
    creates in Bookmarks while another folder is shown appears in the tree and
    goes when deleted. Two folders named `logs`, the first on a server that
    never answers, the second bookmarked a second later while the first still
    waits: each gets its own shortcut (`logs (2).lnk`); a bookmark that can't be
    written leaves no file and says so. A drag held over This PC in the tree is
    refused: only a folder takes a drop. A bookmark to a folder on a server
    that is off stands for that folder, and a drag over it is refused within
    100 ms.
65. The seven toolbar buttons and the filter box have the tooltips and
    accessible names of 5.1. The buttons and "+" are flat: their corners show
    the gray behind them. The "…" menu has its 11 lines in four groups, each
    with its key (Reopen closed tab, Ctrl+Shift+T), a check by Folder tree
    while the tree is shown and none by Hidden files; its Hidden files shows
    them as Ctrl+H does and then has a check, and a second time hides them.
    Told by a draw notification that the mouse is over Back, the window draws
    it 239, 242, 245 in a frame of 209, 217, 224, and
    pressed all 209, 217, 224; with neither, Back draws itself. The empty filter
    box shows its funnel and no word; with text, no funnel. The list has a line
    under each row except the selected one, none below the last, and the same
    line under its column header, which is GitHub's gray with no white left
    (5.2), drawn into a bitmap the way Windows prints them; a name's darkest
    pixel is near black, and none of a date's is darker than its gray. With
    focus frames hidden, the focused row keeps its line. Its rows are 5 pixels (at
    100%) taller than Windows makes them, and the tree's nodes too (rounded down
    to an even height). Its rows drawn by Qoqdir and by Windows (a switch makes
    Windows draw them, given its icons and so its own row height) are identical
    pixel for pixel: plain, selected, list unfocused, hovered, hovered and
    selected, framed, highlighted by a drag, and cut with "…" in columns 40 to 85
    pixels wide; the same in a second list at 100% scaling (a window that isn't
    DPI aware).
66. Shown by a tab switch, This PC gets its own change watch and the folder
    shown before loses its: This PC loads once, and a file created in that
    folder reloads nothing. A drive arriving while This PC is read gets it read
    again; a switch that another move overtakes still moves the watch; going up
    keeps a refresh the old watch asked for.
    A switch that a failed move overtakes still shows its tab's folder, with the
    error, from its own read: at once if that read is back, otherwise the tab
    waits, and a refresh in the meantime reads nothing. A message shown in the
    meantime stays and the address bar is left alone; Enter there on a
    subfolder's name opens it once the folder is read (but not after Esc, nor
    once the focus moved to the notes); Ctrl+` then opens the terminal in that
    folder; a read that comes back with an error shows the tab unavailable at
    once (a chosen Home's at start too); a move that lands after the switch's
    read continues from that folder; a change that read already saw is not read
    again in the move's folder; a hint about the move waits for it when that
    read fails first. A tab made on a file whose read a move overtook goes where
    the move goes.
    A refresh that a failed move replaced is asked for again, keeping a newer
    request to select an item; one that a move replaced, or that a rename asks
    for while a move loads, isn't read again where the move lands. A rename box
    opened while a move is out is gone when it lands, and its typed name isn't
    given to the file; the same with the saved tabs coming in after Ctrl+O, a
    typed path that fails and brings its filter back, and New folder's reply
    clearing the filter (its new folder then gets the box); with no filter to
    bring back, a failed typed path leaves the box. A rename that waits for a
    read opens no box once the address bar has the focus, or once the user has
    opened one.
    Enter on 400 folders opens 400 background tabs within a second; a folder
    chosen with 16 files opens in a background tab when another tab came up
    while "Open 16 files?" was asking. A notice from the old watch reads
    nothing; one from the new watch reads the folder. A move to the folder shown
    keeps what's typed in the address bar in the meantime; a Back to it still
    updates Back and Forward. A This PC tab left while its list is emptied keeps
    its selection.
67. Open in new window would start this exe on the folder, one title bar down
    and right, the same size, not maximized; Ctrl+` would start Windows Terminal
    (or cmd) in the folder shown, and on This PC in the home folder (checked
    without starting them; the key itself by hand). Windows really starts a
    copy of this exe under another name, which shows no window and reports how
    it was started: Enter on it runs it in its own folder, and Enter on its
    bookmark in the tree starts it; Ctrl+`'s call passes on its arguments and
    folder. Two shortcuts to it in `sub`, one with arguments (a %VAR% among
    them), a hotkey and Run minimized, one with a Start in of `%SystemRoot%`
    and an odd window state, start from Qoqdir with the folder, command line,
    window state, hotkey, monitor, error mode, environment and shortcut Windows
    gives them. With the shortcut or the program marked as downloaded, or the
    shortcut set to run as administrator, Qoqdir leaves it to Windows.
    Its name typed in quotes, or with a space or period after it, starts nothing
    from the folder shown; a two-word shortcut to it, typed with a space after,
    in quotes with blanks around, named `v1.2 probe.lnk` (also next to a folder
    `v1.2`), or as a `file:///` address with the blank, starts it. Such a
    folder, or a shortcut to it, is not handed to Windows by name, alone, with
    arguments, or as the program of a line with codes.
    Ctrl+Enter on a notes line that names the shortcut asks first: with No,
    nothing runs, the status bar says so, and a rename box opened in the
    meantime closes without its new name; with Yes it runs. A line over 500
    characters, or with U+202E, isn't run; a path that can't be read leaves no
    line in the address bar; a held Ctrl+Enter's repeat goes nowhere. A line
    that is the program's path asks before it's opened; Yes with "Don't ask
    again" opens it and the next line runs without asking, but not one with a
    character that doesn't show.
    With the test folder on the PATH: the copy's name followed by a word holding
    a folder runs the copy with that word, not a copy in a folder named after
    the line's first words; a word with a lone surrogate goes as typed; a PATH
    program that doesn't start opens no shortcut the whole line names; on This
    PC it runs in the home folder. When another tab comes up while a notes line
    asks, the line continues from where it was taken: the copy runs in the test
    folder, and a shortcut to a folder opens in a background tab.
    Codes, with 16 files created (a blank, a `-` and an `&` in their names): a
    notes line with `%f` and two selected runs the copy once with each path,
    after one question that says 2 times; typed, `%N --x` runs it once with both
    names in the folder shown, asking nothing; one that would run 16 times asks,
    typed too, and with No runs nothing and stays in the address bar, selected;
    typed with U+202E it isn't run, and the status bar doesn't mention the
    notes; with nothing selected, `%b` runs nothing and says why; cmd isn't
    given the name with the `&`. Run this line on the notes' menu goes to the
    folder on the caret's line.
    A copy that faults inside a DLL, in its window procedure, logs exception
    0xC0000005 outside the exe. A DLL loaded by name is never taken from next to
    the exe. Open in Explorer and Search in Explorer are checked by hand.
68. After a round that fills the caches, 25 rounds of opening `sub`, going back,
    and opening and closing a tab on `made` leave the process's handles within
    15, and its GDI and USER objects within 4, of where they started.
69. Notes in a window that doesn't own them for writing (another window's hold
    simulated by a handle the test keeps): Ctrl+S says why, and so does "+",
    which makes no new note after one with text; showing another note leaves the
    re-read two and a half seconds after the window came to the front, which
    shows a change written then. Saved as UTF-16 there and released, they're not
    taken for writing when focused: the status bar says why and the file stays;
    the same with UTF-8 text holding characters the box would change (U+2028, a
    bell), the file unchanged after an edit, a save and the focus leaving and
    coming back. Saved as UTF-8 again, the focus takes them over and says so. A
    byte order mark is not part of them; CR CR LF, CR and LF are each a line
    end. A file of three notes shows three; re-read with two while the third is
    shown, it shows the second. With 1000 notes, "+" makes no 1001st; a file of
    1001 is read-only, its first 1000 shown; reading 1000 and "+" hold the
    window well under 2 s. Locked so it can't be read, the file isn't taken for
    writing, saying why. Swapped for one that can't be written, a save reopens
    it and writes; held elsewhere too, so it can't be opened, a close leaves the
    window open and says the notes can't be saved, and a rename box open then
    closes without its name.
70. A day's work, checked on disk: a file of 70,000 bytes and one named in
    other scripts (with an emoji), each with its own time. Ctrl+C and Ctrl+V in a
    second tab copies both with bytes and times, leaving the originals; Ctrl+X
    on the big copy and Ctrl+V in a third tab moves it with its bytes and time; a
    new name in other scripts with F2 and Enter renames it on disk, selected;
    Delete puts it in the Recycle Bin, whose record has its path, the delete's
    time and its size. Pastes are guarded as in 7.2's rules above. Picked items
    moved or copied keep their bytes and times too.
71. A drive letter for a test folder, made the way subst makes one, shown in a
    tab: a typed line whose `%d` works on all of that drive asks, even after
    "Don't ask again", and with No runs nothing; removed, with the notice subst
    /d sends, the tab stays on it, unavailable, and the folder keeps its file.
72. A folder whose name ends in a blank opens from the list as itself; Delete
    on a file whose name ends in one leaves it and says why (5.4). Typing `nul`
    starts nothing: the status bar says it can't be found.
73. A junction back to its own folder (as mklink /J makes) opens three levels
    deep as itself, and Enter there goes one deeper; one that leads to itself
    leaves the tab where it was, with the error and a beep; the window waits no
    longer than 100 ms. A path over 260 characters, typed or reached with Enter,
    opens where Windows lets this program use long paths, and elsewhere leaves
    the tab, naming the folder, with a beep (3, 4.3).
74. A program another program holds with no sharing, and a file under a
    byte-range lock, are listed with their sizes, the program's own icon read
    finishes, and F5 reads them again; the window waits no longer than 100 ms.
75. A file another thread writes every 10 ms for 3 s while its folder is shown
    gets the folder read 3 times or more in that time, at most once per 400 ms
    of writing (12 on a quiet PC); the selection stays, the window waits no
    longer than 100 ms, and the size shown at the end is the one on disk.
76. 100,000 files fed into a tab on an empty folder, the way a read hands them
    over, are taken in within 0.2 s; a filter finds every match and a sort with
    all selected keeps them selected, each within 1 s. The folder's own
    creation notice is let through first.
77. A status text of 70,000 characters reads back whole.
78. Last, a window thread stuck for 7 s leaves a line in the crash log naming
    where it is, with a frame in the exe; on an ARM64 PC, with Windows' own code
    only.

### 7.3 Command-line checks
Run on a copy of the exe in a temp folder. A copy that doesn't close when asked
is ended and fails, as does one that exits with a code other than 0 or logs a
crash or hang (in the checks' own temp folder, never the user's crash log):
- `--tab=C:\Users\Public -t="c:\users\public"` opens one window, "Public", with
  one tab. Started without focus (`SW_SHOWNOACTIVATE`, as the checks start
  every window), it doesn't take any. After closing, `qoqdir.ini` holds no
  tabs or paths, and `Bookmarks` exists next to the exe.
- No arguments: the home folder. A file opens its folder: `"%WINDIR%\win.ini"`
  gives "Windows".
- Output to a pipe: `--help` writes the help (version first, no line over 72
  columns), exit code 0; `-x` writes the error then the help, exit code 1. With
  no terminal (as from a shortcut), `-x` shows both in a box titled with the
  version, exit code 1. F1 (a key posted to the list) shows the keys help,
  pointing to `qoqdir --help`. Printing in a terminal is checked by hand.
- The window shows within 2 s of starting, twice 4.7's 1 s (not on the copy's
  first start, which a virus scanner reads first).
- A damaged `qoqdir.ini` (a position far off any screen, a column width below
  zero or of zero) gives the defaults for those; a width far wider than any
  screen, at a position only that width reaches a screen from, still opens on a
  monitor.
- Started with a position and size (as Open in new window starts one), it
  opens there, not at the saved place. Started without focus over
  `Maximized=1`, it keeps that when it closes.
- Closed with the tree shown, it saves `TreeShown=1`; with `TreeShown=0` it
  starts without the tree and saves that again. With three notes and
  `NotesPage=2` it starts on the second note and keeps `NotesPage=2`. It saves
  `AskNotes=1` at first and keeps `AskNotes=0`, and writes neither over one
  written while it was open. With `IconView=1` the list starts with icons, and
  keeps `IconView=1` and the column widths it was given.
- Every setting comes back: in four states (details or icons, the tree and the
  notes shown or hidden, `Maximized=1`, the second of two notes, hidden files
  shown, a Home chosen in a UTF-16 file, each sort column) the window starts as
  the file says (position, tree, notes, view, rows, sort arrow, column widths)
  and saves every value again on close, give or take a pixel of rounding.
- With no `qoqdir.ini` or an empty one, and no notes file or an empty one, it
  starts with the defaults: details, the tree, the notes empty and writable,
  with their strip. An empty folder shows "0 items", `"This PC"` shows This PC.
  With Home on a server that never answers, it shows at once and answers, with
  no count yet, then shows the user folder instead and says why.
- The first window owns the notes for writing (5.12), a second shows them
  read-only, from their file. Brought to the front (by the message a window
  then gets: nothing takes the focus) before the first saved a change, the
  second shows it once saved and doesn't become the active window because of
  it. When the first closes as the second comes to the front, the second takes
  the notes over without coming to the front again. Notes saved as UTF-16 are
  only shown, and the file is unchanged after an edit by message and the close.
  A change made just before closing is saved at once as it closes.
- A command typed just before the window closes (posted once the list shows
  the folder) is still looked up: along a PATH whose first folder is on a
  server that never answers (one of `192.0.2.100` to `.254`, chosen at random,
  none that the self-test uses), the window goes at once and the process stays
  until the lookup is done, then exits with 0 (4.9).
- From a folder it can't write to (like Program Files), it runs, closes with no
  error box and exit code 0, and writes nothing there.

### 7.4 Watching for popups
While the self-test runs, a script lists every new visible window from any
program, not just Qoqdir, so a Windows error window caused by the app gets
noticed. Only the test's own main window (and Windows' copy progress from the
test's process) is expected. The script only reports: it never closes or
touches another program's window, because other programs keep running and
showing windows during the test. A dialog of the test's own is named when it
appears, and a run still going after 30 minutes (a step waiting on such a box
never ends) is ended and fails, so the report still comes.

### 7.5 Deeper checks
On every push, GitHub builds Qoqdir and runs 7.1 to 7.4 on its newest Windows,
on Windows Server 2022 (Windows 10's line) and on Windows 11 on ARM (the x64
exe), with the GCC that builds the releases and with MSYS2's current GCC
(`docs/BUILDING.md`, section 6).

By hand, after a big change and before a release (`docs/BUILDING.md`, section
3):
- Coverage: a gcov build runs the unit tests, the command-line checks and the
  self-test; lines that never ran are read for a rule a test could check.
  2026-12-11: 91% of the shipped code ran; the rest was menus, dialogs, the
  mouse, other programs' windows (7.2 may not show them), the crash handlers and
  COM methods Windows requires.
- AddressSanitizer and UBSan: the unit tests, the command-line checks and the
  self-test built by clang with them. 2026-12-11: nothing found. Checks that
  fail there by design: the unit test that reads past a vector's end (twice),
  the sorts of 10,000 and 100,000 files (too slow there), the fault inside a
  DLL (caught before the crash log sees it), and the command-line check with a
  server that never answers first on the PATH (the sanitizer's runtime ends it
  with 0xC00000BE).
- Warnings: 24 more of GCC's warnings and its static analyzer (-fanalyzer),
  2026-12-11: no bug; the 18 that gave no warning are on (CMakeLists.txt), and
  the analyzer's 14 findings were all library code it misreads.
- Repeated runs: every check 20 times in a row, the last five with half the
  cores kept busy. 2026-12-03: all 20 passed.
- Leak run: the self-test with `QOQDIR_SOAK_MINUTES=60` adds an hour of
  scenario 68's rounds (with the filter typed and cleared, every tenth round
  through System32), logging what the process holds each minute. From the fifth
  minute on, handles may grow by at most 50, GDI and USER objects by 20,
  private memory by 16 MB. 2026-12-03: handles and objects level; private
  memory 14 to 21 MB, all of it Windows' own work for System32, Qoqdir's heap
  level.
- Release: the zip is the one the release workflow builds on GitHub from the
  version's tag (`scripts\release.ps1`) and attests; its SHA-256 goes in the
  release notes and a file next to it; Defender finds nothing in it.
- Breaking things on purpose: each rule of section 4, and what keeps data safe
  in 5.8, 5.12 and 5.13, broken in a copy by one small change (a worker's job
  moved to the window thread, a check or wait left out, a limit raised), with
  every check run on each. 2026-12-04: 99 of 120 caught; 18 of the rest then got
  checks of their own, each seen failing. Left: a speed step allows twice its
  target (a read slowed from 0.1 to 1.6 s passes); the tree's inserts done all
  at once (90 ms here, with no antivirus hooking them); picked items' Move or
  Copy on the window thread (its check would need Windows' box). Breaks that
  would open a menu or box on the desktop are in 7.6.
- Daily use and hostile cases (7.2, 70 to 76): each step seen failing when what
  it guards is broken (2026-12-05: 25 of 26 by their own step). Real writes come
  as a few notices a second, so the simulated burst (10) is what catches a read
  at every notice.

### 7.6 By hand, before a release
What no test can do, because it needs the screen, the keyboard and people.
Write down what goes wrong, with the step:
1. People: three Explorer users, one at a time, without help, each doing five
   tasks in a demo folder: open a folder by typing its path; find a file among
   hundreds by typing part of its name; copy two files into another tab's
   folder; bookmark a folder and open it from the tree; save the tabs, close,
   start and open them again. A task two of the three get wrong is a finding.
2. Narrator (Ctrl+Win+Enter): Tab and Shift+Tab go through the address bar,
   the filter box, the tree, the notes and the list, each saying what it is;
   the buttons and the filter box are read with their keys ("Back
   (Alt+Left)"); in the list, the focused item's name.
3. High contrast (Left Alt+Left Shift+Print Screen), turned on while Qoqdir
   runs: its colours replace the gray at once, and the selected row, the focus,
   the toolbar icons, the tab bars and their current tabs, and the lines all
   show. On Windows 11 the tabs leave the title bar, and come back when it's
   turned off.
4. 200% scaling set while it runs, then 100%: fonts, icons, rows and columns
   follow, nothing cut off or blurred.
5. Two monitors at 100% and 150%: dragged across and back, the window redraws
   sharp at each scale. Closed on the second and started again, it opens there;
   with that monitor gone, on one that is there.
6. Picked items (5.13): two files picked in two folders show "2 items picked";
   a click on it gives Move here, Copy here and Clear picked items, and Move here
   puts both into the folder shown and the part goes away. The folder's
   empty-space menu has Move, Copy and Clear picked items only while some are
   picked.
7. Focus coming back: with the focus in the filter box, click another window,
   then Qoqdir's; the focus is in the filter box again (4.6).
8. 10,000 files: with all selected, the right-click menu, a drag and Delete
   each come within a few seconds (4.7). Shift+Delete on a few asks with
   Windows' box first (4.8).
9. Undo: a file renamed, copied and deleted in Qoqdir; Ctrl+Z in Explorer
   undoes each, the last first (5.8).
10. A file dragged onto the notes with the right button leaves its path and
    opens no menu (5.12).
11. A file another program holds (a document open in Word): Delete and a new
    name bring Windows' "File In Use"; Cancel leaves it, and Qoqdir answers the
    whole time (4.1, 4.8).
12. A file no program is set up for (`README`): Enter brings Windows' "How do
    you want to open this?"; Qoqdir answers while it's up (4.1).
13. A deleted junction (`mklink /J`) goes to the Recycle Bin alone: its target
    keeps all its files (4.8).
14. The selection box (5.4): pressed below the last row, or on a row's date,
    type or size, and dragged, Windows' box picks what it touches, starting
    where pressed; Ctrl adds. A click on a date, type or size picks that row,
    Ctrl and Shift working as on a name; a drag from a name drags the file.
15. Home (5.1): its menu has "Make this folder Home", grayed out on This PC,
    and "Reset Home to user folder", grayed out until another is chosen. A
    folder with a Chinese name made Home opens at the next start, and
    `qoqdir.ini`, now UTF-16, keeps its other values; with that folder renamed,
    the next start opens the user folder and says why.
16. The notes' menu (5.12): Run this line, grayed out only on an empty note,
    does what Ctrl+Enter does. Sort A to Z and Sort Z to A are grayed out on an
    empty note and in a second window; on a few lines picked with the mouse,
    each sorts them and Ctrl+Z undoes it. Change note title opens the box over
    the tab, and typing a title there and pressing Enter shows it on the tab.
17. The tabs in the title bar (Windows 11, 5.1): a drag on the row's empty part
    moves the window, a double-click maximizes and restores it, a right-click
    gives the window menu, the top edge and corners resize it. The caption
    buttons light up, maximize shows the snap layouts, and each one works.
    Maximized, the tabs are whole at the top of the screen and a hidden taskbar
    still comes up. On a monitor with other scaling the row is as tall as its
    caption buttons.

## 8. Build order

Build and test in this order, each step passing its tests before the next:

1. Skeleton: the exe with its manifest, an empty main window, layout, DPI
   handling, loading and saving settings, command line and help. Unit tests for
   paths and the command line.
2. Reading folders and the list: background loading where the newest request
   wins, columns, icons, sorting, filtering, status bar. Unit tests for sorting
   and filtering.
3. Navigation: address bar, Back/Forward/Up, history, the "not available"
   state, keys, and the in-process self-test.
4. Shell: context menus, clipboard, paste, delete, rename, new folder,
   Properties, drag and drop, opening files and shortcuts.
5. Live updates: change notifications, drive changes, combined refreshes.
6. The tree, then tabs (with drops onto tabs and middle-click), then
   Bookmarks.
7. Speed: the 10,000-file scenarios; fix anything over target.
8. Finish: all self-test scenarios, the command-line checks, the popup watch,
   and a README (build steps, command line, keys, Bookmarks, which files it
   writes).

Done means every unit test and self-test step passes, the command-line checks
pass, the exe checks pass (one file under 1 MB, importing no DLL that a file
next to it could replace), no unexpected window appears during the self-test,
and the code is small and readable.
