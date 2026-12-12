# Qoqdir

A small file explorer for Windows 10 and 11: tabs, a folder tree, a detail
list. One portable exe of about 400 KB, C++ and plain Win32, no installer, no
network code.

![The Qoqdir window: tabs, a folder tree with bookmarks and the notes under it, and the file list with two files selected](docs/screenshot.png)

## Why

Explorer freezes. A network folder on a server that's off hangs it for 20 to
60 seconds, a sleeping disk hangs it until the disk spins up, and another
program's icon handler can hang it too. And typing in its list only jumps to a
name.

Qoqdir reads folders, icons and file types on worker threads, so the window
never waits on a disk or a server. Copy, move, delete, rename, the right-click
menus, Properties and undo are still Windows' own, so they work as in
Explorer.

The layout (tabs, tree, fast detail list) is borrowed from CubicExplorer.

## What it does

- Typing in the list filters it. `*.pdf; *.mp4` works too. Esc clears it.

  ![Typing tom narrows 30 files to 7, Esc shows all again, and the patterns for pdf and mp4 files leave 3](docs/filter.gif)

- The mouse wheel over the tab bar switches tabs. Middle-click a folder to
  open it in a background tab. On Windows 11 the tabs sit in the title bar.

  ![The mouse wheel turned over the tab bar: each step shows the next tab and its folder, then back again](docs/wheel-tabs.gif)

- Drops go where you point: a folder row, a tab, a folder or bookmark in the
  tree. A plain drop that could move files asks first, with Windows' menu.

  ![Files dragged over the folder plans, the tab photos and the bookmark invoices: each lights up, and the tip names it](docs/drop.gif)

  Network folders are careful about drops, so a slip of the mouse can't move
  files onto a server: folders in the tree and folder rows in the list only
  take drops on local drives. A network folder takes a drop only when it's the
  folder shown (or its tab), and only once its server has answered.

- A tab on a drive that's gone stays where it was, with an empty list and the
  reason in the status bar. F5 tries again. No popups.

  ![A tab on a drive that was pulled: the list is empty, and the status bar says the folder is not available and that F5 tries again](docs/not-available.png)

- Bookmarks and saved tabs are plain shortcuts in a folder next to the exe.
  Ctrl+S saves the open tabs, Ctrl+O opens them again.

  ![After Ctrl+S, the tree shows Bookmarks, then Tabs, with the shortcuts 1 garden, 2 photos, 3 invoices and 4 Bach, cello suites](docs/saved-tabs.png)

- Details or icons: Ctrl+Shift+6 / Ctrl+Shift+3, or the button beside
  "…" at the toolbar's right end. "…" lists what has no button, with its key.

  ![The photos folder as large icons, the first one selected](docs/icons.png)

- Notes under the tree for paths and commands, in several notes with their own
  titles. Ctrl+Enter runs a line, and `%n`, `%f` and friends fill in the
  selected files (see [Notes](#notes)).

  ![The notes made taller, the note titled Commands shown with an ffmpeg line and a 7z line, two files selected in the list](docs/notes.png)

- `qoqdir .` from a terminal opens the folder you're in; Ctrl+` opens a
  terminal in the folder shown. The address bar runs commands like Win+R.
- A Home button (Alt+Home) for the folder you go back to most; right-click it
  to choose which.
- Pick files in several folders, then move or copy them all at once.
- Changes from other programs show up within about half a second.
- Everything it writes stays next to the exe, so it runs from a USB stick.
  Nothing in the registry or AppData.

Speed, on a normal laptop with an SSD: a folder of 10,000 files loads in under
0.1 s; System32 is on screen 0.1 to 0.2 s after start, using about 30 MB.

Not included, on purpose: thumbnails, previews, search across subfolders, dark
mode, archives, dual panes, plugins. The right-click menu has Open in Explorer
and Search in Explorer for those.

## Download

Get `qoqdir-<version>.zip` from [Releases](../../releases), unzip it somewhere
you can write to (not Program Files: settings and notes are saved next to the
exe), and run `qoqdir.exe`. Windows 10 or 11, x64.

The exe isn't signed, so Windows may say "Windows protected your PC" the first
time: More info, Run anyway. Each release lists the zip's SHA-256.

## Command line

```
qoqdir [options] [folder ...]

  {folder}           open the folder in a tab (qoqdir . works too)
  {file}             open its folder, with the file selected
  --tab="{folder}"   the same: --tab="D:\logs"
  -t="{folder}"      short for --tab=: -t="D:\logs" -t="C:\My Files"
  -h, --help, -?     print the help
```

With no folder it opens your Home folder (your user folder, or another one you
set by right-clicking the Home button). In PowerShell, quote the folder after
`-t=`. `qoqdir --help` has the details.

## Using it

The tree starts with Bookmarks, your user folders, then This PC. Click a folder
to open it here, middle-click for a new tab, right-click for Windows' menu.

The address bar (Ctrl+L) takes a folder, a file (opens it) or a command, run in
the current folder the way Win+R runs it. A program named without a folder is
always the one on your PATH, never a file of that name in the folder.

Folders sort before files, and numbers in names sort by value (`file2` before
`file10`).

Bookmarks: shortcuts in the `Bookmarks` folder next to `qoqdir.exe`. Add one
from a tab's right-click menu (Bookmark this folder) or by Alt+dragging a
folder onto Bookmarks. Subfolders group them. Saved tabs go to
`Bookmarks\Tabs`; rename that folder to keep a set. Closing a window with four
or more tabs asks whether to save them.

Undo: Windows keeps one undo list for all programs, so to undo a rename, move
or delete, click the desktop and press Ctrl+Z.

## Notes

A plain text box under the tree. Drag files onto it to get their paths. Keep
several notes; the tabs above switch between them, and Change note title on
the right-click menu names one. Sort A to Z / Z to A sorts lines. Ctrl+M hides
the notes.

Ctrl+Enter on a line does what typing it in the address bar does: a folder
opens, a command runs. Before running a command or opening a file Qoqdir asks,
since text in the notes may have been pasted in or written by another program.
"Don't ask again" turns that off (`AskNotes=1` in `qoqdir.ini` turns it back
on).

The notes are saved to `qoqdir-notes.txt` two seconds after you stop typing,
with a page break between notes. With several windows open, the first one
writes them and the others only read.

A command can use the files selected in the list:

| Code | Becomes |
|---|---|
| `%f` | each selected file's full path, running once per file |
| `%F` | all the full paths, in one run |
| `%n` | each name (relative to the folder shown), once per file |
| `%N` | all the names, in one run |
| `%b` | each name without its extension, once per file |
| `%d` | the folder shown |
| `%%` | a percent sign |

    ffmpeg -i %n %b.mp4
    7z a backup.7z %F

Names with blanks get quotes. A line that would run more than 15 times asks
first, and so does one that would work on a whole drive or your home folder,
even after "Don't ask again". cmd, PowerShell, bash and `.bat` files only get
plain names, since a shell would read the rest as commands.

## Keys

| Keys | Action |
|---|---|
| Ctrl+T / Ctrl+W | new tab (on Home) / close tab |
| Ctrl+S / Ctrl+O | save the tabs / open the saved tabs |
| Ctrl+Tab, Ctrl+Shift+Tab, Ctrl+1 to 9 | switch tab |
| Ctrl+Shift+PgUp / PgDn | move the tab left / right |
| Ctrl+L, Alt+D, F4 | address bar |
| Ctrl+F, F3 | filter box (or just type in the list) |
| F5, Ctrl+R | refresh |
| Ctrl+H | show or hide hidden files |
| Ctrl+B | show or hide the folder tree |
| Ctrl+Shift+3 / Ctrl+Shift+6 | icons / details |
| Ctrl+M | show or hide the notes |
| Ctrl+Enter in the notes | open or run the caret's line |
| Ctrl+S in the notes | save the notes now |
| Ctrl+PgUp / PgDn in the notes | previous / next note |
| Ctrl+` | terminal in the folder (Windows Terminal, or cmd) |
| Alt+Left / Alt+Right / Alt+Up | back / forward / up |
| Alt+Home | Home folder |
| Tab, Shift+Tab | move between address bar, filter, tree, notes, list |
| Enter / Ctrl+Enter | open / open in a background tab |
| Backspace | up |
| Delete / Shift+Delete | recycle / delete for good |
| F2 | rename |
| Ctrl+Shift+N | new folder |
| Ctrl+A | select all |
| Ctrl+C / Ctrl+X / Ctrl+V | copy / cut / paste |
| Ctrl+Shift+C | copy as path |
| Alt+Enter | properties |
| Esc | clear the filter |
| Ctrl+Backspace | delete the word before the cursor |
| F1 | key list |

The mouse's back and forward buttons work. Drop with Ctrl to copy, Shift to
move, Alt for shortcuts. A tab's right-click menu has Duplicate tab and Close
other tabs.

## Files

Next to `qoqdir.exe`: `qoqdir.ini` (window and view settings, never paths but
Home), `qoqdir-notes.txt` and the `Bookmarks` folder. If it crashes or hangs,
it writes `%TEMP%\qoqdir-crash.log`.

## Bugs

Open an issue with the last line of `%TEMP%\qoqdir-crash.log` (it has the
version) and your Windows version.

## Build

You need MinGW-w64 GCC 13.2 from winlibs, which comes with CMake and Ninja:
`winlibs-x86_64-posix-seh-gcc-13.2.0-mingw-w64ucrt-11.0.1-r8.zip` from
https://github.com/brechtsanders/winlibs_mingw/releases/tag/13.2.0posix-18.1.5-11.0.1-ucrt-r8.
Unpack its `mingw64` folder into `%LOCALAPPDATA%\Programs` (no admin rights
needed), then in PowerShell:

```powershell
$env:PATH = "$env:LOCALAPPDATA\Programs\mingw64\bin;" + $env:PATH
cmake -S . -B build -G Ninja
cmake --build build
```

That gives `build\qoqdir.exe`. `docs/BUILDING.md` has the tests, a build with
g++ alone, and how releases are made. `docs/DEVELOPING.md` is about the code,
`docs/SPEC.md` is what it must do.

## License

MIT, see `LICENSE`. The exe includes parts of the MinGW-w64 runtime; their
license is in `THIRD-PARTY-NOTICES.txt`.
