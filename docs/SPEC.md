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
Qoqdir was first built twice, in C++ and in Rust, with the same features and tests,
and both were kept level until 1 December 2026; since then only the C++ version is
kept (the Rust one was taken out of the git history too). The Rust build turned one
real bug into a clean stop where C++ misused memory, so the C++ build must stop
loudly on such mistakes: GCC's library checks (`_GLIBCXX_ASSERTIONS`) and its
signed overflow trap stay on.

## 4. Behavior rules

These describe what the user sees. Each must hold in every situation.

### 4.1 Never freeze
- The window answers while any folder is read, however slow: a sleeping USB disk,
  a slow NAS, a share that never answers (Windows can take 20 to 60 s to give
  up). A key or click reacts at once (well under 100 ms), Enter on such a path
  too.
- So wherever a path is touched: opening a folder, the address bar (a typed
  command's program looked up on the PATH), the tree, a shortcut to a network
  folder, icons on a slow disk, refreshes, a new folder (made on a worker). Files
  dragged over a tab or the list whose folder is not on this PC's own drives are
  let in only once a worker found its server answering, asked the first time
  the drag comes over it; until then, and for one that never answers, the drop
  is refused. The folder's drop target, which must answer a drag at once, is
  asked for on the window thread.
- Paste, Copy, Cut, the menus, Properties, a drag out and the end of a rename ask
  the shell about the folder on the window thread: in a folder not on this PC's
  drives its server is asked first, on a worker, 1 s at most; a late one is
  named ("Can't reach \\server\share") and the command not done.
- Yes to "Save these tabs?" (5.7) asks each network tab's server and the Tabs
  folder's first, on workers, 3 s at most (Windows calls a window not responding
  after 5): one silent by then keeps the window and is named. Ctrl+S asks the
  same before writing, so the close, which waits for a Ctrl+S save still going
  (3 s at most), never waits on a server.
- A file in a network folder is opened only once a worker found it there.
- A load over about a quarter second shows "Loading…" until it arrives or is
  replaced; then what was said before comes back ("Refreshed" after F5), unless
  the tab moved.
- File types' names and icons are asked of the shell on the loader thread too: a
  type's icon handler (another program's DLL) can hang, and then it hangs the
  load, not the window (Explorer hangs). Drawing a row asks Windows nothing.
- Known limit: after a load, the folder's time is read and its watch set up on
  the window thread, and opening a shortcut reads the .lnk there; a server that
  stops answering just then holds the window for Windows' timeout (about 20 s),
  as does one that stops between a worker's answer and a drop or save. One off
  from the start never does: the load fails on the loader thread. The notes'
  file (5.12), next to the exe, is read on the window thread when a reading
  window comes to the front, and written there at each save.

### 4.2 The newest request wins
- A new navigation (another folder, Back, another tab) replaces any load still
  running; the old result is ignored when it comes. The one exception: a tab
  switch's own read when a move takes over from it (below).
- A tab's folder, history and title change only once its new folder has loaded;
  a failed or slow load never leaves a tab half updated. A move that takes over
  from a tab switch lets the switch's read go on: the tab shows what it finds,
  own icons included, as the switch would have, and the move goes on from that
  folder. If the move fails first, the tab loads until that read is back, with
  the move's error, an automatic refresh waiting and the folder read no second
  time; a message shown meanwhile stays, so does the address bar's text (5.3),
  and a read back with an error shows the tab not available.
- Refreshes never pile up: F5 while the folder still loads starts nothing, so a
  held F5 on a slow share starts one load. A held Backspace, Alt+Left, Alt+Right,
  Alt+Up or Alt+Home repeats nothing while the folder it went to loads: a folder
  at a time.
- An automatic refresh (the folder changed on disk) never cancels a navigation or
  interrupts a rename; it waits.
- A rename box open when a move lands goes with the rows that leave, the name
  typed so far dropped as by Esc (the move closed it, not the user). So when
  Ctrl+O's saved tabs come in, a typed path turns out to be a file to open, a
  failed move brings back the filter it cleared (5.4), New folder's reply
  clears the filter (5.8), and the window closes (its question, 5.7, would take
  the focus and give the file that name).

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
- Switching tabs brings back each tab's selection, focus and scroll position;
  the list jumps to its place, without Windows' smooth-scroll glide.
- When the window is activated again, the focus goes back where it was.

### 4.7 Fast with big folders
Targets on an ordinary SSD laptop with a folder of 10,000 files (faster is fine):
- Open and show the folder: under 1 s.
- Filter as you type: under 0.1 s per key.
- Sort by any column: under 0.1 s. Names compare by sort keys made once per name,
  in Explorer's order; a folder is sorted as it is read, off the window's thread.
- Copy all 10,000 selected files to the clipboard (Ctrl+C): under 3 s. A drag,
  Delete or the menu on them: a few seconds at most.
- The copy or delete itself runs at Windows' speed, the window answering
  meanwhile.
- The window shows well under a second after the start (the first folder's rows
  about 0.2 s): the first read runs while the window's controls are made, and
  the Bookmarks watch, the address bar's completion and a folder's own watch
  wait until its rows are drawn.
- A tree folder with 20,000 subfolders (`C:\Windows\WinSxS`) goes in a part at a
  time, about 30 ms of work each, so the window never waits half a second (where
  an antivirus hooks every insert, 10,000 at once held it 1.3 s).
- A folder full of programs costs only the own icons of the rows on screen
  (5.4): `C:\Windows\System32`'s 700 took 2 s of CPU read all at once.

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
  exe offset or a DLL name (in UTF-8, whatever its letters), so a hung shell
  extension names itself. The program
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
   of the tabs opens a new tab, as "+" does. After "+" a space as wide as one
   of Windows' caption buttons stays such title bar, however many tabs.
   Maximized, the buttons work up to the screen's top edge, close also in its
   corner, where the mouse stops. Windows 10, which can't colour a caption,
   and a high-contrast theme keep the window's own title bar over the tabs;
   there a double-click or a middle-click on the empty part of the tab bar
   opens a new tab.
2. Toolbar: Back, Forward, Up, Refresh and Home buttons (Explorer's own icons,
   from Windows' icon font, as tall as the text; Refresh does what F5 does), the
   address bar (it stretches), the filter box, 120 pixels wide at 100%
   scaling, and at the right end the view button, icons or details (5.4). The
   buttons are flat, as in Windows' toolbars: the icon alone on the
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
Back, Forward and Up are disabled when they can't do anything. Each of the six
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
  until a key is pressed). A darker one, RGB(209, 209, 209), runs under the
  column header, as far as its columns go, as under a title. In a
  high-contrast theme both take the theme's gray text colour.
- The file list's rows are drawn by Qoqdir, pixel for pixel as Windows draws
  them: its theme's look for a selected, hovered or lit row, its icons, its
  margins, kerning and "…" where a text is cut. Windows' own drawing laid
  every cell's text out again at each paint, most of the cost of a page.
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
  Explorer's own: white as the list, the sort arrow over the column's name, the
  names in Explorer's blue-gray, RGB(76, 96, 122), not the rows' black (in a
  high-contrast theme, the theme's text colour).
- The list's rows and the tree's nodes are 5 pixels (at 100% scaling) taller
  than Windows makes them for the font and the icons, so they read less tight;
  the icon and the text stay in the middle of the row.

### 5.3 Places and paths
- A location is a folder path (local, `D:\`, or UNC `\\server\share\...`) or This
  PC, which lists the drives with label and icon, their Type "<drive type> ·
  <free> free of <total>". The address bar shows the full path, or "This PC".
- The address bar accepts:
  - a folder path: opened in this tab; a file path: Windows opens the file, the
    tab stays;
  - `%VARIABLES%`, `/`, quotes and blanks round the text, `D:` (`D:\`), `D:work`
    (`D:\work`, from the root, never a folder Windows keeps for the drive), "This
    PC", and `..` inside a path;
  - `..` (up), or a subfolder's name: opened in this tab; a shortcut's name there
    is its path, so one to a folder opens it here too;
  - a path from the root without a drive (`\Windows`): on the current folder's
    drive or share, as in Explorer;
  - a path with `\\?\` or `\\.\` in front: the same folder, shown the plain way,
    unless it has none (a volume's `\\?\Volume{...}\`, or `\\?\` with a name
    ending in a period or blank, which the plain way would rename; behind
    `\\.\` Windows drops that end anyway). `.` and `..` there go by name, never
    past the root; up from it is the plain way where there is one (up from
    `\\?\C:\data.` is `C:\`, `data.` selected);
  - anything else runs as a command, as the Run box (Win+R) would (`cmd`,
    `notepad file.txt`, a web address), in the current folder, `%VARIABLES%`
    expanded; on This PC or while the tab's folder isn't shown, in the home
    folder (Windows would give it System32). Not run: `Can't find "<text>"`
    and a beep.
    While a tab switch reads the tab's folder, Enter on anything but a full path
    or `..` waits until the folder is shown (a subfolder's name can't be told
    from a program's before), then goes on; it is dropped by going anywhere,
    the read failing, Esc, or moving on (the address bar no longer holding it,
    or the focus gone, from the notes for a notes line).
    Text that starts with a full path is a path: `"C:\Tools\app.exe" file.txt`
    doesn't run (the path alone does). A program named without a folder (`cmd`,
    `code`) is the PATH's, as the Run box finds it, never a file of that name in
    the current folder, where Windows looks first; a document's name
    (`notes.txt`) still opens the folder's own. An extension is as Windows reads
    one: none with a blank after the period (`Mr. Smith` is a program's name).
    With several words, a first word that names something (a PATH program, a
    document) is that, the rest its arguments (`notepad my notes.txt`); only
    else is the whole line one name in the folder (`my notes.txt`), and never
    one with `\` or `/` (Windows would run a `tool sub\x.exe` from a folder
    `tool sub`). A PATH program that does not start ends it there
    (`regedit import.reg` opens no file of that name). A web address is one,
    blanks and all. A folder in the current folder, or a shortcut to one, is
    never a command's name, first word or whole line: Windows would open it in
    Explorer (4.4); so `v1.2 notes.txt` beside a folder `v1.2` opens the
    document. Blanks round the text are none of it, nor one pair of quotes
    round all of it (`"cmd.exe"` is `cmd.exe`; `"notepad notes.txt"` is one
    name). A name spelled so Windows would still reach the folder's file
    (`"cmd" /k`, `cmd.exe.`) is run from nowhere: not found. A web address that
    ends as a program's name does (`www.example.com`) is no program: Windows
    gets it as `http://www.example.com`.
  - A command's codes for the selection (`%f`, `%n`...) are filled in first
    (5.12).
  - A path that doesn't work, or a command that can't run, stays selected in the
    box to be fixed, unless the focus went elsewhere before Windows answered.
  - Nothing, or only blanks and quotes: Enter goes nowhere; the path comes back
    as on Esc.
- Folder names autocomplete as you type (Windows' own). Esc puts the current
  path back and returns to the list. What is typed stays while folders load:
  the bar changes only when the tab moves, another tab shows, or on Esc.
- Ctrl+Backspace deletes the word before the cursor, in the address bar and the
  filter box.
- Text dropped on the address bar, from the notes (5.12) or another program,
  replaces what it held: its first line, selected and focused, for Enter. The
  drop runs nothing and copies.
- Ctrl+` opens a terminal in the folder shown: Windows Terminal if installed,
  else cmd; during a tab switch's read, in that tab's folder; on This PC or a
  folder not available, in the home folder. Found and started on a worker
  (4.1).

### 5.4 File list
- Detail view: Name, Date modified, Type and Size (right aligned, empty for
  folders). Windows' own icons: the type's at once; a file's own (programs,
  shortcuts, icon files) a moment later, read for the rows on screen, a
  screenful at a time as the list scrolls (4.7); a refresh keeps the icons it
  has while it reads them again. Folders come before files.
- Icon view: the same items as Windows' 48-pixel icons in a grid, each with
  its name under it, as Windows draws them (no pictures of the files' content,
  6). Ctrl+Shift+3 shows it and Ctrl+Shift+6 the details again, as in
  Explorer; the view button at the toolbar's right end switches between the
  two, showing a grid for icons and a list for details. The view is the
  window's, for every tab, and saved (5.11). The icons keep the sort the
  details had (they have no header to click). A refresh keeps the scroll
  place; a tab kept in the other view shows its focused item instead.
- A name that ends in a period or a blank (`data.`, as WSL can make one) is
  listed and opens as itself, read with `\\?\` in front (a plain path drops that
  end); typed as a subfolder's name, or a name or `.` typed in such a folder,
  it goes with `\\?\` too. Windows' shell takes the name for another item or
  none, so it is handed none: Delete, Rename, Copy, Cut, Paste, New folder,
  Properties, the menus, a drag, opening a file, and a command or terminal
  started in such a folder do nothing, saying "Windows can't take a name that
  ends in a period or a blank". A drop there is refused; such a folder has no
  change watch (F5 reads it) and can't be bookmarked or saved as a tab.
- A device's name (`CON`, `PRN`, `AUX`, `NUL`, `COM1`, `LPT1`; on older Windows
  `COM0`), which WSL or a Linux checkout can give a file, has no shell item
  either: the same commands do nothing with it, alone or with others, saying
  `Windows can't take "CON", a device's name`. Which names those are, the shell
  says, asked once per name in the root of Windows' own drive (not the folder
  shown, whose server may not answer).
- A click on a column header sorts, again reverses: Name and Type A to Z first,
  Date and Size newest or largest first; numbers by value (`file2` before
  `file10`), ties by name, Type by the text shown. The header shows the arrow.
  The selection stays.
- Hidden files are hidden unless "show hidden" is on (Ctrl+H: "Showing hidden
  files", "Hiding hidden files").
- Filter: a character typed in the list goes to the filter box, which filters at
  once (an input method's word whole): anywhere in the name, case aside; with `*`
  or `?` a wildcard pattern (`*` any run, `?` one character), `;` between several
  (`*.jpg; *.png`), blanks round each none of it. Matches show from the top,
  but a highlighted match stays highlighted and in view. Esc clears it, Down goes
  to the list, Enter opens the focused item. Moving to another folder clears it
  as the move starts, and letters typed while that loads filter it; a refresh
  keeps it. A folder that fails to open leaves the filter of the folder shown,
  also when that move took over from another still loading.
- Said once a run in the status bar, as Explorer users don't expect them: the
  first typing that moves to the filter, "Typing filters the list; Esc shows all
  again"; the first Backspace that goes up, "Up (Alt+Left goes back)".
- Rename in place with F2 or the menu: the focused item when selected, else the
  first selected, never one only focused (Ctrl+Down). The name is selected
  without its extension. Drives can't be renamed here, nor This PC: the status
  bar says so.
- Opening (Enter or double-click):
  - one folder: in this tab; one shortcut (`.lnk`) to a folder: that folder in
    this tab (Ctrl+Enter: a background tab); other shortcuts and `.url` links:
    Windows (the menu's Open alike);
  - files: Windows; more than 15 at once asks first (a held Enter's repeat is
    no answer, 5.9); a folder chosen with them opens in a background tab if
    another tab came up meanwhile. A shortcut among them opens once its file is
    found, off the window's thread (4.1); one whose file is gone opens and asks
    nothing, saying why (4.4);
  - several folders: a background tab each; Ctrl+Enter or Ctrl+double-click:
    folders in background tabs.
- Middle-click on a folder opens it in a background tab.
- Pressed below the last row and moved, the mouse draws Windows' box, which
  picks the files it touches; a click there picks nothing. A row's date, type or
  size is the row to a click, but pressed there and moved, the box is drawn
  from where pressed, picking rows it touches anywhere. Rows meet edge to edge;
  the header's "Name" stands over the icons, each header over its column.
- The status bar: `N items` (`N items (of M)` filtered) and, with a selection,
  `K selected  <total size of the selected files>`; no count while the folder
  is still read or not available.
- Ctrl+Shift+C copies the selection's full paths, quoted, one a line (as Copy as
  path); with nothing selected, the folder's path: "N path(s) copied".

### 5.5 Folder tree
- Roots, in order: Bookmarks, the `Bookmarks` folder next to the exe (5.6); the
  user's Desktop, Downloads, Documents, Pictures, Music and Videos (those there,
  with Windows' names and icons); This PC with the drives, open at start.
- Subfolders are read when a node opens (never blocking, 4.1), sorted naturally,
  hidden ones left out. A node has an arrow until known to have none. Closed and
  opened again, it shows its subfolders as they are now.
- F5 (Ctrl+R, the Refresh button) reads again every folder whose subfolders are
  shown, every one known to have none, and an empty Bookmarks (which keeps its
  arrow, 5.6). One whose subfolders are the same stays; one whose subfolders
  changed shows them afresh, closing what was open below it.
- The tree follows the folder shown: when its subfolders (under Bookmarks, its
  shortcuts) change, by Qoqdir or another program, its node is read again. The
  Bookmarks node is followed whatever is shown, so a shortcut dropped on it or
  made there shows at once. After a command from a node's menu, its parent is
  read again, so a deleted folder leaves the tree; that Delete is done as the
  list's (5.8), off the window's thread (4.7). A change during a node's read
  gets it read once more after.
- A click on a node, or moving to it with the keyboard, opens it in this tab (a
  click on the selected node opens it again); a middle-click opens a background
  tab. Moving with the keyboard opens a folder or a folder shortcut, never a
  shortcut to a program or web page (those only on a click, Enter or the menu),
  nor one that says folder but leads to a file.
- Right-click gives Windows' menu for that folder (Open opens here; Open in new
  tab or window opens a background tab).
- Files dropped on a tree folder are copied or moved there as Explorer would,
  asking as 5.8 says; on a bookmark to a folder that is there, into that folder
  (read from the shortcut alone). The node under the pointer lights up, and a
  closed folder opens after about 0.7 s. Only folders on local drives take
  drops: not This PC, a shortcut to a file or web page, anything on the network,
  or the files' own folder (4.8). Over a node that refuses, the status bar says
  why ("Only a folder on this PC takes a drop", "The files come from there", "A
  folder can't go into itself"); over one that takes it, or the list or a tab,
  that goes; released over the refusing node, it stays, saying why nothing was
  dropped.
- Backspace in the tree goes up.
- The splitter sets the tree's width, remembered; dragged past the window's edge
  it keeps the width shown.
- Ctrl+B hides the tree and splitter, the list taking their place, remembered
  (5.11); again, the tree as wide as before ("Folder tree hidden; Ctrl+B shows
  it", "Showing the folder tree"). Hidden, it still follows the folder shown,
  the focus goes from it to the list, and Tab passes over it.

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
- Any number of tabs, each with its own folder, Back/Forward history and view
  (selection, focus, scroll). A tab shows its folder's name at its left, cut
  with "…" where too narrow; an `&` shows as any other character.
- A new tab (Ctrl+T, "+", a middle-click on the bar's empty part, 5.1) opens Home
  (5.1) and is shown; "Duplicate tab" on a tab's menu opens its folder again. A
  double-click on a tab only presses it. Every new tab goes at the end of the
  bar.
- Ctrl+W, a middle-click or the tab's menu closes a tab; the last can't be
  closed. A second middle-click at once where a closed last tab was opens none.
- A tab's menu: "Duplicate tab", "Close tab   Ctrl+W", "Close other tabs"
  (disabled with one tab), "Bookmark this folder", "Save tabs   Ctrl+S", "Open
  saved tabs   Ctrl+O".
- Switching: a click (current as the button goes down); the wheel over the tabs
  or above them up to the window's top edge (up: the tab to the left; it stops
  at either end); Ctrl+Tab and Ctrl+Shift+Tab (wrapping); Ctrl+1 to Ctrl+8 (that
  tab, or the last); Ctrl+9 (the last).
- A tab dragged along the bar passes another once the pointer is beyond its
  middle (a slip during a click moves nothing); Ctrl+Shift+PgUp/PgDn move the
  current tab one place. A moved tab keeps its folder, history and view and
  stays current; the order is the one Ctrl+S saves.
- Files dragged over a tab show it as current while over it (the real one keeps
  its bullet); a drop copies or moves into its folder as Explorer would, asking
  as 5.8 says. Not onto This PC, a tab not loaded here or failed, or the files'
  own folder (4.8); a network tab only once its server answered in this drag
  (4.1).
- Tabs aren't remembered by themselves. Ctrl+S saves them as shortcuts in
  `Bookmarks\Tabs`, numbered in order ("1 logs.lnk"), replacing the shortcuts
  there (saying so) and leaving anything else. The new set replaces the old one
  only once all of it is written: a save that can't write every tab (a name too
  long, a full disk), or one whose tab's server doesn't answer within 3 s (4.1),
  writes nothing and says "Can't save every tab in Bookmarks\Tabs"; one cut
  short (a shutdown) leaves the old set, maybe with new ones named
  "1 logs.lnk.new", which the next save removes first. Ctrl+O opens their
  folders as tabs after the open ones, skipping any open, and shows the first
  new one. Renaming the folder keeps a set. Both work on a worker (a folder may
  be on a server that is off). A held Ctrl+S saves once. Saves to one Tabs
  folder take turns in every window and copy: a later one waits for the one
  writing and then replaces its set; Ctrl+O reads only between saves. A save
  that can't delete a read-only old shortcut writes nothing.
- Closing a window with four or more tabs asks "Save these tabs in
  Bookmarks\Tabs before closing?": Yes saves them here and now (after any
  Ctrl+S still writing, in any window) and closes; No closes; Cancel keeps it.
  If Yes can't save them all, the window stays saying "Can't save every tab in
  Bookmarks\Tabs"; with a tab's server silent for 3 s (4.1), it stays saying
  "Can't reach \\server\share, so the tabs are not saved", writing nothing.
  With fewer tabs it closes at once; a shutdown never asks (5.11). A window
  closed while others stay asks too. The box is checked by hand, what follows
  each answer by the self-test.

### 5.8 File operations (all done by Windows)
- Ctrl+C, Ctrl+X, Ctrl+V: the clipboard works with Explorer both ways; paste is
  Windows' own (progress, conflicts, undo). The status bar says "N item(s)
  copied" or "N item(s) cut".
- Delete goes to the Recycle Bin unasked; Shift+Delete deletes for good after
  Windows' question, as does Delete where there is no Recycle Bin (a share, some
  USB sticks).
- Rename: F2 (5.4). Windows asks about a name taken ("b (2).txt") and a changed
  extension, as in Explorer (checked by hand).
- New folder: Ctrl+Shift+N, or New > Folder on the empty space's menu (Windows'
  own would start no rename outside Explorer), makes "New folder" (or "New
  folder (2)"...) off the window's thread (4.1), then selects and renames it
  (4.6); when it can't, the status bar says why.
- Context menus: on items, Windows' full menu for the selection (Shift: the
  extended one); on empty space, Paste and Paste shortcut (greyed with no files
  copied; Paste is Ctrl+V), Open in new window (a second Qoqdir window, a title
  bar down and right, the same size, maximized if this one is, at the screen's
  top left where it would go off it), Open in Explorer and Search in Explorer
  (for what Qoqdir leaves to Explorer, 6), then Windows' folder menu (New,
  Properties...), which lacks the Pastes Explorer adds itself. Ctrl+C marks the
  files "copy or link", as Explorer does, or Windows refuses Paste shortcut. The
  Menu key or Shift+F10 opens the focused item's menu. Owner-drawn and cascading
  menus (Send to, New, Open with, other programs' entries) work. A program a
  menu starts works in the items' folder, as with Enter and in Explorer. A
  folder's or shortcut's menu starts with Open in new tab (Ctrl+Enter), as
  Windows shows its own only in Explorer. The one item a command of Windows'
  menu makes (Create shortcut, Send to's zip, New's files; not Open, whose
  program may make a lock file) is selected as Explorer selects it, once it
  shows up within 10 s, unless the selection changed meanwhile.
- Properties: Alt+Enter.
- Drag and drop: files dragged out of the list to any program or folder (copy,
  move, link; a This PC drive copy and link only), and dropped from anywhere on
  the list (the folder shown), a tab, or a tree folder (5.5). A right-drag, and a
  plain drop into Qoqdir that could move files, give Windows' drop menu (Copy
  here, Move here, Create shortcuts here, Cancel), so nothing moves by accident;
  while it is up, what the files were dropped on stays lit. With Ctrl, Shift or
  Alt, a drop copies, moves or links at once; one that can only copy (a zip
  folder, a web page) copies at once.
- A folder's row takes a drop, lit while files are over it, asking as above; so
  does a shortcut to a local folder, for its target (5.5). What a drag carries is
  read from the drag, so a folder it carries takes no drop and isn't lit, and
  over a file or the empty space of the files' own folder nothing happens (4.8).
- Over a file's row, the header, the empty space or a shortcut whose folder is
  gone, the folder shown takes the drop. In a network folder no row takes one,
  only the folder shown, once its server answered in this drag (4.1).
- While a drop would ask, the drag's tip says "Copy or move to" the folder, with
  no icon (none of Windows' icons says a menu comes); with Ctrl, Shift or Alt
  it is Windows' own.
- Undo is Windows': Ctrl+Z on the desktop or in Explorer takes back Qoqdir's
  last rename, move, copy or delete (one undo list a session). No other program
  can trigger it, so Qoqdir has none of its own.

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

A held Enter repeats, and Enter (with Ctrl or Alt too) does what it does once,
at the first press: the repeats go on into nothing that takes the focus then,
such as the list after a folder opened from the address bar or the notes, or
a question Qoqdir asks then: before a line of the notes runs (5.12), or
before more than 15 files open (5.4). In the notes, Enter alone types new
lines as ever.

### 5.10 Command line
Options start with `-`; the folder options take their folder after `=`. No console
window appears.

```
qoqdir [options] [folder ...]

  {folder}           open the folder in a tab (relative paths work: qoqdir .)
  {file}             open the file's folder in a tab, with the file selected
  --tab="{folder}"   the same: --tab="D:\logs"
  -t="{folder}"      short for --tab=: -t="D:\logs"  -t="C:\My Files"
  -h, --help, -?     print the command-line help
```

- `-t=` and `--tab=` are the safe forms for scripts: all after `=` is the folder,
  even a name starting with `-`. `--tab=` arrives whole in cmd, Windows
  PowerShell 5.1, PowerShell 7 and Git Bash (PowerShell's variables filled in;
  Git Bash leaves `~` after `=`, `"$HOME"` works); `-t=` too when the folder is
  quoted (unquoted, PowerShell takes `-t=...` as its own switch: a dot splits it,
  a variable isn't filled in). Git Bash makes a path of an argument starting
  with `/`, so there is no `/t`.
- Each folder opens once, in order (the same folder in any letter case or with a
  trailing backslash is one tab); the first is shown. With none, Home (5.1): the
  user folder unless another was chosen; a chosen one that can't be read at the
  start gives way to the user folder, saying why, and stays Home.
- A file opens its folder with it selected (`explorer /select,`), found to be a
  file when its tab loads, so a server that is off never holds the start (4.1);
  a folder opened in that tab before then is shown instead.
- `qoqdir .` opens the terminal's folder; `D:` is `D:\`, `D:work` `D:\work`;
  `qoqdir "This PC"` opens This PC, as the address bar takes it.
- A folder that can't be opened still gets its tab, "not available" (4.3), as
  network drives may connect later.
- `-h`, `--help`, `-?` print the help and exit with 0; an unknown option prints
  "Unknown option: -x" above it and exits with 1. The help goes to the output if
  it is sent somewhere (a file, a pipe, `nul`), else to the terminal it was
  typed in, else (a shortcut, Run) to a box titled with the version. In a
  terminal already waiting for its next command (cmd and PowerShell don't wait
  for a window program), it goes below that line; PowerShell then gets an Enter
  for a fresh input line, only at its own prompt (`PS C:\> ` before the cursor),
  never into a script's question or text typed ahead. cmd and `.bat` files get
  none.
- The help is short, plain, at most 72 columns: version, usage, options,
  examples, notes on quotes and scripts, the files next to the exe.
- F1 shows the keys help over the window: 5.9's main keys in three groups
  (navigation, tabs, files), what Explorer users wouldn't guess first (typing to
  filter, Backspace for up, Alt+drag onto Bookmarks, saving tabs, Ctrl+H). One
  action a line, named as in the menus, with its main key; a second key only
  when it does what the first can't (Ctrl+F filters from anywhere). Explorer's
  other keys work but aren't listed, nor Enter and Ctrl+C. No tab stops. It ends
  with the command line by example and "More detail: type qoqdir --help in a
  terminal".
- When the first folder shows, the status bar says "F1 shows the keys", unless
  it says something else; a folder that fails to open says why instead.
- `--selftest` runs the self-test (7.2) in `qoqdir-test.exe`; the exe users get
  treats it as unknown. It isn't in the help.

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
- column widths (stored independent of DPI), also when the window closes in
  icons, which keep the details' widths; a width of 0 or less gives the
  default;
- sort column and direction, and whether the list shows icons (`IconView`);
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
- A plain text board under the folder tree, to type in and keep text and paths:
  Windows' rich edit box set to plain text (no fonts, colours or pictures, typed
  or pasted). Empty, it shows the word "Notes", as pale as the filter box's
  funnel (5.1).
- 190 pixels high at 100% scaling to start with, the strip of its notes at the
  top. The line between the tree and the notes sets the height, remembered
  (5.11): at least 60 pixels under the strip, leaving the tree at least 100.
- Several notes: a strip of tabs numbers them, "+" last, and the box shows one.
  A note can have a title, which its tab shows in place of its number.
  "Change note title" on the notes' right-click menu opens a box over the
  note's tab with its title, taking 20 characters at most so the tab stays
  short: Enter, or the focus going elsewhere (a click on another tab), keeps
  what is typed; Esc keeps the title it had; blanks only take the title away,
  the number back. The file keeps a note's title in a
  first line `title: ` and the title, before its text; a note whose own first
  line starts so gets an empty one, so that line stays its text. Where the
  notes can only be read, the menu item is grayed. A click on a tab shows
  its note; the wheel over the strip, and Ctrl+PgUp and Ctrl+PgDn in the notes,
  the one before or after. "+", or the wheel or Ctrl+PgDn past the last, shows a
  new empty note; while the last is empty, that one, so no empty note is made
  or written. A note left empty, with no title, goes when another is shown, the
  next moving up; the only note stays. A note's text is saved as another is shown, and Undo
  starts afresh there. A note shown again has its caret and lines in view as
  they were, while the window is open. The note shown is remembered (5.11). At
  most 1000 notes: "+" makes no more.
- Text can be dragged in from another program, out to one, and within the notes.
  Files and folders dragged in (from the list or Explorer) leave their full
  paths, a line each, where dropped; after text in a line they start a new one.
  Every drag is a copy: text stays where it was, files are only read, whatever
  key or button (a right-button drop opens no menu). Copied files pasted in
  leave their paths too. A path in the notes is text, and dragged out, text;
  dropped on the address bar it is there to go to or run (5.3).
- Ctrl+Enter takes the caret's line (with lines selected, the first) to the
  address bar and goes on from there as if typed (5.3): a folder opens, a
  command runs, from the folder shown when it was taken (when another tab came
  up while it asked, a command still runs there, and a shortcut to a folder
  opens in a background tab). A line of only blanks and quotes does nothing.
  The line is not left in the address bar, however it ends: Enter there would
  run it unasked.
- Before such a line runs a command or opens a file, Qoqdir asks ("Run this line
  from the notes?", "Open this file from the notes?"), the line shown whole in
  rows of 80 characters (an emoji's halves kept together): any program can
  write the notes' file, and text comes in by drag and paste. Run (or Open),
  which Enter presses, goes on; Cancel or Esc says "Not run" ("Not opened"). A
  held key's repeat is no answer. A line over 500 characters is not run ("Too
  long to run from the notes"), nor one with a character that does not show: a
  control character but tab, one that turns the writing round (U+202E makes
  `txt.exe` read `exe.txt`), a filler, joiner, variation selector or tag
  character ("A character in it does not show: not run from the notes"); both
  also where the notes don't ask. Going to a folder asks nothing. "Don't ask
  again" ends the asking (`AskNotes=0`, 5.11; `AskNotes=1` brings it back).
- Codes. A line run from the notes, or typed or dropped in the address bar as a
  command, has these filled in with the list's selection (its order, folders
  among them), after its `%VARIABLES%` (5.3):
  - `%f`: each selected item's full path, the line run once for each;
  - `%F`: all their full paths in one run, each a word of its own;
  - `%n`: each one's name, relative to the folder shown (where the line runs),
    once for each;
  - `%N`: all their names in one run, each a word of its own;
  - `%b`: each name without its extension, once for each (`ffmpeg -i %n
    %b.mp4`); a name that is all extension (`.gitignore`) stays whole;
  - `%d`: the folder shown;
  - `%%`: a percent sign.

  A code that a letter or digit follows is none, so an unset Windows variable
  (`%NVM_HOME%`) stays as typed: `%b_small.mp4` holds one, `%bsmall` none. A
  name starting with `-` gets `.\` in front, so no program takes it for an
  option. With nothing selected a line with a selection code runs nothing ("%f
  needs a selected item"); on This PC no code is filled in ("%d needs a folder:
  This PC is none").
  - The first word is the program, as typed: a code in it stops the line ("The
    program can't come from a code"). A word ends at a blank or is what one
    pair of quotes holds; a value stays in its code's word, which gets quotes
    if it has a blank, the backslashes it ends in doubled (`"%d"` in `E:\` is
    `"E:\\"`). `%F` and `%N` stand alone ("%F stands alone, as a word of its
    own"). Quotes elsewhere, or after a backslash, are refused ("In a line with
    codes, quotes go round a whole word"). A value is not read again. `%d\x` in
    `E:\` is `E:\x`. A line longer than Windows takes runs nothing ("Too long
    for Windows: %F has too many items").
  - A shell runs its arguments as commands, so one gets only plain values: cmd,
    powershell, pwsh, wt and `.bat`, `.cmd`, `.ps1` files when every value is
    letters, digits, blanks and `\ . _ - :`; bash, sh and wsl without the `\`
    and blank. Else nothing runs ("Not run: a shell gets only plain names from a
    code"), checked once the program is found, after any question. For a
    program that runs its arguments its own way, the question is the check.
  - No value is given with a character Windows would hand an older program as a
    plain sign (in the system's code page a full-width quote becomes a plain
    one: "An older program would get a character of ... as another"); a letter
    with no place there passes, arriving as "?".
  - A line that runs more than 15 times asks first, typed too ("Run this line 16
    times, once for each selected item?", the first run shown); a notes line
    that runs more than once asks that instead of its own question. A typed line
    that goes no further stays in the address bar, selected (5.3).
  - A word with a value in it that names all of a drive, a share or the home
    folder, as Windows reads it, from where a value starts (`E:\`, `E:`,
    `E:/*`, `E:\x\..`, `--out=E:\`, `E:.`, `E:*.*`; `3:` is no drive; also as
    an older program gets it, so `Ｅ` is E) asks "This line works on all of
    E:\. Run it?", typed too. That question and the one for over 15 runs come
    after "Don't ask again" too, which they don't offer; for a whole drive
    Cancel is what Enter presses. A typed line that asks either is held to the
    question's rule too: over 500 characters it is not run ("Too long to show
    in the question: not run"), nor with a character that does not show ("A
    character in it does not show: not run").
- The text is kept in `qoqdir-notes.txt` next to the exe, UTF-8, a page break
  (U+000C) between notes, so another editor shows them one after another. A page
  break typed into a note is saved as a blank. A byte order mark at the start is
  no part of the notes. A CR, an LF or both end a line, and CR CR LF is two (as
  other editors show it; the box would drop it). Saved two seconds after the
  last change, and when the window closes or Windows shuts down. A file that
  can't be written any more is opened afresh once; a save that still fails
  says "Can't save the notes". Ctrl+S in the notes saves at once and says
  "Notes saved", and saves no tabs (5.7). A window closed while its notes can't
  be saved stays, once: "Can't save the notes: closing again loses what was
  typed in them".
- Shown only, never written: a notes file that is not UTF-8 text or has a NUL
  ("The notes' file is not UTF-8 text: here it can only be read"); one with
  characters the box would change (U+2028, U+2029 and a vertical tab into line
  ends; a bell, U+FFFD, U+FFF9 to U+FFFC, U+FFFE, U+FFFF, U+FDD0 into blanks),
  or of more than 1000 notes, its first 1000 shown ("The notes' file has
  characters the notes can't keep: here it can only be read"); one that opens
  but can't be read ("The notes' file can't be read: here they can't be
  changed"). Each said when the notes get the focus. The file is not kept open
  then, so an editor can fix it; it is taken to write as below.
- One window has the notes to write, the first started, keeping the file open
  so no other window writes over it (other programs can read it). A later window
  shows them to read only: copy, drag out, Ctrl+Enter and showing notes work;
  typing, dropping and "+" don't. It reads the file again each time it comes to
  the front, and once more 2.5 s later. Given the focus, or on Ctrl+S or "+":
  "These notes are another Qoqdir window's: here they can only be read". The
  first lets them go as it closes, before any copy it started is done; the next
  window takes them when it comes to the front (or 2.5 s later) or its notes get
  the focus: "The notes are this window's to write now". A window in a folder it
  can't write to shows them the same way if their file is there; without one it
  has no notes ("No notes here: this folder can't be written to").
- Ctrl+M hides and shows the notes ("Notes hidden; Ctrl+M shows them", "Showing
  the notes"), remembered (5.11). They go with the tree when Ctrl+B hides it;
  Ctrl+M brings both back.
- In the notes the keys and the right-click menu are an edit box's (Undo, Cut,
  Copy, Paste, Delete, Select All), the menu ending with Run this line
  (Ctrl+Enter), greyed while the note is empty, and Sort A to Z and Sort Z to
  A, greyed while it is empty or only read. A sort takes the lines the
  selection touches, whole (not one it only reaches the start of), or all the
  note's lines, and orders them as Explorer orders file names (`item2` before
  `item10`, case aside); blank lines last both ways; alike lines keep their
  order. One step, which Ctrl+Z takes back, the lines left selected. Esc goes to
  the list, Tab on (5.9), Ctrl+PgUp/PgDn show the note before and after, and the
  window's keys work here, Ctrl+S apart.
- A drag out of the notes, the menu and the question's box are checked by hand
  (7.6): the self-test moves no mouse and opens no menu or box, and answers the
  question itself.

### 5.13 Picked items
- Files and folders from several folders can be picked, and then moved or
  copied into one folder at once: one trip to the target folder instead of one
  from each place.
- "Pick" on the right-click menu of files picks the selection. Picking moves
  and copies nothing: it keeps where each item is, by Windows' shell ID, each
  once (the same path in other letter case is the same item).
- While items are picked, the status bar has a part of its own at its right
  end: "3 items picked" ("1 item picked"). With none picked there is no such
  part, and the status bar is as it was.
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
- A click on "3 items picked", with either button, opens a menu: "Move here"
  and "Copy here" (into the folder shown as it opens) and "Clear picked items".
- They last while the window is open: nothing is written to disk, and each
  window has its own. Picking them asks no disk or server: they are kept by
  their shell IDs (4.1).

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
- Paths: parent (`C:\` to This PC, share roots, `\\?\` paths the plain way),
  joining, leaf names, typed input cleaned (quotes, blanks, `/`, `%VAR%`, `D:`,
  `D:work`, `C:..`, `..`, a trailing backslash, "This PC", `\\?\` in front, a
  name ending in a period there and behind `\\.\`, `.` and `..` on a volume's
  path), a path told from a command, paths compared ignoring case, the child of
  A that leads to B (with `\\?\` on either). Names ending in a period or a
  blank are found anywhere in a path (`C:\data.\x`; `.` and `..` are none), and
  so are device names (`C:\com1\y`, `aux.log`), but not a share's server or
  share, nor behind `\\?\` (5.4).
- Command line: folders, `--tab=` and `-t=` (a name starting with `-` too),
  duplicates dropped (letter case, trailing backslash), `.`, "This PC" (blanks
  or quotes alone name none), `-h`, `-?`, `--selftest`; unknown options (`-t`
  without `=`) are errors. A new window's
  `--tab=` (5.8) gives its folder back whole, `D:\` included.
- A new window's place: a title bar down and right, the same size, or the work
  area's top left where it would leave it (past the right edge, the bottom or
  the top; on a monitor left of the main one with its taskbar at the top).
- Sorting: folders first, numbers by value, each column both ways, ties by
  name, Type by the type text shown.
- Filtering: substring, case aside, wildcards (`*.pdf` misses `x.pdf.txt`; `a?c`
  needs one character, an emoji counting as one), empty, letters beyond English
  (`資*`, `äbc*`), several patterns (`*.jpg; *.png`), and `*a*a*a*a*a*a*a*b` on
  40 a's without a slow-down.
- Listing a real folder: no `.` or `..`; a missing folder is an error; This PC
  lists a drive; a path that is a file says so.
- Shortcuts by extension (`.lnk`, `.url`, any case); an extension as Windows
  reads one (none with a blank or backslash after the period).
- Drops: a plain drag that could move is passed on as a right-button drag;
  with Ctrl, Shift or Alt, copy-only, right-drag or the drop itself, as it is.
  A drop is held back on the files' own folder, on a folder they carry and
  inside it (case aside, network paths too), not on `sub2` for `sub`.
- The crash log: a library error that would throw (`std::map::at` with no such
  key) ends the program with exit code 3, on its own thread too, the line
  naming the exception's type and message; a signed overflow ends it as
  0xC000001D, and a vector read past its end with exit code 3 and the check.
- The parent process: a program this one started names it (its exe, lower case).
- PowerShell's prompt (`PS C:\> `) told from a script's question (`(default is
  "Y"): `), other text and a line typed after it.
- A command's codes (5.12): a run per item or one for all, names relative and
  never an option, `%b` of a name that is all extension, `%%`, a code that a
  letter follows; a value with a blank in quotes, a backslash before a closing
  quote doubled, every word back whole (random folders and names too); nothing
  selected, This PC, `%F` inside a word, a code in the program's word, quotes
  not round a word, a line too long; how plain values are, which programs are
  shells; a word naming a whole drive, share or home folder from a value's
  start, also as an older program gets it (`Ｅ` is E under 1252); characters an
  older program gets as others (code pages 1252, 932, 950); unseen characters.
- Several notes (5.12): split at page breaks (none: one note; one at the end: an
  empty note after) and joined back, a page break inside a note as a blank; a
  note's title in a first line `title: ` only for a note with one, or whose own
  first line starts so (an empty title), a line end or page break in a title
  as a blank, and only that exact start read as a title.
- Sorting a note's lines (5.12): as file names (`file 9` before `file 10`), case
  aside, blank lines last both ways, alike lines in order, the lines a
  selection touches, whole, not one whose start it only reaches.
- Random inputs, thousands a run from a fixed seed, against Windows' own: the
  name sort against StrCmpLogicalW; filters against PathMatchSpecW where it
  reads a pattern alike (it takes a `.` in `*.*`, a run of stars and a final
  `?` otherwise); `.` and `..` in a `\\?\` path against GetFullPathNameW on the
  plain one; `--tab=` folders and code values back whole through
  CommandLineToArgvW; two spellings one name in lower case exactly when Windows'
  comparison makes them one (not past U+FFFF: U+10400 and U+10428 are two).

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
  A paste that brings in anything but the test's own file fails, and nothing in
  the test folder is deleted: the next run first moves the folder aside, whole
  (its name plus " kept"), and doesn't start while it can't;
- time the window as the longest it goes between two of its 16 ms ticks, less
  what the whole process waited for the CPU meanwhile (a thread of its own that
  wakes every few ms tells; on a quiet PC that is nothing), and make what
  Windows can hold up first, such as a copy of a program that a virus scanner
  reads, on a thread of its own before the step that is timed: a busy PC is
  not the window's doing;
- leave nothing behind but the test folder and log in `%TEMP%` (two small files
  and an empty folder in the Recycle Bin from the delete tests are fine). It may
  replace the clipboard.

The test folder starts with a few files (one with a Chinese name), a subfolder
`sub` and the test Bookmarks folder. Each scenario is an action and the expected
result:

1. Start: the test folder shows the expected item count, the status bar says
   "F1 shows the keys", and the Chinese name shows correctly. A start that
   takes 6 s before its window leaves no line in the crash log (4.10).
2. Letters typed in the list go to the filter box and filter the list, and the
   status bar says so the first time; Esc clears the filter and goes back to
   the list.
3. Ctrl+C on a file puts exactly that file on the clipboard, readable by
   Explorer.
4. Filter "sub", then Enter: `sub` opens, unfiltered.
5. Ctrl+V in `sub` pastes the file with Windows' copy engine, and it shows up by
   itself. Ctrl+Shift+C copies the selected items' paths, quoted, one per
   line; with nothing selected, the folder's path.
6. Backspace goes up and selects `sub`, and says so the first time; Alt+Left
   goes back, Alt+Right forward. Home: the user folder until another is
   chosen; "Make this folder Home" on `sub` makes it Home and says so, also
   from a menu opened on `sub` and chosen elsewhere; the Home button and
   Alt+Home open it; "Reset Home to user folder" undoes it. A Home that can't
   be read at the start gives way to the user folder, and the status bar says
   why. The user's own folder is never listed.
7. Ctrl+Shift+N makes "New folder" with its name box open; a name and Enter
   rename it, selected. Beside one it makes "New folder (2)". Its reply in a
   later visit to the folder opens no name box. The empty space's New > Folder,
   called as the menu calls it, makes "New folder" with its name box open too.
8. F2 on `name.txt` selects only `name`; a new name keeps `.txt`. Rename on the
   item menu, with the focus moved off the selected file, renames the selected
   file, as F2 does. The same name, or none, renames nothing.
9. Delete sends the file to the Recycle Bin (one item more there) and it leaves
   the list. One done after the tab went on to `sub` leaves `sub` as it is. Its
   reply in a later visit leaves that visit's selection; in its own, it
   selects what followed. Delete on a tree node returns at once; the folder
   goes to the Recycle Bin on a worker.
10. A file another program makes in the folder shows up by itself. Twenty
    change notices in one second read the folder a few times, once at least
    before the last.
11. The folder shown deleted by another program: the tab stays, empty, with
    "not available … (F5 tries again)"; back, F5 shows it without the message.
    So with the folder renamed.
12. Ctrl+T in `sub` opens a second tab on Home, not on `sub`; Ctrl+W goes back
    to one tab on `sub`.
13. A missing path typed with Enter: an error in the status bar, one beep, the
    tab where it was; F5's "Refreshed" beeps none. Enter on only blanks and
    quotes goes nowhere: the path back in the address bar, the list focused.
14. A typed folder path opens, also with `\\?\` in front, shown the plain way. A
    folder `data.` opens typed with `\\?\` (not `data`) and from the list
    beside a `data`, and so with `.` typed there and `data.` typed as a
    subfolder's name. Beside `report`, a file `report.` is not deleted, renamed
    or cut (Delete leaves both), and the status bar says why; so `CON` and
    `com1` (Delete alone or with `report`, a new name, Ctrl+X, Enter hands
    Windows nothing), named as devices' names. The shell refuses an item by its
    path for exactly the names Qoqdir takes for devices'.
15. `\\192.0.2.1\share` typed with Enter returns within 100 ms; another folder
    opened right away cancels it and is shown.
16. `sub` typed opens it in this tab, `..` goes back up; no Explorer window. So
    does a shortcut to `sub`, by its path or its name in its folder. The test
    folder's path without its drive (`\Users\...`) or without the backslash
    after the colon (`C:Users\...`) opens it, on its own drive.
17. A folder opened, gone back from, deleted, then Forward and Back onto it: its
    entry is dropped from history and the tab doesn't get stuck.
18. Enter on a shortcut to a folder opens it in this tab.
19. Ctrl+Enter on it opens a background tab there; the current tab stays. No
    Explorer window.
20. In a tab whose network folder isn't available (set directly), Ctrl+V,
    Ctrl+Shift+N and a file dragged over the tab return within 100 ms. With the
    list on a network folder that stopped answering after it was read: Ctrl+Shift+N
    keeps the window answering (no tick waits half a second for 1 s); Ctrl+V,
    Ctrl+C on a file, the empty space's menu, Alt+Enter, a drag out and the end
    of a rename each ask the server first and give up within 1.5 s, naming it;
    a file dragged over the list or a folder's row is refused within 100 ms; a
    program's row asks for its own icon without holding the window. The reply,
    once Windows gives up, says why before any later step. A tab on a share
    that stopped answering refuses a drag over it within 100 ms while a worker
    asks the server, and takes the drop once it answered, in that drag only.
    Yes to saving the tabs with one on a share that never answers comes back
    within 4 s, keeps the window and names the share; Ctrl+S with such a tab
    writes nothing and says so within a few seconds; Yes at a close after that
    tab is closed saves the others at once.
21. Enter on a shortcut to a folder that doesn't exist: the status bar names it,
    the tab stays, no program's window appears. Enter on two shortcuts to files
    that are gone, or on a file on a share of this PC's that doesn't exist,
    returns at once with why in the status bar. Enter on two shortcuts to
    folders made while those were missing (they say "file") opens them in
    background tabs, not in Explorer.
22. F5 held (20 repeats) while a folder loads starts one load; Backspace held
    goes up once while the folder above loads.
23. A change notice while a folder is being opened doesn't cancel the open; the
    new folder is shown.
24. A slow refresh shows "Loading…", which then goes, and what the status bar
    said comes back; F5 still says "Refreshed".
25. A program's own icon arrives after its folder is shown. In a folder of 300
    shortcuts, own icons are read for a screenful of rows and a few more;
    scrolled to the end, the last rows get theirs, about two screenfuls in all.
    A `.cur` file's row shows its type's icon without the window asking Windows
    about the type.
26. Sorting by Type puts the column in order. A click on a column header sorts
    sizes and dates largest and newest first, names and types A to Z; a second
    click turns the order round. On This PC, F2 on a drive opens no rename box,
    nor does the list's own rename; F2 and Rename there, and Rename on a drive
    or This PC in the tree, say they can't be renamed here.
27. The Bookmarks folder exists, the tree's first root, "Bookmarks"; empty, it
    keeps its arrow, and F5 lists a folder made in it.
28. Context menus can be built for This PC, a drive and a file. A shortcut's
    Open file location shows the target's folder in this tab with the target
    selected, from the list and from a bookmark. With This PC copied (an item
    with no file path), empty space offers Paste. A tab made on a file (`qoqdir
    <file>`) shows its folder with the file selected, in one read, also when a
    failed move overtakes that read. A refresh that finds a file in its
    folder's place shows that file's folder, the file selected, no filter.
    Open on a program's menu starts it in its own folder, as Enter does. A
    folder's menu has Open in new tab, which opens a background tab; a
    file's has none. The one item Create shortcut makes is selected once it
    shows up, but not when the selection changed meanwhile.
29. A file dropped (a drag played in the process) on a second tab is copied into
    its folder; while over it, that tab shows as current, and afterwards the
    real one again. With Ctrl held, a drop that could move copies at once,
    unasked (the menu of a plain drop is checked by hand). A file dropped on
    `sub` in the list goes into it, the row lit while it is over it. A drag that
    carries `sub` takes another folder's row but not `sub`'s own, a file's row
    or the test folder's tab; one that can only make shortcuts is let through,
    also over its file's folder. While a drop on `sub` would ask, the tip says
    "Copy or move to sub" with no icon; with Ctrl, Windows' own "Copy to sub";
    after the drag left, none. Over the column header the drag goes to the test
    folder, no row lit; a shortcut's row whose folder was deleted isn't lit.
30. Middle-click on a folder in the list opens a background tab there; the
    current tab stays. A click below the last row picks nothing; one on a
    file's icon or size picks that file. The header's "Name" starts at most
    8 pixels (at 100%) right of the icons, "Type" as near its column's edge.
31. Middle-click on a tree node opens a background tab there; on a program's
    bookmark it starts nothing and opens no tab. Arrowing onto a bookmark that
    says folder but leads to a file, or onto the program's bookmark, starts
    nothing, and a drag held over that bookmark reads nothing there.
32. The tree lists the drives under This PC. A drive coming or going (Windows'
    notice, sent by the test) reads This PC again and leaves the rest as it was.
33. Expanding a tree folder lists exactly its subfolders, not the hidden ones.
34. With a subfolder `one` and a shortcut `sub.lnk` in Bookmarks, the tree
    rebuilt as at the start: Bookmarks open, listing "one", then "sub".
35. Moving to the "sub" bookmark with the keyboard opens `sub`.
36. `Bookmarks\two` made shows "one", "two", "sub" by itself. Of a subfolder and
    a hidden one made in `Bookmarks\one` unseen by any watch, Left and Right
    show the new one, not the hidden. One made while `one` is read again, after
    that read listed it, shows once the read is in.
37. A 10,000-file folder loads within the target of 4.7.
38. Filtering while scrolled to the bottom shows the matches from the top.
39. Filtering and sorting 10,000 files are within the targets of 4.7, sorting
    also with all selected, which stay selected (each speed step allows twice
    its target). A folder's read comes back sorted and is not sorted again,
    unless the sort changed meanwhile: then it shows in the new order.
40. Copying 10,000 selected files to the clipboard is within the target of 4.7,
    and the clipboard holds 10,000 files. With the clipboard held open by
    another thread, Ctrl+C says so, not "copied", and Ctrl+V, Ctrl+X and
    Ctrl+Shift+C each answer within 100 ms and say why; Ctrl+V pastes nothing.
41. With three tabs (test folder, `sub`, This PC), Ctrl+S leaves one shortcut per
    tab in `Bookmarks\Tabs`, in order: an old shortcut there goes, a text file
    stays. After two tabs are closed, Ctrl+O opens `sub` and This PC after the
    test folder and shows `sub`. A tab on a folder whose name is too long for a
    shortcut's file name: Ctrl+S says the tabs can't all be saved and leaves the
    files as they were. A tab on `R&D` shows the `&`, its name where a plain one
    starts, and it and `A&B&C` and `Q&A notes` are as wide as a plain tab. With
    a file where `Bookmarks\Tabs` would be, Yes to saving at a close keeps the
    window and says why; No lets it go, Cancel keeps it. A second save while one
    writes waits for it and leaves only its own shortcuts, also behind another
    window's lock (played), but not one to another Tabs folder; a held Ctrl+S
    saves once; Ctrl+O waits for a save; a save that can't delete a read-only
    old shortcut writes nothing; Yes at a close asks the Tabs folder's server
    too; the next save removes a "7 left.lnk.new" a cut-short save left. (While
    300 shortcut saves send notices, Windows reports no other change: the test
    then makes a file each second until the list notices one.)
42. With `sub` right of the current tab, Ctrl+Shift+PgDn twice moves the current
    tab to the end, still current; Ctrl+Shift+PgUp twice moves it back.
43. In the 10,000-file folder, a scroll of 5 rows the program asks for (a tab's
    place) takes under 25 ms, not the glide's 50. Scrolled down: a file added while
    the window is minimized is listed, and restored, the list is scrolled
    where it was. Ctrl+Shift+3 shows the icons, drawn by Windows from its large
    icon list, the focused file still focused and the button showing a list;
    scrolled, a refresh keeps the place. The button goes to the details, drawn
    here again, and back; Ctrl+Shift+6 shows the details, the button a grid.
44. With three tabs, a press on the first tab that slips just into the next
    moves nothing; pressing `sub` makes it current at once, and dragging it to
    the end or the start of the bar moves it there.
45. The wheel over the tabs, down (first in four small touchpad steps), shows
    the next tab each time and stops at the last; up, back to the first. At the
    window's top edge above the first tab it switches too. With 30 tabs, a step
    onto a tab in view moves and rebuilds none, and a step past the bar's end
    scrolls only as far as that tab needs.
46. Ctrl+T from the first tab adds the new tab at the end. A worker's reply
    number broadcast with a stray pointer, or an object no worker handed over,
    does nothing; the window's own message numbers broadcast empty close,
    switch or move no tab and open no menu; replies that carry no object say
    nothing in the status bar. With one tab, a double-click on it opens none.
    Under Windows' title bar, a double-click or middle-click on the empty bar
    right of the tabs opens one on Home; a middle-click that closes the last tab
    and a second one at once where it was open none. With the tabs in the title
    bar (Windows 11, 5.1): the client area starts at the window's top; the tab
    row is as tall as the caption buttons and ends, "+" and all, where they
    start; right of the tabs the bar answers "not mine" and the window "title
    bar", a tab is the bar's own, the row's top edge sizes the window; a
    double-click there maximizes and opens no tab, a middle-click opens a tab on
    Home. In Windows' own picture of the window the current tab has the
    toolbar's gray and the bar and "+" the bar's. Maximized, the window answers
    for the caption buttons, which Windows no longer finds under the mouse:
    minimize, maximize and close at their middles, close also at the top edge
    and the corner, the title bar just left of them; restored, Windows answers
    again.
47. In the tree (a drag played in the process): This PC refuses a file, and the
    status bar's why stays after the drag leaves, goes when it moves on to a
    folder that takes it or to the list; a closed folder in Bookmarks lights
    up, opens after a moment held over, and a drop copies the file into it.
48. A drop on the bookmark to `sub` copies the file into `sub`. A drag of the
    file in `two` is refused on `two`, and one of `sub` on its bookmark, saying
    why.
49. Only the current tab's name starts with a bullet. A lone tab is 150 wide (at
    100%); with more than fit that wide, all are one narrower width ending in
    the bar; past 80, all are 80 and the bar shows its arrows. With three tabs,
    the current one has the toolbar's gray low in it and its outline's at its
    top, the next one the bar's gray (5.2).
50. A tab the control selects by itself (as assistive tools do) switches to its
    folder, like a click.
51. Windows' message for a monitor with another scaling (4/3, with the new
    place) rescales the font, the columns, the tabs, the notes' strip (as high
    as the tab row, the notes right under it) and the picked items' part of the
    status bar; the message for the old scaling restores them.
52. A file made in the 10,000-file folder while it is still read, coming from
    This PC so no watch covers it yet, shows up by itself; a read of the folder
    shown that began before the folder's last change (played) is followed by
    another.
53. A word an input method types at once goes into the filter box whole. A
    folder that fails to open leaves the shown folder's filter, also one that
    fails after taking over from another still loading.
54. With a broken `rundll32.exe` in the folder, typed `rundll32` runs Windows'
    own: no `Can't find`. A typed command is looked up and started on a worker:
    with the PATH's first folder on a server that never answers, the key press
    returns within 100 ms, its `Can't find` comes later and leaves the focus
    where it went. A name that ends as a program's and starts with `www.` is a
    web address, `http://` in front; without the `www.` it is no program. A name
    with a blank after its period is no document's.
55. A tree folder with 10,000 subfolders shows them all, the window never
    waiting half a second; nor does a tree read that takes 1.5 s (played).
56. A high-contrast theme's colours (applied directly, the user's theme
    untouched) replace the white and gray in the window, list and tree, and the
    white comes back after.
57. With `Bookmarks\one` open in the tree (showing `deep`): after `one\new` is
    made, F5 leaves Bookmarks as it was, shows "deep", "new" under `one` and
    says "Refreshed". Opening the empty `new` takes its arrow away; after
    `new\inside` is made, the Refresh button shows it under `new`.
58. Ctrl+Backspace in the address bar deletes the last word (5.3); Esc puts the
    path back and returns to the list.
59. The splitter dragged 1000 pixels past the window's right edge makes the tree
    as wide as the layout allows, never past the edge; dragged back, the old
    width. Ctrl+B in the tree hides it: the list full width and focused, Tab and
    Shift+Tab between it and the filter box; again, the tree as wide as before.
    The notes (5.12): under the tree, 190 pixels high at 100% with their strip,
    empty at the start. The line above them dragged to the window's top leaves
    the tree its least height; dragged back, theirs. The tree's colour, a pale
    line one pixel wide in each gap, and a slow drag's old and new line both
    redrawn. Typed text is in their file, UTF-8, two seconds after the last key,
    not before. Esc goes to the list; Tab from the tree to the notes and on.
    A file dragged onto them (with Shift too) leaves its path as a line and is
    answered with a copy; text is copied the same way; a right-button drop
    leaves the path with no menu; a name ending in a period keeps it. What was
    dropped is saved, and another program can read the file but not write it.
    Ctrl+M in the notes hides them (the tree in their place, the list focused);
    with the tree hidden too, Ctrl+M brings both back. Ctrl+S saves at once,
    says so and makes no `Bookmarks\Tabs`. Two lines dropped on the address bar
    leave the first there, focused, answered with a copy. Empty, the notes show
    their pale name; with a space, none. Ctrl+Enter on the second of three
    lines, `sub`'s path, opens `sub`; on a tab and quotes, nothing. The test's
    file pasted leaves its path as a line, after text on a line of its own.
    WM_ENDSESSION saves the notes before it returns. Sort A to Z, nothing
    selected, sorts all lines, numbers first, the blank one last, selects them,
    and one Undo takes it back; Sort Z to A with a selection across two lines
    sorts only those. After typing, "+" shows a new note, empty, nothing to
    undo; the strip reads 1, 2, + and the file holds the first and a page
    break at once. The current note's tab is white to the strip's foot, the
    other gray. The wheel over the strip and Ctrl+PgUp/PgDn show the note
    before and after, each with its text; Ctrl+PgDn past the last shows a new
    one, and on that one, empty, makes none and writes nothing. A note left
    empty goes when another is shown, the next moving up. Change note title
    (sent as the menu sends it) opens a box over the note's tab, with the
    focus, the title and room for 20 characters; Enter keeps "Shopping & more",
    which the tab shows in place of its number, the note's text as it was and
    the file starting `title: Shopping & more`; Esc keeps the title it had. A
    click on another tab while the box is open keeps the title typed, and that
    note, emptied, stays; blanks only bring the number back, and a note's own
    first line `title: tea` stays its text. A note shown again has its caret and first
    line in view as they were. Ctrl+Enter on a line of a second note goes there
    too. Picked items (5.13):
    files picked by Pick, one twice, make two, "2 items picked" at the status
    bar's right end, the files where they were. A Move or Copy that Windows'
    copy engine gave up (its worker's reply, played) leaves them picked. Copy
    picked items here copies both, from two folders, into the folder shown, on
    a worker; then none are picked and the part goes. Their menu's Copy here,
    opened on a folder no longer shown, copies nothing there. Move picked items
    here moves them. Through Windows' accessibility interface the notes' tabs
    read "1", "+" and the status bar "2 items picked".
60. With `Bookmarks\one` shown in the list and open in the tree, `one\later` made
    by another program shows up under `one` by itself.
61. A shortcut to `sub` made in `one` the same way shows up too, after the
    subfolders, with its own icon and no arrow.
62. With the list elsewhere, `later` deleted and `one` read again (as after a
    node menu's command): the tree shows `deep`, `new`, `sub`.
63. With a `subst` letter for `pack`, a shortcut made through it to
    `pack\target`; with the letter gone, the shortcut opens `pack\target`.
64. "Bookmark this folder" on the test folder's tab writes `Bookmarks\<name>.lnk`,
    shown in the tree. A shortcut another program makes in Bookmarks while
    another folder is shown appears in the tree and goes when deleted. Two
    folders named `logs`, the first on a server that never answers, the second
    bookmarked a second later while the first still waits: each gets its own
    shortcut (`logs (2).lnk`); a bookmark that can't be written leaves no file
    and says so. A drag held over This PC in the tree is refused: only a folder
    on this PC takes a drop.
65. The six toolbar buttons and the filter box have the tooltips and accessible
    names of 5.1. The buttons and "+" are flat: at a corner the gray behind
    them. Told by a drawing notice the mouse is over Back, the window draws it
    204, 232, 255 in a frame of 153, 209, 255, pressed all 153, 209, 255; with
    neither, Back draws itself. The empty filter box shows its funnel and no
    word; with text, no funnel. The list has a line under each row but the
    selected one, none below the last, and a darker one under its column header,
    whose names are blue-gray (5.2), drawn into a bitmap as Windows prints them
    (read under the sort arrow); with focus frames hidden, the
    focused row keeps its line. Its rows are 5 pixels (at 100%) taller than
    Windows makes them, and the tree's nodes too (rounded down to an even
    height). Its rows drawn by Qoqdir and by Windows (a switch makes Windows
    draw them, given its icons and so its own row height) are the same pixel
    for pixel: plain, selected, the list unfocused, hovered, hovered and
    selected, framed, lit by a drag, and cut with "…" in columns 40 to 85
    pixels wide; so too in a second list at 100% scaling (a window that knows
    no scaling).
66. Shown by a tab switch, This PC gets its own change watch and the folder shown
    before loses its: This PC loads once, and a file made in that folder reloads
    nothing. A drive that comes while This PC is read gets it read again; a
    switch another move overtakes still moves the watch; going up keeps a
    refresh the old watch asked for. A switch a failed move overtakes still
    shows its tab's folder, with the error, from its own read: at once if that
    read is back, else the tab waits, a refresh meanwhile reading nothing; a
    message shown meanwhile stays and the address bar is left alone; Enter there
    on a subfolder's name opens it once the folder is read (but not after Esc,
    nor once the focus went to the notes); Ctrl+` then opens the terminal in
    that folder; a read back with an error shows the tab not available at once
    (a chosen Home's at the start too); a move that lands after the switch's
    read goes on from that folder; a change that read saw is not read again in
    the move's folder; a hint of the move waits for it when that read fails
    first. A tab made on a file whose read a move overtook goes where the move
    goes. A refresh a failed move replaced is asked for again, keeping a newer
    request to select an item; one a move replaced, or a rename asks for while
    a move loads, is not read again where the move lands. A rename box opened
    while a move is out is gone when it lands, its typed name not given to the
    file; so with the saved tabs coming in after Ctrl+O, a typed path that fails
    and brings its filter back, and New folder's reply clearing the filter (its
    new folder then gets the box); with no filter to bring back, a failed typed
    path leaves the box. A rename that waits for a read opens no box once the
    address bar has the focus, or the user opened one. Enter on 400 folders
    opens 400 background tabs within a second; a folder chosen with 16 files
    opens in a background tab when another tab came up while "Open 16 files?"
    asked. A notice the old watch sent reads nothing; one from the new watch
    reads the folder. A move to the folder shown leaves what is typed in the
    address bar meanwhile; a Back to it still sets Back and Forward. A This PC
    tab left while its list is emptied keeps its selection.
67. Open in new window would start this exe on the folder, a title bar down and
    right, the same size, not maximized; Ctrl+` Windows Terminal (or cmd) in the
    folder shown, and on This PC in the home folder (checked without starting
    them; the key by hand). Windows really starts a copy of this exe under
    another name, which shows no window and says how it was started: Enter on it
    runs it in its own folder, also from a bookmark in the tree; Ctrl+`'s call
    passes on its arguments and folder. Its name typed in quotes, or with a
    space or period after it, starts nothing from the folder shown; a
    two-word shortcut to it, typed with a space after, in quotes with blanks
    round, named `v1.2 probe.lnk` (also beside a folder `v1.2`) or as a
    `file:///` address with the blank, starts it. Such a folder, or a shortcut
    to it, is not handed to Windows by name, alone, with arguments, or as the
    program of a line with codes. Ctrl+Enter on a notes line that names the
    shortcut asks first: with a no nothing runs, the status bar says so, and a
    rename box opened meanwhile closes without its new name; with a yes it runs.
    A line over 500 characters, or with U+202E, is not run; a path that can't
    be read leaves no line in the address bar; a held Ctrl+Enter's repeat goes
    nowhere. A line that is the program's path asks before it is opened; a yes
    with "Don't ask again" opens it and the next line runs unasked, but not one
    with a character that does not show. With the test folder on the PATH: the
    copy's name with a later word holding a folder runs the copy with that word,
    not a copy in a folder named after the line's first words; a word with a
    lone surrogate goes as typed; a PATH program that does not start opens no
    shortcut the whole line names; on This PC it runs in the home folder. When
    another tab comes up while a notes line asks, the line goes on from where it
    was taken: the copy runs in the test folder, a shortcut to a folder opens in
    a background tab. Codes, with 16 files made (a blank, a `-` and an `&` in
    names): a notes line with `%f` and two selected runs the copy once with each
    path, after one question that says 2 times; typed, `%N --x` runs it once
    with both names in the folder shown, asking nothing; one that would run 16
    times asks, typed too, and with a no runs nothing and stays in the address
    bar, selected; typed with U+202E it is not run, and the status bar doesn't
    name the notes; with nothing selected, `%b` runs nothing and says why; cmd is
    not given the name with the `&`. Run this line on the notes' menu goes to
    the folder on the caret's line. A copy that faults inside a DLL, in its
    window procedure, logs exception 0xC0000005 outside the exe. A DLL loaded by
    name is never taken from beside the exe. Open in Explorer and Search in
    Explorer are checked by hand.
68. After a round that fills the caches, 25 rounds of opening `sub`, going back
    and opening and closing a tab on `made` leave the process's handles within
    15, and its GDI and USER objects within 4, of before.
69. Notes in a window that hasn't got them to write (another window's hold
    played by a handle of the test's): Ctrl+S says why, so does "+", which makes
    no new note after one with text; another note shown leaves the read two and
    a half seconds after the window came to the front, which shows a change
    written then. Saved as UTF-16 there and let go, they are not taken to write
    when focused: the status bar says why and the file stays; so with UTF-8 text
    holding characters the box would change (U+2028, a bell), the file as it was
    after a change, a save and the focus gone and back. Saved as UTF-8 again,
    the focus takes them over and says so. A byte order mark is no part of them;
    CR CR LF, CR and LF are each a line end. A file of three notes shows three;
    read again with two while the third is shown, the second. Of 1000 notes "+"
    makes no 1001st; a file of 1001 is only read, its first 1000 shown; reading
    1000 and "+" hold the window well under 2 s. Locked so it can't be read, the
    file is not taken to write, saying why. Swapped for one that can't be
    written, a save opens it afresh and writes; held elsewhere too, so it can't
    be opened, a close leaves the window standing and says the notes can't be
    saved, and a rename box open then closes without its name.
70. A day's work, checked on disk: a file of 70,000 bytes and one named in other
    scripts (with an emoji), each with its own time: Ctrl+C and Ctrl+V in a
    second tab copies both with bytes and times, leaving them; Ctrl+X on the big
    copy and Ctrl+V in a third tab moves it with its bytes and time; a new name
    in other scripts with F2 and Enter renames it on disk, selected; Delete puts
    it in the Recycle Bin, whose record has its path, the delete's time and its
    size. Pastes are guarded as in 7. Picked items moved or copied keep their
    bytes and times too.
71. A drive letter for a test folder, made as subst makes one, shown in a tab: a
    typed line whose `%d` works on all of that drive asks, after "Don't ask
    again" too, and with a no runs nothing; removed, with the notice subst /d
    sends, the tab stays on it, not available, and the folder keeps its file.
72. A folder whose name ends in a blank opens from the list as itself; Delete on
    a file whose name ends in one leaves it and says why (5.4). `nul` typed
    starts nothing: the status bar can't find it.
73. A junction back to its own folder (as mklink /J makes) opens three deep as
    itself, and Enter there goes one deeper; one that leads to itself leaves the
    tab, with the error and a beep; the window waits no longer than 100 ms. A
    path over 260 characters, typed or reached with Enter, opens where Windows
    lets this program use long paths, and elsewhere leaves the tab, naming the
    folder, with a beep (3, 4.3).
74. A program another program holds with no sharing, and a file under a
    byte-range lock, are listed with their sizes, the program's own icon read
    ends, and F5 reads them again; the window waits no longer than 100 ms.
75. A file another thread writes every 10 ms for 3 s while its folder is shown
    has the folder read 3 times or more meanwhile, at most once each 400 ms of
    the writing (12 on a quiet PC); the selection stays, the window waits no
    longer than 100 ms, and the size shown at the end is the one on disk.
76. 100,000 files played into a tab on an empty folder, as a read hands them in,
    are taken in within 0.2 s; a filter finds every match and a sort of all
    selected keeps them selected, each within 1 s. The folder's own creation
    notice is let in first.
77. A status text of 70,000 characters reads back whole.
78. Last, a window thread stuck for 7 s leaves a line in the crash log naming
    where it is, with a frame in the exe; on an ARM64 PC, with Windows' own code
    only.

### 7.3 Command-line checks
Run on a copy of the exe in a temp folder. A copy that doesn't close when asked
is ended, and fails, as does one that exits with a code other than 0 or logs a
crash or a hang (in the checks' own temp folder, never the user's crash log):
- `--tab=C:\Users\Public -t="c:\users\public"` opens one window, "Public", with
  one tab. Started with no focus asked (`SW_SHOWNOACTIVATE`, as the checks start
  every window), it takes none. Closed, `qoqdir.ini` holds no tabs or paths,
  and `Bookmarks` exists next to the exe.
- No arguments: the home folder. A file opens its folder: `"%WINDIR%\win.ini"`
  gives "Windows".
- Output sent to a pipe: `--help` writes the help (version first, no line over
  72 columns), exit code 0; `-x` the error then the help, exit code 1. With no
  terminal (as from a shortcut), `-x` shows both in a box titled with the
  version, exit code 1. F1 (a key posted to the list) shows the keys help,
  pointing to `qoqdir --help`. Printing in a terminal is checked by hand.
- The window shows within 2 s of the start, twice 4.7's 1 s (not the copy's
  first start, which a virus scanner reads first).
- A damaged `qoqdir.ini` (a place far off any screen, a column width below
  zero or of zero) gives the defaults for those; a width far over any screen's, at a
  place only it reaches a screen from, still opens on a monitor.
- Started with a place and size (as Open in new window starts one), it opens
  there, not at the saved place. Started with no focus over `Maximized=1`, it
  keeps that as it closes.
- Closed with the tree shown it saves `TreeShown=1`; with `TreeShown=0` it
  starts without the tree and saves that again. With three notes and
  `NotesPage=2` it starts on the second note and keeps `NotesPage=2`. It saves
  `AskNotes=1` at first and keeps `AskNotes=0`, and writes neither over one
  written while it was open. With `IconView=1` the list starts with its icons,
  and keeps `IconView=1` and the column widths it was given.
- Every setting comes back: in four states (details or icons, the tree and the
  notes shown or hidden, `Maximized=1`, the second of two notes, hidden files
  shown, a Home chosen in a UTF-16 file, each sort column) the window starts
  as the file says (place, tree, notes, view, rows, sort arrow, column widths)
  and its close saves every value again, a pixel of rounding aside.
- With no `qoqdir.ini` or an empty one, and no notes file or an empty one, it
  starts with the defaults: details, the tree, the notes empty to write with
  their strip. An empty folder shows "0 items", `"This PC"` This PC. With Home
  on a server that never answers it shows at once and answers, with no count
  yet, then the user folder in its place, saying why.
- The first window has the notes to write (5.12), a second only to read,
  showing their file. Brought to the front (by the message a window then gets:
  nothing takes the focus) before the first saved a change, the second shows
  it once saved, and is not made the active window by that. The first closed
  as the second comes to the front, the second takes the notes over without
  coming to the front again. Notes saved as UTF-16 are only shown, and the file
  is as it was after a change by a message and the close. A change made just
  before the close is saved at once as it closes.
- A command typed just before the window closes (posted once the list shows
  the folder) is still looked for: along a PATH whose first folder is on a
  server that never answers (one of `192.0.2.100` to `.254`, at random, none
  the self-test asks), the window goes at once and the process stays until the
  lookup is done, then exits with 0 (4.9).
- From a folder it can't write to (as Program Files), it runs, closes with no
  error box and exit code 0, and writes nothing there.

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
On every push, GitHub builds Qoqdir and runs 7.1 to 7.4 on its newest Windows, on
Windows Server 2022 (Windows 10's line) and on Windows 11 on ARM (the x64 exe),
with the GCC that builds the releases and with MSYS2's current GCC
(`docs/BUILDING.md`, section 6).

By hand, after a big change and before a release (`docs/BUILDING.md`, section 3):
- Coverage: a gcov build runs the unit tests, the command-line checks and the
  self-test; lines none ran are read for a rule a test could check. 2026-12-11:
  91% of the shipped code ran; the rest were menus, dialogs, the mouse, other
  programs' windows (7.2 may not show them), the crash handlers and COM methods
  Windows requires.
- AddressSanitizer and UBSan: the unit tests, the command-line checks and the
  self-test built by clang with them. 2026-12-11: nothing found. Checks that
  fail there by design: the unit test that reads past a vector's end (twice),
  the sorts of 10,000 and 100,000 files (too slow there), the fault inside a
  DLL (taken before the crash log), and the command-line check with a server
  that never answers first on the PATH (the sanitizer's runtime ends it with
  0xC00000BE).
- Warnings: 24 more of GCC's, and its static analyzer (-fanalyzer), 2026-12-11:
  no bug; the 18 that gave no warning are on (CMakeLists.txt), and the
  analyzer's 14 were all about library code it misreads.
- Repeated runs: every check 20 times in a row, the last five with half the
  cores kept busy. 2026-12-03: all 20 passed.
- Leak run: the self-test with `QOQDIR_SOAK_MINUTES=60` adds an hour of
  scenario 68's rounds (with the filter typed and cleared, every tenth round
  through System32), logging what the process holds each minute. From the
  fifth minute on, handles may grow by 50 at most, GDI and USER objects by 20,
  private memory by 16 MB. 2026-12-03: handles and objects level; private
  memory 14 to 21 MB, all of it Windows' own work for System32, Qoqdir's heap
  level.
- Release: the zip is the one the release workflow builds on GitHub from the
  version's tag (`scripts\release.ps1`) and attests; its SHA-256 goes in the
  release notes and a file beside it; Defender finds nothing in it.
- Breaks on purpose: each rule of section 4, and what keeps data safe in 5.8,
  5.12 and 5.13, broken in a copy by one small change (a worker's job on the
  window thread, a check or wait left out, a limit raised), every check run on
  each. 2026-12-04: 99 of 120 caught; 18 of the rest then got checks of their
  own, each seen failing. Left: a speed step allows twice its target (a read
  slowed from 0.1 to 1.6 s passes); the tree's inserts all at once (90 ms here,
  with no antivirus hooking them); picked items' Move or Copy on the window
  thread (its check would need Windows' box). Breaks that would open a menu or
  box on the desktop are in 7.6.
- Daily use and hostile cases (7.2, 70 to 76): each step seen failing on a break
  of what it guards (2026-12-05: 25 of 26 by their own step). Real writes come
  as a few notices a second, so the played burst (10) is what catches a read
  at every notice.

### 7.6 By hand, before a release
What no test may do: it needs the screen, the keyboard and people. Note what
goes wrong, with the step:
1. People: three who use Explorer, one at a time, unhelped, each doing five tasks
   in a demo folder: open a folder by typing its path; find a file among hundreds
   by typing part of its name; copy two files into another tab's folder;
   bookmark a folder and open it from the tree; save the tabs, close, start and
   open them again. A task two of the three get wrong is a finding.
2. Narrator (Ctrl+Win+Enter): Tab and Shift+Tab go through the address bar, the
   filter box, the tree, the notes and the list, each saying what it is; the
   buttons and the filter box are read with their keys ("Back (Alt+Left)"); in
   the list, the focused item's name.
3. High contrast (Left Alt+Left Shift+Print Screen), turned on while Qoqdir runs:
   its colours replace the gray at once, and the selected row, the focus, the
   toolbar's icons, the tab bars and their current tabs, and the lines all show.
   On Windows 11 the tabs leave the title bar, and come back when it goes.
4. 200% scaling set while it runs, then 100%: fonts, icons, rows and columns
   follow, nothing cut off or blurred.
5. Two monitors at 100% and 150%: dragged across and back, the window redraws
   sharp at each scale. Closed on the second and started again, it opens there;
   with that monitor gone, on one that is there.
6. Picked items (5.13): two files picked in two folders show "2 items picked"; a
   click on it gives Move here, Copy here and Clear picked items, and Move here
   puts both into the folder shown and the part goes. The folder's empty-space
   menu has Move, Copy and Clear picked items only while some are picked.
7. The focus back: in the filter box, another window clicked and then Qoqdir's,
   the focus is in the filter box again (4.6).
8. 10,000 files: all selected, the right-click menu, a drag and Delete each come
   within a few seconds (4.7). Shift+Delete on a few asks with Windows' box first
   (4.8).
9. Undo: a file renamed, copied and deleted in Qoqdir; Ctrl+Z in Explorer takes
   each back, the last first (5.8).
10. A file dragged onto the notes with the right button leaves its path and
    opens no menu (5.12).
11. A file another program holds (a document open in Word): Delete and a new
    name bring Windows' "File In Use"; Cancel leaves it, and Qoqdir answers all
    the while (4.1, 4.8).
12. A file no program is set for (`README`): Enter brings Windows' "How do you
    want to open this?"; Qoqdir answers while it is up (4.1).
13. A junction (`mklink /J`) deleted goes to the Recycle Bin alone: its target
    keeps all its files (4.8).
14. The selection box (5.4): pressed below the last row, or on a row's date,
    type or size, and dragged, Windows' box picks what it touches, starting
    where pressed; Ctrl adds. A click on a date, type or size picks that row,
    Ctrl and Shift as on a name; a drag from a name drags the file.
15. Home (5.1): its menu has "Make this folder Home", greyed on This PC, and
    "Reset Home to user folder", greyed until another is chosen. A folder with a
    Chinese name made Home opens at the next start, and `qoqdir.ini`, now
    UTF-16, keeps its other values; that folder renamed, the next start opens
    the user folder and says why.
16. The notes' menu (5.12): Run this line, greyed on an empty note only, does
    what Ctrl+Enter does. It ends with Sort A to Z and Sort Z to A, greyed on an
    empty note and in a second window; on a few lines picked with the mouse,
    each sorts them and Ctrl+Z takes it back.
17. The tabs in the title bar (Windows 11, 5.1): a drag on the row's empty part
    moves the window, a double-click maximizes and restores it, a right-click
    gives the window's menu, the top edge and corners size it. The caption
    buttons light up, maximize shows the snap layouts, and each does its work.
    Maximized, the tabs are whole at the screen's top and a hidden taskbar still
    comes up. On a monitor of other scaling the row is as tall as its caption
    buttons.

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
