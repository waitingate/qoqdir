# Building Qoqdir

Qoqdir is written in C++ (`src/`). It builds on Windows 10 or 11 (x64) with
tools that live in their own folder: nothing is installed system-wide and no
Visual Studio is needed.

In short, once the tools are set up (section 1):

```powershell
powershell -File scripts\build.ps1          # build
powershell -File scripts\build.ps1 -Test    # and run every check
```

| File | What it is |
|---|---|
| `build\qoqdir.exe` | the program, what users get |
| `build\qoqdir-test.exe` | the same compiled program plus the self-test (`--selftest`) |
| `build\unit_tests.exe` | the unit tests |

## 1. Tools

Set these up once.

### MinGW-w64

GCC 13 with CMake and Ninja, in one archive from winlibs. The releases are
built with it.

1. Download `winlibs-x86_64-posix-seh-gcc-13.2.0-mingw-w64ucrt-11.0.1-r8.zip`
   (216 MB) or the `.7z` (94 MB) from
   https://github.com/brechtsanders/winlibs_mingw/releases/tag/13.2.0posix-18.1.5-11.0.1-ucrt-r8.
   A `.sha256` file is beside it. On winlibs.com it is the Win64 link "without
   LLVM/Clang/LLD/LLDB" under GCC 13.2.0, UCRT, release 8 (POSIX threads).
2. Unpack it. The archive holds one folder, `mingw64`. Put it in
   `%LOCALAPPDATA%\Programs`, so that
   `%LOCALAPPDATA%\Programs\mingw64\bin\g++.exe` exists. No admin rights are
   needed.
3. In each new terminal:

```powershell
$env:PATH = "$env:LOCALAPPDATA\Programs\mingw64\bin;" + $env:PATH
g++ --version
```

`scripts\build.ps1` and `scripts\release.ps1` do step 3 themselves, through
`scripts\find-tools.ps1`, when g++ isn't on the PATH: they look in
`%LOCALAPPDATA%\Programs\mingw64`.

Any other folder works if its path has no spaces, which MinGW's tools dislike;
put its `bin` on the PATH yourself (the scripts only reach for the per-user
folder on their own). With a space in your user name, `C:\mingw64` avoids it,
but a folder at the root of `C:` is writable by every account on the PC, so
take away others' write access first (`icacls C:\mingw64 /inheritance:r /grant
"%USERNAME%:(OI)(CI)F" "Administrators:(OI)(CI)F" "SYSTEM:(OI)(CI)F"`) before
putting it on the PATH, or a planted `g++` or `windres` would run in your build.
MSYS2's UCRT64 GCC works too (the build on GitHub uses it).

### PowerShell scripts

The scripts in `scripts\` and `tests\` run in Windows' own PowerShell. Windows
runs no `.ps1` file until you allow it, once for your account:

```powershell
Set-ExecutionPolicy -Scope CurrentUser RemoteSigned
```

Or start each one with `powershell -ExecutionPolicy Bypass -File ...` instead.

## 2. Build

### With the script

```powershell
powershell -File scripts\build.ps1
```

It takes the tools from the PATH, or else from
`%LOCALAPPDATA%\Programs\mingw64`, and builds (a compiler warning stops it).

### By hand

```powershell
cmake -S . -B build -G Ninja      # once; Release unless told otherwise
cmake --build build
```

`qoqdir.exe` is statically linked: one file of about 400 KB, with no DLLs beside
it. GCC's runtime checks are on, so a bad index or a signed integer overflow
stops the program and writes the reason to `%TEMP%\qoqdir-crash.log` instead of
running on with wrong data. A build to step through with `gdb` (it comes with
winlibs) goes in a folder of its own:
`cmake -S . -B build-debug -G Ninja -DCMAKE_BUILD_TYPE=Debug`.

### With GCC alone

On a PC with just the compiler, no CMake or Ninja: `windres` and `g++` come with
any MinGW-w64 GCC. It needs only the files in `src\` (not `selftest.cpp`, which
goes into the test version only, and the main window's files through
`window.cpp`, which includes them) and `res\`. From the repository folder, with
the compiler's `bin` on the PATH (section 1):

```powershell
$mingw = (Split-Path (Split-Path (Get-Command g++).Source)) -replace '\\', '/'
$flags = '-std=c++20', '-DNDEBUG', '-DUNICODE', '-D_UNICODE', '-DNOMINMAX', '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00', '-D_GLIBCXX_ASSERTIONS', '-fsanitize=signed-integer-overflow', '-fsanitize-undefined-trap-on-error', "-ffile-prefix-map=$mingw=mingw64", '-fno-exceptions', '-ffunction-sections', '-fdata-sections'
windres res\qoqdir.rc -O coff -o qoqdir-res.o
g++ @flags -O2 -c src\folder.cpp src\filelist.cpp
g++ @flags -Os -mwindows -municode -static '-Wl,--gc-sections' -s src\main.cpp src\window.cpp src\tree.cpp src\shell.cpp src\crashlog.cpp folder.o filelist.o qoqdir-res.o -o qoqdir.exe -lole32 -lshell32 -lshlwapi -lcomctl32 -luuid
```

That makes `qoqdir.exe` in the repository folder, in under a minute. It is the
same program as the CMake build, from the flags in `CMakeLists.txt` that shape
the exe (keep them in step), only linked in another order: `folder.cpp` and
`filelist.cpp` with `-O2`, the rest with `-Os`. The first line finds
the compiler's folder for `-ffile-prefix-map`, as CMake does: the runtime
checks' messages in the exe then name `mingw64/...`, not the compiler's full
path, which holds your user name when it is under `C:\Users`. PowerShell needs
the quotes around `-Wl,--gc-sections`, as it reads a comma as a list.

In Windows' Command Prompt (cmd), the same build:

```bat
set "PATH=%LOCALAPPDATA%\Programs\mingw64\bin;%PATH%"
for %i in (g++.exe) do set "mingw=%~dp$PATH:i"
set "mingw=%mingw:~0,-5%"
set "mingw=%mingw:\=/%"
set flags=-std=c++20 -DNDEBUG -DUNICODE -D_UNICODE -DNOMINMAX -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -D_GLIBCXX_ASSERTIONS -fsanitize=signed-integer-overflow -fsanitize-undefined-trap-on-error -ffile-prefix-map=%mingw%=mingw64 -fno-exceptions -ffunction-sections -fdata-sections
windres res\qoqdir.rc -O coff -o qoqdir-res.o
g++ %flags% -O2 -c src\folder.cpp src\filelist.cpp
g++ %flags% -Os -mwindows -municode -static -Wl,--gc-sections -s src\main.cpp src\window.cpp src\tree.cpp src\shell.cpp src\crashlog.cpp folder.o filelist.o qoqdir-res.o -o qoqdir.exe -lole32 -lshell32 -lshlwapi -lcomctl32 -luuid
```

The first line puts the compiler of section 1 on the PATH; leave it out when
another one is there already. The next three find the folder of the `g++` on
the PATH, without its `\bin\` and with `/` for `\`, for `-ffile-prefix-map` as
above. In a `.bat` file, write `%%i` and `%%~dp$PATH:i` for `%i` and
`%~dp$PATH:i`. cmd needs no quotes around `-Wl,--gc-sections`. Both ways make
the same exe; only the time stamped in it differs.

## 3. Test

Run every check before calling a change done:

```powershell
powershell -File scripts\build.ps1 -Test
```

After building, it runs these in order and stops at the first failure:

1. the unit tests and the exe checks;
2. the command-line checks;
3. the self-test, with the popup watch.

It takes three to four minutes, most of it the self-test.

What each one is:

- Unit tests (`tests\unit-tests.cpp`): paths, the command line, sorting,
  filtering, reading folders, the notes' variables and the crash log. One
  `main()` of `CHECK` macros that prints `FAIL line N` and keeps going.
- The self-test drives the real program through every scenario in section 7.2 of
  the spec, from inside its own process: its window doesn't take the focus, and
  it never sends keys to other windows. It works in its own folder in `%TEMP%`,
  never touches your `qoqdir.ini` or Bookmarks, replaces the clipboard and leaves
  two small files and an empty folder in the Recycle Bin. Each step has a
  timeout, and a failure doesn't stop the run, unless a folder load never ends: a
  step waits a minute at most for one to finish, then the run stops there with a
  `FAIL`. A step's timeout also stretches to that minute while a folder read is
  out, as a mapped drive that doesn't answer holds This PC's read for 20 s or
  more. The log (`%TEMP%\qoqdir-selftest.log`) gets an `ok` or `FAIL` line as
  each step ends.
  There is no way to run one step alone.
- `tests\exe-checks.ps1` checks the exe that ships: one file under 1 MB, no path
  in it into your user folder (which would give away your user name), and no DLL
  it imports can be replaced by a file beside it (spec 3). Windows protects most
  of them; for any other, a stand-in goes beside a copy of the exe, which must
  still start. It needs MinGW's `objdump` on the PATH.
- `tests\cli-checks.ps1` starts a copy of the exe in a temp folder (so your
  settings stay untouched) with several command lines, a damaged `qoqdir.ini`,
  every setting in four states, no settings or notes files or empty ones, an
  empty folder, This PC, a folder it can't write to, and a PATH and a Home on
  servers that never answer (those checks wait for Windows to give up on them,
  10 s to half a minute, beside the others).
- `tests\watch-windows.ps1` runs the self-test and lists every window that pops
  up meanwhile, from any program. It only reports: it never closes a window. A
  run still going after 30 minutes (a step waiting on a box of its own) is
  ended, and fails.

The same checks by hand, from the repository folder:

```powershell
build\unit_tests.exe
powershell -File tests\exe-checks.ps1 -Exe build\qoqdir.exe
powershell -File tests\cli-checks.ps1 -Exe build\qoqdir.exe
powershell -File tests\watch-windows.ps1 -Exe build\qoqdir-test.exe
```

(`ctest --test-dir build --output-on-failure` runs the unit tests and the
self-test, without the popup watch.)

Run the self-test on a quiet PC, never two at once. A step that fails while you
were copying files or switching windows should pass when run again; rerun it
before blaming the code.

### Speed

`scripts\bench.ps1` times a build against another one, by default
`build\qoqdir.exe` against the newest release zip in `release\` (`-Against` names
another exe): the start until a folder of 3,000 and one of 30,000 items shows,
the CPU time, memory and GDI/USER handles then, and on the 30,000 a resize with
its repaint, a repaint of the window, and in the list a page scrolled, a wheel
step and a Page Down; then a start on the 30,000 in icons (`IconView` in its
settings) with a repaint, a wheel step and a Page Down there ("n/a" for a
build without icons). The two take turns for 9 rounds (`-Rounds`), each going
first in every other round (the same build going first was 5 to 11% slower),
and the table gives medians. Their windows open behind the one in front, from
copies in `%TEMP%\qoqdir-bench`; a round whose window got minimized isn't
counted. Other busy programs make every time longer, so compare only numbers
from one run. CPU time goes up in steps of 15.6 ms, Windows' clock: a few
percent there can be one step either way. A change made for speed gives its
numbers before and after.

### Deeper checks

These go with a big change and a release (SPEC 7.5); a release also has the
checks by hand of SPEC 7.6.

A build with extra runtime checks catches mistakes the normal build lets pass:
the undefined-behaviour checker, a stack protector and libstdc++'s debug mode.
Debug mode brings its own `__glibcxx_assert_fail`, which `crashlog.cpp`
replaces, hence the linker flag. It takes a few minutes; then run its
self-test:

```powershell
cmake -S . -B build-checked -G Ninja "-DCMAKE_CXX_FLAGS=-fsanitize=undefined -fno-sanitize=vptr -fsanitize-undefined-trap-on-error -fstack-protector-strong -D_GLIBCXX_DEBUG" "-DCMAKE_EXE_LINKER_FLAGS=-Wl,--allow-multiple-definition"
cmake --build build-checked
powershell -File tests\watch-windows.ps1 -Exe build-checked\qoqdir-test.exe
```

Coverage (SPEC 7.5): a debug build with gcov's counters, which writes them as
each program ends. `selftest.cpp` then holds more sections than a plain object
file can, hence `-mbig-obj`. The last line prints, for each source file, the
share of its lines that ran; a file built into two programs (main.cpp,
crashlog.cpp) is shown for each.

```powershell
cmake -S . -B build-cov -G Ninja -DCMAKE_BUILD_TYPE=Debug "-DCMAKE_CXX_FLAGS=--coverage -Wa,-mbig-obj" "-DCMAKE_EXE_LINKER_FLAGS=--coverage"
cmake --build build-cov
build-cov\unit_tests.exe
powershell -File tests\cli-checks.ps1 -Exe build-cov\qoqdir.exe
powershell -File tests\watch-windows.ps1 -Exe build-cov\qoqdir-test.exe
Get-ChildItem build-cov -Recurse -Filter *.gcda | ForEach-Object { gcov -n $_.FullName } | Select-String -Context 0,1 "src[\\/]\w+\.cpp'$"
```

`gcov -n -b` adds branches. To see which lines never ran, run `gcov` without
`-n` in an empty folder: it writes a `.gcov` copy of each source file with
`#####` in front of them.

AddressSanitizer (SPEC 7.5) stops the program at a read or write past the end
of a buffer, or into memory already freed, and UBSan at undefined behaviour (a
shift too far, a bad cast, a misaligned pointer); each says where. GCC has
neither for Windows, so this build uses clang from llvm-mingw
(https://github.com/mstorsjo/llvm-mingw/releases, the `ucrt-x86_64` zip, 190 MB),
unpacked into `%LOCALAPPDATA%\Programs` as MinGW-w64 is; no admin rights are
needed. CMake and Ninja still come from MinGW-w64, at the end of the PATH, so
that clang's tools come first. A windowed program has nowhere to print a
report, so `log_path` names a file for each, in quotes (a colon separates the
options); a file appears only when something is found. In this build only a
signed overflow traps (CMakeLists.txt), as in the exe, so UBSan's other checks
can say where they tripped.

```powershell
$llvm = "$env:LOCALAPPDATA\Programs\llvm-mingw-20261117-ucrt-x86_64"
$env:PATH = "$llvm\bin;$llvm\x86_64-w64-mingw32\bin;" + $env:PATH + ";$env:LOCALAPPDATA\Programs\mingw64\bin"
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_RC_COMPILER=llvm-windres "-DCMAKE_CXX_FLAGS=-O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer" "-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined"
cmake --build build-asan
$env:ASAN_OPTIONS = "log_path='$PWD\build-asan\asan'"
$env:UBSAN_OPTIONS = "print_stacktrace=1:log_path='$PWD\build-asan\ubsan'"
build-asan\unit_tests.exe
powershell -File tests\cli-checks.ps1 -Exe build-asan\qoqdir.exe
powershell -File tests\watch-windows.ps1 -Exe build-asan\qoqdir-test.exe
Get-ChildItem build-asan -Filter *san.*
```

Some checks fail there by design. The unit test that reads past a vector's end
on purpose fails twice: clang's library has no check for it, and
AddressSanitizer reports it instead, in a file of its own. The sorts of 10,000
and of 100,000 files can be slower than their limits in this build.
AddressSanitizer takes the self-test's fault inside a DLL before the crash log
can. And the command-line check whose PATH starts with a server that never
answers ends with exit code 0xC00000BE, which AddressSanitizer's runtime gives
a process in that PATH as it ends (the exe ends with 0 there).

Repeated runs (SPEC 7.5) find a step that fails now and then: the whole check
20 times in a row, the last five with half of the processor's cores kept busy
(each job below keeps one busy, so 4 on a PC with 8):

```powershell
1..15 | ForEach-Object { powershell -File scripts\build.ps1 -Test *> "run$_.log"; "$_ $LASTEXITCODE" }
$busy = 1..4 | ForEach-Object { Start-Job { while ($true) {} } }
16..20 | ForEach-Object { powershell -File scripts\build.ps1 -Test *> "run$_.log"; "$_ $LASTEXITCODE" }
$busy | Stop-Job -PassThru | Remove-Job
```

The leak run (SPEC 7.5) is the self-test with an hour of folders, tabs and
filtering after scenario 68's leak check. The log gets a line a minute with what
the process holds, and the watch's time limit goes up to match:

```powershell
$env:QOQDIR_SOAK_MINUTES = 60
powershell -File tests\watch-windows.ps1 -Exe build\qoqdir-test.exe -Minutes 80
Remove-Item Env:QOQDIR_SOAK_MINUTES
```

The self-test must also pass at 100% scaling. On a screen scaled higher, run it
on a copy of `qoqdir-test.exe` whose Properties, Compatibility, "Change high DPI
settings" has "Override high DPI scaling behavior" ticked, scaled by System.

## 4. The icon

`res\qoqdir.ico` is drawn by `scripts\make-icon.ps1`: a yellow folder with a red
bookmark ribbon over its front, and Qoqdir's mark, a white Q, on the ribbon.
Every shape is drawn in the script from numbers, nothing is taken from another
icon, and there is a picture for each size Windows asks for at 100 to 200%
scaling, the Q set pixel by pixel at 24 and 32. After changing it, run
`powershell -File scripts\make-icon.ps1`; the next build takes the new icon in.

## 5. Release

Raise the version in `src\version.h` (both lines), commit and push. Then tag
that commit with the version and push the tag:

```powershell
git tag v0.3.5
git push origin v0.3.5
```

The release workflow (`.github\workflows\release.yml`) then runs
`scripts\release.ps1` on GitHub, with the GCC of section 1, and attests the zip:
a signed record, kept with the repository, that this workflow built it from
that tag. On the run's page (Actions, release), the artifact `release` holds:

- `qoqdir-<version>.zip` to publish: the exe, README, LICENSE and the
  third-party notices;
- `qoqdir-<version>.zip.sha256` to publish beside it, the SHA-256 that also goes
  in the release notes;
- `qoqdir-<version>-debug.exe` to keep: the same exe with its symbols, which
  turn the offsets in a crash log from that version into source lines
  (`addr2line -e qoqdir-<version>-debug.exe 0x140000000+offset`).

Publish that zip, not one built on a PC: only it matches the attestation.
Before that, let Defender scan it:

```powershell
& "$env:ProgramFiles\Windows Defender\MpCmdRun.exe" -Scan -ScanType 3 -File "$PWD\qoqdir-0.3.5.zip" -DisableRemediation
```

It needs no admin rights, and ends with "... found no threats" and exit code 0.

Anyone can then check a download: `Get-FileHash` gives the SHA-256 of the
release notes, and `gh attestation verify qoqdir-0.3.5.zip --repo
waitingate/qoqdir` (GitHub's command-line tool) shows where it was built.

`scripts\release.ps1` runs on a PC too, to try a release out:
`powershell -File scripts\release.ps1`. It stops if the two lines of
`version.h` disagree, if that version is built or tagged already, if a build
setting such as `CXXFLAGS` is in the environment, or if the repository's path
has a space (the build flags name a folder in it, and they are split at
spaces). It builds the last commit in a clean copy, runs the unit tests, the
exe checks and the command-line checks on the exe that ships, and the self-test
on `qoqdir-test.exe`. It takes about five minutes and leaves the same three
files in `release\`; it builds a version once, so a second try needs them
deleted first.

### Not done yet: signing, and VirusTotal

The exe isn't signed, so on the first start of a download Windows SmartScreen
warns, and an antivirus program may take a new unsigned exe for a threat. Both
take the owner's own accounts:

- Signing: SignPath Foundation signs open-source projects for free
  (https://signpath.org): apply with the repository, and once accepted, a step
  in `release.yml` sends it the exe to sign, before the zip is made (then
  `release.ps1` zips the signed exe). Microsoft's Azure signing service and a
  bought code-signing certificate are paid, and check who you are first.
- VirusTotal: upload the published zip at https://www.virustotal.com (or use
  its `vt` command-line tool with your API key). Some 70 scanners look at it,
  and the result page is public. When one flags it, send that vendor the file
  as a false positive, on its own form. Uploading shares the file with
  VirusTotal's partners, which is fine for a file published already.

## 6. The build on GitHub

`.github\workflows\build.yml` runs on every push and pull request, in four jobs
at once. Each sets up a GCC, then runs `scripts\build.ps1 -Test`, so the program
is built and checked there as on a PC (a warning fails the build there too,
`-Werror` being in `CMakeLists.txt`):

- the winlibs GCC 13.2 of section 1, its archive checked against its SHA-256,
  on the newest Windows the runners have, on Windows Server 2022 (from Windows
  10's line), and on Windows 11 on ARM, which runs the x64 exe as it does for a
  user there;
- MSYS2's current GCC on the newest Windows, whose new warnings show up there
  first.

The exe and the logs of each job are kept with the run.

## 7. When something goes wrong

- "running scripts is disabled on this system": see PowerShell scripts in
  section 1.
- `tests\exe-checks.ps1` finds a path into your user folder: a build without
  CMake left out `-ffile-prefix-map` (section 2).
- Explorer still shows an exe's old icon: Windows keeps icons in a cache, which
  catches up after a while.
- A program that stops on a bug, or a failed runtime check, adds a line to
  `%TEMP%\qoqdir-crash.log` saying why.

The sources also cross-build on Linux with MinGW-w64, and Wine can run the
tests, but only as a quick check.
