# Qoqdir

A small, fast file explorer for Windows 10 and 11, with tabs, a folder tree and
a detail list. A slow disk or a dead server never freezes its window. It is made
to be started from Windows Terminal.

It is one portable exe of about 700 KB, written in C++ and plain Win32: no
runtime, no installer, and no network code (no updates, no telemetry).

![The Qoqdir window: tabs, a folder tree with bookmarks and the notes under it, and the file list with two files selected](docs/screenshot.png)

[Download](#download) | [Why it exists](#why-it-exists) | [See it work](#see-it-work) | [Keys](#keys) | [Build](#build)

## Why it exists

Explorer is on every Windows PC, and it makes you wait:

- A network folder on a server that is off can freeze it for 20 to 60 seconds.
- A sleeping disk freezes it until the disk wakes up.
- An icon handler that another program installed can hang it.
- Typing in its list only jumps to a name, so finding a file in a big folder
  needs a search.

Qoqdir keeps what Windows does well and replaces the window around it. Copy,
move, delete, rename, right-click menus, Properties, icons and undo all come from
Windows itself, so they work as in Explorer, with the same keys. Everything that
can be slow runs in the background, so a key press or a click works at once,
whatever a disk or a server is doing.

The idea of tabs, a folder tree and a fast detail list comes from CubicExplorer.
Qoqdir is a new and much smaller program.

## See it work

The pictures show a demo folder. The pointer and the drag's tip are drawn in,
because a picture of a window doesn't show them.

### The mouse wheel flips through the tabs

Turn the wheel over the tab bar to go from tab to tab. A touchpad's small steps
add up to one. Each tab comes back with its own selection, focus and scroll
position.

![The mouse wheel turned over the tab bar: each step shows the next tab and its folder, then back again](docs/wheel-tabs.gif)

Middle-click a folder to open it in a background tab. "+" and Ctrl+T open a new
tab on your Home folder, as in Explorer. Drag a tab to move it. On Windows 11
the tabs sit in the title bar, as in Explorer: drag the empty part of their row
to move the window, or double-click it to maximize.

### Typing filters the list

Start typing, and the list shows only the names that match. In a folder of
10,000 files this takes well under a tenth of a second per key. Patterns work
too, several at once: `*.pdf; *.mp4`. A word from an input method goes in whole.
Esc shows all files again.

![Typing tom narrows 30 files to 7, Esc shows all again, and the patterns for pdf and mp4 files leave 3](docs/filter.gif)

### Files drop where you point

While you drag files:

- a folder's row lights up and takes the drop;
- a tab shows as the current one while the files are over it, and takes them;
- a folder or a bookmark in the tree takes them too, and a closed folder opens
  when you hold the drag over it.

![Files dragged over the folder plans, the tab photos and the bookmark invoices: each lights up, and the tip names it](docs/drop.gif)

Nothing moves by accident. A plain drop that could move files asks first, with
Windows' own menu. Files dropped back on the folder they are in do nothing,
wherever the drag comes from.

### A tab keeps its folder

When a drive is pulled out or a server goes off, the tab stays on that folder.
The list is empty, and the status bar says why. F5 tries again. Your tabs don't
jump to another folder, and no box pops up.

![A tab on a drive that was pulled: the list is empty, and the status bar says the folder is not available and that F5 tries again](docs/not-available.png)

### Bookmarks and saved tabs are plain shortcuts

Both are shortcuts in a folder next to the exe, so there is no database to lose.
Rename them, group them in subfolders, copy them. Ctrl+S saves your tabs and
Ctrl+O opens them again. On a flash drive they keep working when the drive gets
another letter.

![After Ctrl+S, the tree shows Bookmarks, then Tabs, with the shortcuts 1 garden, 2 photos, 3 invoices and 4 Bach, cello suites](docs/saved-tabs.png)

## More that you may not have seen

- The window never waits. Folders, tree nodes, icons and file types are read in
  the background. Enter on a dead network path comes back in milliseconds. A
  folder you pick while another is still loading takes over from it. Holding F5
  on a slow share starts one read, not many. (`docs/SPEC.md` 4.1 names the few
  narrow cases where it can still wait.)
- It works with the terminal. `qoqdir .` opens the folder you are in, and
  `qoqdir report.pdf` opens the file's folder with the file selected. Ctrl+`
  opens a terminal in the folder shown. The address bar runs commands too, and a
  program named without a folder is never a stranger's file of that name in the
  folder shown.
- It stays out of the way. Changes made by other programs show up by themselves
  within about half a second, and your selection and scroll position stay.
  Folders always open in Qoqdir, even through shortcuts, never in an Explorer
  window. Errors go to the status bar, not to a box you have to click.
- A hang names its cause. When the window doesn't answer for 5 seconds, Qoqdir
  logs where it is stuck (often inside another program's shell extension), and
  then goes on.
- It gathers files from several folders. Right-click files and choose Pick, in
  as many folders as you like, or drop them onto the status bar; its right end
  then says "3 items picked". Go to the target folder once and drag that text
  into it, or right-click its empty space: Move picked items here. Picking
  copies nothing; it only remembers where the files are.
- It leaves nothing behind. Everything it writes is next to the exe, except a
  crash log. So it runs from a flash drive, and puts nothing in the registry or
  in AppData.

How fast, on an ordinary laptop with an SSD:

- A folder of 10,000 files loads in under 0.1 s and sorts in about 10 ms.
- System32's 5,000 items are on screen 0.1 to 0.2 s after the start, with about
  30 MB of memory in use.

Every change must pass a self-test of about 610 steps. It drives the real
program from inside, and has speed limits among its steps.

Left out on purpose, to keep it small: thumbnails, previews, search across
subfolders, dark mode, archive browsing, dual panes and plugins. For thumbnails
and search, the right-click menu has Open in Explorer and Search in Explorer.

## Download

Get `qoqdir-<version>.zip` from the [Releases](../../releases) page. Unzip it
into a folder you can write to, because settings, notes and Bookmarks are saved
next to the exe (so not in Program Files). Then run `qoqdir.exe`. It needs
Windows 10 or 11, x64.

The exe isn't signed, so the first start may show "Windows protected your PC".
Choose More info, then Run anyway. Each release lists the zip's SHA-256, and
`Get-FileHash` on the zip you got should show the same.

## Command line

```
qoqdir [options] [folder ...]

  {folder}           open the folder in a tab (qoqdir . works too)
  {file}             open its folder, with the file selected
  --tab="{folder}"   the same: --tab="D:\logs"
  -t="{folder}"      short for --tab=: -t="D:\logs" -t="C:\My Files"
  -h, --help, -?     print the help: options, examples, notes for scripts
```

- Each folder opens once, and the first one is shown. With no folders you get
  your Home folder: your user folder, unless you chose another (right-click the
  Home button).
- `D:` means `D:\`.
- A file opens its folder with the file selected, as `explorer /select,` does.
- A folder that can't be opened yet, like a network drive that isn't connected,
  still gets its tab.
- Everything after `-t=` or `--tab=` is the folder, even a name that starts with
  `-`.
- Quote the folder after `-t=`. PowerShell reads an unquoted `-t=` as a switch
  of its own, and splits `-t=my.folder` at the dot. `--tab=` works without
  quotes in cmd, PowerShell and Git Bash (Git Bash leaves `~` as it is, so write
  `"$HOME"`).
- Don't end a quoted folder with `\`: cmd and Windows PowerShell 5.1 read `\"`
  as a quote.
- Put `qoqdir.exe` in a folder on your PATH to type just `qoqdir`.

## Getting around

The tree on the left starts with Bookmarks, then your Desktop, Downloads,
Documents, Pictures, Music and Videos, then This PC with the drives. (This PC
shows each drive's free space in the Type column.) Click a folder to open it in
the current tab, middle-click it for a new background tab, or right-click it for
Windows' own menu.

The address bar (Ctrl+L) takes more than a path:

- A folder path opens here. `D:` means `D:\`. `%USERPROFILE%`, forward slashes,
  `..` and the name of a subfolder of the current folder work too.
- A file path opens the file, as a double-click would. The tab stays where it
  is.
- Anything else runs as a command in the current folder, the way the Run box
  (Win+R) runs it: `cmd` opens a terminal there, `notepad notes.txt` opens that
  file, and a web address opens the browser. `%VARIABLES%` are expanded. A
  program named without a folder (`cmd`, `code`) is the one on your PATH, never
  a file of that name in the current folder.
- A path that doesn't work stays selected in the box, so you can fix it. Esc
  puts the current path back.

Filtering: just start typing. The text goes into the filter box, and the list
shows the names that contain it, ignoring case. With `*` or `?` it is a pattern,
and `;` separates several: `*.jpg; *.png`. Esc shows all again. Going to another
folder clears the filter; refreshing keeps it.

Sorting: folders come before files, and numbers in names sort as numbers
(`file2` before `file10`). A click on a column header sorts by it.

Opening: a shortcut (`.lnk`) to a folder opens that folder in the tab. Other
shortcuts, `.url` links and files are opened by Windows.

## Bookmarks

Keep shortcuts to the folders you use often in the `Bookmarks` folder next to
`qoqdir.exe`. Qoqdir makes the folder if it is missing, and shows it at the top
of the tree.

- To add a bookmark, right-click a tab and choose Bookmark this folder,
  Alt+drag a folder into Bookmarks, or copy a folder and use Paste shortcut
  there.
- Rename or delete bookmarks like any file. Subfolders group them, and open in
  the tree too.
- On a flash drive they keep working when the drive gets another letter: a
  shortcut made on the same drive also remembers the way from itself to its
  target.

Tabs aren't saved by themselves:

- Ctrl+S (or "Save tabs" on a tab's right-click menu) saves them as shortcuts in
  `Bookmarks\Tabs`, replacing the ones there.
- Ctrl+O ("Open saved tabs") opens them again, after the tabs you have open.
- To keep a set, rename that folder.
- Closing a window with four or more tabs open asks whether to save them first.

## Notes

Under the tree is a plain text board for whatever you want to keep at hand.

- Type in it, or drag things onto it. Text from another program lands where you
  drop it. Files or folders, from the list or from Explorer, leave their full
  paths, one per line, and so do copied files pasted into it.
- Every drag is a copy: the text stays where it came from, and the files stay
  where they are.
- A path in the notes is only text, but it is one key away: Ctrl+Enter on a line
  does what typing that line in the address bar does, so a folder opens and a
  command runs. You can also drag a line onto the address bar and press Enter.
- Right-click and choose Sort A to Z or Sort Z to A to sort the selected lines,
  or the whole note when nothing is selected. Lines are sorted as Excel sorts
  a column: numbers first, by value (`1,234`, `50%` and `$5` too), then text
  in the order Excel uses, and blank lines last. Ctrl+Z undoes a sort.
- Ctrl+M hides the notes and shows them again. Drag the line above them to
  change their height.
- Keep several notes. The tabs over the notes switch between them: click one,
  or turn the mouse wheel over them. Each tab is named by its note's first
  line, so write a title there; a note without text shows its number. "+"
  starts a new note, and Ctrl+PgUp and Ctrl+PgDn switch too. Each note keeps
  your place in it, a note you leave empty goes away, and Qoqdir opens on the
  note you had open.

Saving:

- The text is kept in `qoqdir-notes.txt` next to `qoqdir.exe`, all notes in
  that one file with a page break between them. It is saved by itself two
  seconds after you stop typing, and when you switch notes. Ctrl+S in the
  notes saves it at once (and not the tabs).
- With several Qoqdir windows open, the first one writes the notes and the others
  show them to read only, so no window writes over another's text. When the
  first one is closed, another takes the notes over.
- A notes file that another editor saved in an encoding other than UTF-8 is shown
  to read only, and left as it is.
- If the notes can't be saved, the window stays open the first time you close
  it, and says so.

The notes can hold text you did not type yourself: something dragged or pasted
in, or written into the file by another program. So:

- Before Ctrl+Enter runs a command or opens a file, Qoqdir shows the line and
  asks. Going to a folder asks nothing.
- "Don't ask again" in that box turns the question off, and `AskNotes=1` in
  `qoqdir.ini` turns it back on.
- A line that the box can't show as it is never runs: one of over 500
  characters, or one with a character that does not show.

### Variables in the notes

Set a path or a number once, and use it in many lines. Variables are set in one
block, in any note, one per line, between a line `set on` and a line `set off`:

    set on
    path proj = D:\my work
    path backup = E:\backup
    number tries = 3
    name host = server01
    set off

In a line that starts with the word `use`, every `{name}` is filled in:

    use {proj}\src
    use robocopy {proj} {backup} /MIR /R:{tries}
    use ping -n {tries} {host}

Ctrl+Enter on the first line opens `D:\my work\src`. On the second it runs
`robocopy "D:\my work" E:\backup /MIR /R:3`. Typed in the address bar, such a
line does the same. The rules are strict, so that a value is never more than it
says:

- A `number` is digits, with one period at most. A `name` is letters, digits
  and `_ - .`. A `path` is a full path as Windows writes it: `D:\my work`,
  `\\server\share\dir`, `E:\`. No value is empty or holds a quote.
- If one line of the block is wrong, a name is set twice, or `set off` is
  missing, no variable is set. The status bar says what is wrong when a line
  asks for a variable. Ctrl+Enter on a line of the block checks the block: it
  says "4 variables set", or what is wrong.
- In a `use` line every `{name}` must be set. If one isn't, the line stops and
  says which. A line without `use` that holds a set variable stops too, and asks
  for the word.
- A value stays one word of the command: a word with a blank in it gets quotes.
  Quotes of your own go round a whole word, `"{proj}\my file.txt"`.
- A variable never names the program. When the first word holds one, the line
  is a path: it opens a folder or a file, and runs no command.
- A shell reads its arguments as commands. So cmd, PowerShell, Windows Terminal
  and `.bat`, `.cmd` and `.ps1` files get a value only when it is letters,
  digits and `\ . _ - :`, and bash, sh and wsl only without the `\`.
- The question before a line runs shows the line with the values in. When a
  value makes the command work on a whole drive, a whole share or your whole
  home folder (`use robocopy {proj} {usb} /MIR`, with `usb` set to `E:\`),
  Qoqdir asks even after "Don't ask again", and Enter there means no.

## Keys

| Keys | Action |
|---|---|
| Ctrl+T / Ctrl+W | new tab (on Home) / close tab |
| Ctrl+S / Ctrl+O | save the tabs / open the saved tabs |
| Ctrl+Tab, Ctrl+Shift+Tab, Ctrl+1 to 9 | switch tab |
| Ctrl+Shift+PgUp / PgDn | move the tab left / right |
| Ctrl+L, Alt+D, F4 | address bar |
| Ctrl+F, F3 | filter box (or just start typing in the list) |
| F5, Ctrl+R | refresh the list and the tree (or the Refresh button) |
| Ctrl+H | show or hide hidden files |
| Ctrl+B | show or hide the folder tree |
| Ctrl+M | show or hide the notes |
| Ctrl+Enter in the notes | go to the caret's line: open the folder or run the command |
| Ctrl+S in the notes | save the notes now |
| Ctrl+PgUp / PgDn in the notes | the note before / after |
| Ctrl+` | a terminal in the folder (Windows Terminal, or cmd without it) |
| Alt+Left / Alt+Right / Alt+Up | back / forward / up |
| Alt+Home | the Home folder (right-click the Home button to choose it) |
| Tab, Shift+Tab | move between the address bar, filter, tree, notes and list |
| Enter / Ctrl+Enter | open / open in a background tab |
| Backspace | up |
| Delete / Shift+Delete | recycle / delete for good |
| F2 | rename |
| Ctrl+Shift+N | new folder |
| Ctrl+A | select all |
| Ctrl+C / Ctrl+X / Ctrl+V | copy / cut / paste |
| Ctrl+Shift+C | copy as path (of the folder when nothing is selected) |
| Alt+Enter | properties (of the folder when nothing is selected) |
| Esc | clear the filter |
| Ctrl+Backspace | delete the word before the cursor (address bar, filter) |
| F1 | the main keys |

With the mouse:

- The mouse's back and forward buttons go back and forward.
- Middle-click a folder to open it in a background tab. "+" opens a new tab on
  Home (on Windows 10, so does a double-click on the empty part of the tab
  bar). New tabs always go at the end.
- Drag a tab along the bar to move it. Turn the mouse wheel over the tabs to
  switch between them.
- A tab's right-click menu also has Duplicate tab and Close other tabs.

Dropping files:

- Drop files on the list or on a folder in it, on a tab, or on a folder or
  bookmark in the tree, to copy or move them there.
- A plain drop that could move them asks first, with Windows' own menu (Copy
  here, Move here, Create shortcuts here), so nothing moves by accident. Hold
  Ctrl to copy, Shift to move or Alt to make shortcuts, without the question.
- A closed folder in the tree opens when you hold the drag over it.
- The tree, and the folders in the list, take drops on local drives only.

Right-click menus:

- On files: Windows' full context menu, so Send to, Open with and the entries of
  other programs are all there.
- On the empty space: Open in new window, which opens the folder in a second
  Qoqdir window. For what Qoqdir doesn't do, thumbnails and searching inside
  subfolders, the same menu has Open in Explorer and Search in Explorer, which
  open that folder there.

Undo: Qoqdir has no undo of its own, since Windows keeps one undo list for all
programs. To take back a rename, move, copy or delete done in Qoqdir, click the
desktop (or an Explorer window) and press Ctrl+Z. A Shift+Delete can't be undone.

## Files it writes

Next to `qoqdir.exe`:

- `qoqdir.ini`: the window's place and size, the tree and column widths, the
  notes' height and the note shown, the sort order, whether the tree, the notes
  and hidden files are shown, whether a notes line asks before it runs, and
  the Home folder if you chose one. Never tabs or other paths.
- `qoqdir-notes.txt`: the text of the notes.
- the `Bookmarks` folder.

Nothing goes in the registry or AppData. The only other file is
`%TEMP%\qoqdir-crash.log`, written if the program stops on a bug or hangs.

## Bugs

If Qoqdir stops on a bug or hangs, the last line of `%TEMP%\qoqdir-crash.log`
says what happened or where it was stuck. Please open an issue with that line
(it holds the Qoqdir version) and your Windows version.

## Build

Windows 10 or 11, x64. One download holds the compiler and the build tools.
Nothing gets installed, and no admin rights are needed.

1. Get the compiler: MinGW-w64 GCC 13.2 from winlibs, with CMake and Ninja
   inside. The file is
   `winlibs-x86_64-posix-seh-gcc-13.2.0-mingw-w64ucrt-11.0.1-r8.zip` (216 MB,
   or the `.7z` at 94 MB), from
   https://github.com/brechtsanders/winlibs_mingw/releases/tag/13.2.0posix-18.1.5-11.0.1-ucrt-r8.
   On https://winlibs.com/ it is the Win64 link "without LLVM/Clang/LLD/LLDB"
   under GCC 13.2.0, UCRT, release 8.
2. Unpack it. The archive holds one folder, `mingw64`. Put that folder in
   `%LOCALAPPDATA%\Programs`, so that
   `%LOCALAPPDATA%\Programs\mingw64\bin\g++.exe` exists.
3. Build. In PowerShell, in this folder:

```powershell
$env:PATH = "$env:LOCALAPPDATA\Programs\mingw64\bin;" + $env:PATH
cmake -S . -B build -G Ninja
cmake --build build
```

The result is `build\qoqdir.exe`, one statically linked file. To remove the
compiler later, delete its folder.

- Without CMake and Ninja, `windres` and `g++` alone build it; both come with
  any MinGW-w64 GCC. `docs/BUILDING.md` section 2 has the commands, under "With
  GCC alone".
- `%LOCALAPPDATA%` is `C:\Users\<you>\AppData\Local`. The compiler can go in
  another folder that only you can write to and whose path has no spaces; then
  write that folder's `bin` in the PATH line instead.
- `docs/BUILDING.md` has the tests, `scripts\build.ps1` (which builds and checks
  it) and the release steps. GitHub Actions builds and checks it on every push
  (`.github/workflows/build.yml`).

## Source

- `src/` the program, `res/` its manifest and icon
- `tests/` the unit tests and the check scripts (the exe, the command line, and
  the self-test with its popup watch)
- `scripts/` `build.ps1` builds and checks it, `release.ps1` makes a release
  (both scripts find the tools through `find-tools.ps1`), `make-icon.ps1` draws
  the icon
- `docs/` `BUILDING.md` (tools, building, testing, releases), `DEVELOPING.md`
  (notes for working on the code) and `SPEC.md` (what Qoqdir must do and
  how it must behave)

## License

MIT, see `LICENSE`. The exe also contains parts of MinGW-w64's runtime, whose
license is in the zip's `THIRD-PARTY-NOTICES.txt` (here, in the top folder).
