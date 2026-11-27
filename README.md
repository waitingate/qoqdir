# Qoqdir

A small, fast file explorer for Windows 10/11 with tabs, a folder tree and a
detail list, made so that a slow disk or a dead server can't hold up the window.
It is meant to be started from Windows Terminal. One portable exe of about 650
KB, written in C++ and plain Win32 (there is a Rust version too): no runtime, no
installer, and no network code (no updates, no telemetry).

![The Qoqdir window: tabs, a folder tree with bookmarks, and the file list with two files selected](docs/screenshot.png)

[Download](#download) | [Why it exists](#why-it-exists) | [See it work](#see-it-work) | [Keys](#keys) | [Build](#build)

## Why it exists

Explorer is on every Windows PC, and it makes you wait. A network folder on a
server that is off can hold it up for 20 to 60 seconds, and a sleeping disk for
as long as it takes to wake. An icon handler that some other program installed
can hang it. Typing in its list only jumps to a name, so finding something in a
big folder means a search.

Qoqdir keeps what Windows does well and replaces the window around it. Copy,
move, delete, rename, right-click menus, Properties, icons and undo all come
from Windows itself, so they work as they do in Explorer, with the same keys.
Everything that can wait happens away from the window, so a key press or a click
reacts at once, whatever a disk or a server is doing. The idea of tabs, a folder
tree and a fast detail list comes from CubicExplorer; Qoqdir is a new and much
smaller program.

## See it work

The pictures show a demo folder. The pointer and the drag's tip are drawn in,
since a picture of a window doesn't show them.

### The mouse wheel flips through the tabs

Turn the wheel over the tab bar. A touchpad's small steps add up to one. Each
tab comes back with its own selection, focus and scroll position.

![The mouse wheel turned over the tab bar: each step shows the next tab and its folder, then back again](docs/wheel-tabs.gif)

Middle-click a folder for a tab in the background, double-click the empty part
of the bar for a new one, and drag a tab to move it.

### Typing filters the list

Start typing and the list narrows to the names that match, at about 10 ms a key
in a folder of 10,000 files. Patterns work too, several at once
(`*.png; *.mp4`). A word from an input method goes in whole. Esc shows all
again.

![Typing tom narrows 30 files to 7, Esc shows all again, and the patterns for png and mp4 files leave 3](docs/filter.gif)

### Files drop where you point

A folder's row lights up and takes the drop. A tab shows as the current one
while files are over it, and takes them too. So does any folder or bookmark in
the tree, where a closed folder opens if you hold the drag over it.

![Files dragged over the folder plans, the tab photos and the bookmark invoices: each lights up, and the tip names it](docs/drop.gif)

Nothing moves by accident: a plain drop that could move files asks first, with
Windows' own menu, and files dropped back on the folder they are in do nothing,
wherever the drag comes from.

### A tab keeps its folder

When a drive is pulled or a server goes off, the tab stays on that folder,
empty, and says why. F5 tries again. Your tabs don't jump somewhere else, and
nothing pops up.

![A tab on a drive that was pulled: the list is empty, and the status bar says the folder is not available and that F5 tries again](docs/not-available.png)

### Bookmarks and saved tabs are plain shortcuts

Both are shortcuts in a folder next to the exe, with no database to lose. Rename
them, group them in subfolders, copy them. Ctrl+S saves the tabs and Ctrl+O
opens them again, and renaming the folder keeps a set. On a flash drive they
keep working when the drive gets another letter.

![After Ctrl+S, the tree shows Bookmarks, then Tabs, with the shortcuts 1 garden, 2 photos, 3 invoices and 4 Bach, cello suites](docs/saved-tabs.png)

## More that you may not have seen

- The window doesn't wait. Folders, tree nodes, icons and file types are read on
  other threads. Enter on a dead network path comes back in milliseconds, the
  next folder you pick takes over from the read still running, and holding F5 on
  a slow share starts one read, not a pile of them. (`docs/SPEC.md` 4.1 names
  the one narrow case where it can still wait.)
- It lives beside the terminal. `qoqdir .` opens the folder you are in,
  `qoqdir report.pdf` opens its folder with the file selected, and Ctrl+` opens
  a terminal in the folder shown. The address bar runs commands too, and a
  program named without a folder is never a stranger's file of that name in the
  folder shown.
- It stays out of the way. What other programs change shows up by itself within
  about half a second, keeping your selection and scroll position. Folders
  always open in Qoqdir, even through shortcuts, never in an Explorer window.
  Errors go to the status bar, not to a box you have to click.
- A hang names its cause. A window that answers nothing for 5 seconds logs where
  it is stuck, often inside another program's shell extension, and then goes on.
- It leaves nothing behind. All it writes is next to the exe (a crash log
  aside), so it runs from a flash drive, with nothing in the registry or
  AppData.

On the PC it is built on, a folder of 10,000 files loads in about 50 ms and
sorts in about 5 ms. System32's 5,000 items are on screen 0.1 to 0.2 s after the
start, with about 30 MB of memory in use. Every change has to pass a self-test
of about 370 steps that drives the real program from inside, with speed limits
among them, and the C++ and Rust versions must pass the same steps.

Thumbnails, previews, search across subfolders, dark mode, archive browsing,
dual panes and plugins are left out on purpose, to keep it small. For thumbnails
and search, the right-click menu has Open in Explorer and Search in Explorer.

## Download

Get `qoqdir-<version>.zip` from the [Releases](../../releases) page and unzip it
into a folder you can write to: settings and Bookmarks are saved next to the exe,
so not in Program Files. Then run `qoqdir.exe`. It needs Windows 10 or 11, x64.

Beside it, `qoqdir-rust-<version>.zip` holds the same program written in Rust:
the same window, keys and files, passing the same tests. Either one will do.

The exe isn't signed, so the first start may show "Windows protected your PC":
choose More info, then Run anyway. Each release lists the SHA-256 of both zips,
which `Get-FileHash` on the zip you got should match.

## Command line

```
qoqdir [options] [folder ...]

  {folder}           open the folder in a tab (qoqdir . works too)
  {file}             open its folder, with the file selected
  --tab="{folder}"   the same: --tab="D:\logs"
  -t="{folder}"      short for --tab=: -t="D:\logs" -t="C:\My Files"
  -h, --help, -?     print the help: options, examples, notes for scripts
```

Each folder opens once, and the first one is shown. With no folders you get the
home folder. `D:` means `D:\`. A file opens its folder with the file selected,
as `explorer /select,` does. A folder that can't be opened yet, like a network
drive that isn't connected, still gets its tab. All after `-t=` or `--tab=` is
the folder, even a name that starts with `-`. Quote the folder after `-t=`:
PowerShell reads an unquoted `-t=` as a switch of its own and splits
`-t=my.folder` at the dot. `--tab=` works unquoted in cmd, PowerShell and Git
Bash (Git Bash leaves `~` as it is, so write `"$HOME"`). Don't end a quoted
folder with `\`: cmd and Windows PowerShell 5.1 read `\"` as a quote. Put
`qoqdir.exe` in a folder on your PATH to type just `qoqdir`.

## Getting around

The tree on the left starts with Bookmarks, then your Desktop, Downloads,
Documents, Pictures, Music and Videos, then This PC with the drives (This PC
shows each drive's free space in the Type column). Click a folder to open it in
the current tab, middle-click it for a new background tab, or right-click it for
Windows' own menu.

The address bar (Ctrl+L) takes more than a path:

- A folder path opens here. `D:` means `D:\`, `%USERPROFILE%` and forward
  slashes work, and so do `..` and the name of a subfolder of the current folder.
- A file path opens the file as a double-click would; the tab stays where it is.
- Anything else runs as a command, the way the Run box (Win+R) runs it, in the
  current folder: `cmd` opens a terminal there, `notepad notes.txt` opens that
  file, a web address opens the browser. `%VARIABLES%` are expanded. A program
  named without a folder (`cmd`, `code`) is the one on your PATH, never a file
  of that name in the current folder.

A path that doesn't work stays selected in the box so it can be fixed, and Esc
puts the current path back.

To filter the list, just start typing: the text goes into the filter box, and
the list shows the names that contain it, ignoring case. With `*` or `?` it is
a pattern, and `;` separates several: `*.jpg; *.png`. Esc shows all again.
Going to another folder clears the filter; refreshing keeps it.

Folders come before files, numbers in names sort naturally (`file2` before
`file10`), and a click on a column header sorts by it. Opening a shortcut
(`.lnk`) to a folder opens that folder in the tab; other shortcuts, `.url` links
and files are opened by Windows.

## Bookmarks

Keep shortcuts to the folders you use often in the `Bookmarks` folder next to
`qoqdir.exe`. It is created if missing and shown at the top of the tree.
Right-click a tab and choose Bookmark this folder, Alt+drag a folder into it,
or copy a folder and use Paste shortcut there. Rename or delete bookmarks like
any file. Subfolders group them, and open in the tree too. On a flash drive
they keep working when the drive gets another letter: a shortcut made on the
same drive also remembers the way from itself to its target.

Tabs aren't saved by themselves. Ctrl+S (or "Save tabs" on a tab's right-click
menu) saves them as shortcuts in `Bookmarks\Tabs`, replacing the ones there, and
Ctrl+O ("Open saved tabs") opens them again after your open tabs. To keep a set,
rename that folder. Closing a window with four or more tabs open asks whether to
save them first.

## Notes

Under the tree is a plain text board for whatever you want to keep at hand.
Type in it, or drag things onto it: text from another program lands where you
drop it, and files or folders, from the list or from Explorer, leave their full
paths, one a line (copied files pasted into it do too). Every drag is a copy, so
the text stays where it came from and the files stay where they are.

A path in the notes is only text, but it is one key away: with the caret in a
line, Ctrl+Enter does what typing that line in the address bar does, so a
folder opens and a command runs. You can also drag a line onto the address bar
and press Enter.

The text is kept in `qoqdir-notes.txt` next to `qoqdir.exe`, saved by itself two
seconds after you stop typing (Ctrl+S in the notes saves them at once, not the
tabs). With several Qoqdir windows open, the first one
has the notes to write and the others show them to read only, so no window
writes over another's text; when the first is closed, another takes them over.
A notes file that another editor saved in an encoding other than UTF-8 is shown
to read only and left as it is, and a window whose notes can't be saved stays
open once when you close it, and says so.

The notes can hold text you did not type yourself: something dragged or pasted
in, or written into the file by another program. So before Ctrl+Enter runs a
command or opens a file, Qoqdir asks and shows the line; going to a folder asks
nothing. "Don't ask again" in that box turns the question off, and `AskNotes=1`
in `qoqdir.ini` turns it back on. A line that the box can't show as it is does
not run: one of over 500 characters, or one with a character that does not show.
Ctrl+M hides the notes and shows them again, and
dragging the line above them changes their height.

### Variables in the notes

A path or a number that many lines use can be set once and filled in where it
is needed. Variables are set in one block, a line each, between a line `set on`
and a line `set off`:

    set on
    path proj = D:\my work
    path backup = E:\backup
    number tries = 3
    name host = server01
    set off

A line that starts with the word `use` has every `{name}` in it filled in:

    use {proj}\src
    use robocopy {proj} {backup} /MIR /R:{tries}
    use ping -n {tries} {host}

Ctrl+Enter on the first opens `D:\my work\src`, and on the second it runs
`robocopy "D:\my work" E:\backup /MIR /R:3`. Typed in the address bar, such a
line does the same. The rules are strict, so that a value is never more than it
says:

- A `number` is digits, with one period at most. A `name` is letters, digits
  and `_ - .`. A `path` is a full path as Windows writes it: `D:\my work`,
  `\\server\share\dir`, `E:\`. No value is empty or holds a quote.
- One wrong line in the block, a name set twice or a missing `set off`, and no
  variable is set. The status bar says what is wrong when a line asks for one.
  Ctrl+Enter on a line of the block itself checks it: "4 variables set", or
  what is wrong.
- In a `use` line every `{name}` has to be set, or the line stops and says
  which is not. A line without `use` that holds a set variable stops too, and
  asks for the word.
- A value stays one word of the command: a word with a blank in it gets quotes.
  Quotes of your own go round a whole word, `"{proj}\my file.txt"`.
- A variable never names the program. When the first word holds one, the line
  is a path: it opens a folder or a file, and runs no command.
- A shell reads its arguments as commands. So cmd, PowerShell, Windows Terminal
  and `.bat`, `.cmd` and `.ps1` files get a value only when it is letters,
  digits and `\ . _ - :`, and bash, sh and wsl only without the `\`.
- The question before a line runs shows it with the values in. When a value
  makes the command work on a whole drive, a whole share or your whole home
  folder (`use robocopy {proj} {usb} /MIR`, with `usb` set to `E:\`), Qoqdir
  asks even after "Don't ask again", and Enter there means no.

## Keys

| Keys | Action |
|---|---|
| Ctrl+T / Ctrl+W | new tab / close tab |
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
| Ctrl+` | a terminal in the folder (Windows Terminal, or cmd without it) |
| Alt+Left / Alt+Right / Alt+Up | back / forward / up |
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

The mouse's back and forward buttons go back and forward. Middle-click a folder
to open it in a background tab, or double-click the empty part of the tab bar
for a new tab. New tabs always go at the end. Drag a tab along the bar to move
it, and turn the mouse wheel over the tabs to switch between them. A tab's
right-click menu also has Duplicate tab and Close other tabs. Drop files on the
list or on a folder in it, on a tab, or on a folder or bookmark in the tree to
copy or move them there. A plain drop that could move them asks first, with
Windows' own menu (Copy here, Move here, Create shortcuts here), so nothing
moves by accident; hold Ctrl to copy, Shift to move or Alt to make shortcuts
without the question. A closed folder in the tree opens when you hold the drag
over it. (The tree takes drops on local drives only, and so do the folders in
the list.)

Right-click on files gives Windows' full context menu, so Send to, Open with and
the entries of other programs are all there. Right-click the empty space for
Open in new window, which opens the folder in a second Qoqdir window. For what
Qoqdir doesn't do, thumbnails and searching inside subfolders, the same menu has
Open in Explorer and Search in Explorer, which open that folder there.

Qoqdir has no undo of its own: Windows keeps one undo list for all programs. To
take back a rename, move, copy or delete done in Qoqdir, click the desktop (or an
Explorer window) and press Ctrl+Z. A Shift+Delete can't be undone.

## Files it writes

Next to `qoqdir.exe`: `qoqdir.ini` (window size, tree and column widths, the
notes' height, sort order, the tree, the notes and hidden files on or off; never
tabs or paths),
`qoqdir-notes.txt` (the text of the notes) and the `Bookmarks` folder. Nothing
goes in the registry or AppData. The only other file is
`%TEMP%\qoqdir-crash.log`, written if the program stops on a bug or hangs.

## Bugs

If Qoqdir stops on a bug, the last line of `%TEMP%\qoqdir-crash.log` says what
happened. A window that answers nothing for 5 seconds gets a line there too,
saying where it was stuck (often inside a shell extension of another program),
and then goes on. Please open an issue with that line (it holds the Qoqdir
version) and your Windows version.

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

Without CMake and Ninja, `windres` and `g++` alone build it; both come with any
MinGW-w64 GCC. `docs/BUILDING.md` section 2 has the commands, under "The C++
version with GCC alone".

Notes. `%LOCALAPPDATA%` is `C:\Users\<you>\AppData\Local`. The compiler can go
in any folder whose path has no spaces, such as `C:\mingw64`; then write that
folder's `bin` in the PATH line instead. `docs/BUILDING.md` has the tests,
`scripts\build.ps1`, which builds and checks both versions, and the release
steps. GitHub Actions builds and checks both versions on every push
(`.github/workflows/build.yml`).

### The Rust version

`rust\` holds the same program in Rust. It needs Rust 1.91 or newer for the
GNU target, plus the MinGW `bin` above on the PATH for `windres`, which builds
the exe's manifest, icon and version block. This installs
Rust in `%LOCALAPPDATA%\Programs\rust`, again without admin rights. In
PowerShell:

```powershell
$R = "$env:LOCALAPPDATA\Programs\rust"; New-Item -ItemType Directory -Force $R
Invoke-WebRequest https://static.rust-lang.org/rustup/dist/x86_64-pc-windows-gnu/rustup-init.exe -OutFile $R\rustup-init.exe
$env:RUSTUP_HOME = "$R\rustup"; $env:CARGO_HOME = "$R\cargo"
& $R\rustup-init.exe -y --no-modify-path --profile minimal -c clippy --default-host x86_64-pc-windows-gnu --default-toolchain stable
```

Then put `%LOCALAPPDATA%\Programs\rust\cargo\bin` on the PATH too, and run
`cargo build --release` in `rust\`. The result is
`rust\target\release\qoqdir.exe`. `docs/BUILDING.md` section 1 has a short
script that sets Rust's PATH in each new terminal.

## Source

- `src/` the program, `res/` its manifest and icon
- `rust/` the same program in Rust
- `tests/` the unit tests and the check scripts (the exe, the command line, the
  self-test with its popup watch, and the comparison of the two self-test logs)
- `scripts/` `build.ps1` builds and checks both versions, `release.ps1` makes a
  release of both (both scripts find the tools through `find-tools.ps1`),
  `make-icon.ps1` draws the icon
- `docs/` `BUILDING.md` (tools, building, testing, releases), `DEVELOPING.md`
  (notes for working on the code) and `SPEC.md` (what Qoqdir must do and
  how it must behave)

## License

MIT, see `LICENSE`. Each exe also contains parts of MinGW-w64's runtime, and the
Rust one also Rust's standard library and Microsoft's windows crates. Their
licenses are in each zip's `THIRD-PARTY-NOTICES.txt` (here, in the top folder
and in `rust/`).
