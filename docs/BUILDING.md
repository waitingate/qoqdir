# Building Qoqdir

C++ in `src/`, built on Windows 10 or 11 (x64) with MinGW-w64 GCC. No Visual
Studio, and nothing installed system-wide.

Once the tools are set up (section 1):

```powershell
powershell -File scripts\build.ps1          # build
powershell -File scripts\build.ps1 -Test    # build and run every check
```

| File | What it is |
|---|---|
| `build\qoqdir.exe` | the program |
| `build\qoqdir-test.exe` | the same program plus the self-test (`--selftest`) |
| `build\unit_tests.exe` | the unit tests |

## 1. Tools

### MinGW-w64

GCC 13.2 from winlibs, with CMake and Ninja in the same archive. Releases are
built with it.

1. Download `winlibs-x86_64-posix-seh-gcc-13.2.0-mingw-w64ucrt-11.0.1-r8.zip`
   (216 MB) or the `.7z` (94 MB) from
   https://github.com/brechtsanders/winlibs_mingw/releases/tag/13.2.0posix-18.1.5-11.0.1-ucrt-r8.
   There's a `.sha256` next to it. On winlibs.com it's the Win64 link "without
   LLVM/Clang/LLD/LLDB" under GCC 13.2.0, UCRT, release 8 (POSIX threads).
2. Unpack it and put the `mingw64` folder in `%LOCALAPPDATA%\Programs`, so
   that `%LOCALAPPDATA%\Programs\mingw64\bin\g++.exe` exists. No admin rights
   needed.
3. In each new terminal:

```powershell
$env:PATH = "$env:LOCALAPPDATA\Programs\mingw64\bin;" + $env:PATH
g++ --version
```

`scripts\build.ps1` and `scripts\release.ps1` do step 3 themselves
(`scripts\find-tools.ps1`) when g++ isn't on the PATH.

Any other folder works if its path has no spaces; put its `bin` on the PATH
yourself. If your user name has a space and you use `C:\mingw64`, take away
other accounts' write access first, or anyone on the PC could plant a `g++`
that runs in your build:
`icacls C:\mingw64 /inheritance:r /grant "%USERNAME%:(OI)(CI)F" "Administrators:(OI)(CI)F" "SYSTEM:(OI)(CI)F"`.
MSYS2's UCRT64 GCC works too (one of the GitHub builds uses it).

### PowerShell scripts

The scripts in `scripts\` and `tests\` run in Windows PowerShell, which runs
no `.ps1` until you allow it, once per account:

```powershell
Set-ExecutionPolicy -Scope CurrentUser RemoteSigned
```

Or run each one as `powershell -ExecutionPolicy Bypass -File ...`.

## 2. Build

### With the script

```powershell
powershell -File scripts\build.ps1
```

It finds the tools as above. Any compiler warning fails the build.

### By hand

```powershell
cmake -S . -B build -G Ninja      # once; Release unless told otherwise
cmake --build build
```

`qoqdir.exe` is statically linked, one file of about 400 KB. GCC's runtime
checks stay on: a bad index or a signed overflow stops the program and writes
the reason to `%TEMP%\qoqdir-crash.log`. For a build to step through with
`gdb` (it comes with winlibs):
`cmake -S . -B build-debug -G Ninja -DCMAKE_BUILD_TYPE=Debug`.

### With GCC alone

Without CMake and Ninja, `windres` and `g++` are enough; every MinGW-w64 GCC
has them. From the repository folder, with the compiler's `bin` on the PATH:

```powershell
$mingw = (Split-Path (Split-Path (Get-Command g++).Source)) -replace '\\', '/'
$flags = '-std=c++20', '-DNDEBUG', '-DUNICODE', '-D_UNICODE', '-DNOMINMAX', '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00', '-D_GLIBCXX_ASSERTIONS', '-fsanitize=signed-integer-overflow', '-fsanitize-undefined-trap-on-error', "-ffile-prefix-map=$mingw=mingw64", '-fno-exceptions', '-ffunction-sections', '-fdata-sections'
windres res\qoqdir.rc -O coff -o qoqdir-res.o
g++ @flags -O2 -c src\folder.cpp src\filelist.cpp
g++ @flags -Os -mwindows -municode -static '-Wl,--gc-sections' -s src\main.cpp src\window.cpp src\tree.cpp src\shell.cpp src\crashlog.cpp folder.o filelist.o qoqdir-res.o -o qoqdir.exe -lole32 -lshell32 -lshlwapi -lcomctl32 -luuid
```

This makes `qoqdir.exe` in under a minute, the same program as the CMake build
(keep the flags in step with `CMakeLists.txt`). `window.cpp` includes the main
window's other files, and `selftest.cpp` is left out. The first line is for
`-ffile-prefix-map`, so paths in the exe say `mingw64/...` instead of the
compiler's folder, which may hold your user name. PowerShell needs the quotes
around `-Wl,--gc-sections`.

The same in cmd:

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

Skip the first line if a compiler is on the PATH already; the next three find
its folder. In a `.bat` file, write `%%i` and `%%~dp$PATH:i`. Both ways give
the same exe, apart from the time stamped in it.

## 3. Test

Before calling a change done:

```powershell
powershell -File scripts\build.ps1 -Test
```

After the build it runs, stopping at the first failure:

1. the unit tests and the exe checks;
2. the command-line checks;
3. the self-test, with the popup watch.

Three to four minutes, mostly the self-test.

- Unit tests (`tests\unit-tests.cpp`): paths, command line, sorting,
  filtering, folder reads, the notes and the crash log. One `main()` of `CHECK`
  macros; a failure prints `FAIL line N` and the rest still run.
- The self-test drives the real program from inside its own process through
  every scenario in SPEC 7.2. Its window never takes the focus and it sends no
  keys to other windows. It works in its own folder in `%TEMP%`, not your
  `qoqdir.ini` or Bookmarks, but it does replace the clipboard and leaves two
  small files and an empty folder in the Recycle Bin. Each step has a timeout;
  a folder load that never ends stops the run after a minute. Results go to
  `%TEMP%\qoqdir-selftest.log`, one `ok` or `FAIL` line per step. You can't
  run one step alone.
- `tests\exe-checks.ps1`: the exe is one file under 1 MB, has no path into
  your user folder, and imports no DLL that a file next to it could replace
  (SPEC 3). Needs `objdump` on the PATH.
- `tests\cli-checks.ps1` starts a copy of the exe in a temp folder with
  various command lines, broken and missing settings, This PC, a folder it
  can't write to, and a PATH and Home on servers that never answer (those wait
  10 to 30 s for Windows to give up).
- `tests\watch-windows.ps1` runs the self-test and lists every window that
  pops up meanwhile, from any program. It only reports. A run still going
  after 30 minutes is stopped and fails.

By hand:

```powershell
build\unit_tests.exe
powershell -File tests\exe-checks.ps1 -Exe build\qoqdir.exe
powershell -File tests\cli-checks.ps1 -Exe build\qoqdir.exe
powershell -File tests\watch-windows.ps1 -Exe build\qoqdir-test.exe
```

(`ctest --test-dir build --output-on-failure` runs the unit tests and the
self-test, without the popup watch.)

Run one self-test at a time. Its timing steps can fail on a busy PC; rerun a
failed step before blaming the code.

### Speed

`scripts\bench.ps1` compares `build\qoqdir.exe` with the newest release zip in
`release\` (or `-Against` another exe). It times the start until a folder of
3,000 and one of 30,000 items shows, and records CPU time, memory and handles.
On the 30,000 it also times a resize, a repaint, a page scroll, a wheel step
and Page Down, and then the same in icons. The two builds take turns for 9
rounds (`-Rounds`), alternating which goes first (going first was 5 to 11%
slower), and the table shows medians. Windows open behind the one in front;
a round whose window got minimized doesn't count. Only compare numbers from
the same run. CPU time moves in 15.6 ms steps. A change made for speed should
show its numbers before and after.

### Deeper checks

For big changes and releases (SPEC 7.5; a release also has the hand checks of
SPEC 7.6).

Extra runtime checks: UBSan, a stack protector and libstdc++'s debug mode.
Debug mode brings its own `__glibcxx_assert_fail`, which `crashlog.cpp`
replaces, hence the linker flag:

```powershell
cmake -S . -B build-checked -G Ninja "-DCMAKE_CXX_FLAGS=-fsanitize=undefined -fno-sanitize=vptr -fsanitize-undefined-trap-on-error -fstack-protector-strong -D_GLIBCXX_DEBUG" "-DCMAKE_EXE_LINKER_FLAGS=-Wl,--allow-multiple-definition"
cmake --build build-checked
powershell -File tests\watch-windows.ps1 -Exe build-checked\qoqdir-test.exe
```

Coverage: a debug build with gcov counters. `selftest.cpp` needs `-mbig-obj`.
The last line prints the share of lines run per source file (`main.cpp` and
`crashlog.cpp` show up once per program).

```powershell
cmake -S . -B build-cov -G Ninja -DCMAKE_BUILD_TYPE=Debug "-DCMAKE_CXX_FLAGS=--coverage -Wa,-mbig-obj" "-DCMAKE_EXE_LINKER_FLAGS=--coverage"
cmake --build build-cov
build-cov\unit_tests.exe
powershell -File tests\cli-checks.ps1 -Exe build-cov\qoqdir.exe
powershell -File tests\watch-windows.ps1 -Exe build-cov\qoqdir-test.exe
Get-ChildItem build-cov -Recurse -Filter *.gcda | ForEach-Object { gcov -n $_.FullName } | Select-String -Context 0,1 "src[\\/]\w+\.cpp'$"
```

`gcov -n -b` adds branches. Run `gcov` without `-n` in an empty folder to get
`.gcov` copies of the sources with `#####` on lines that never ran.

AddressSanitizer and UBSan, which say where a bad read, write or undefined
operation happened. GCC has neither on Windows, so this uses clang from
llvm-mingw (https://github.com/mstorsjo/llvm-mingw/releases, the
`ucrt-x86_64` zip, 190 MB), unpacked into `%LOCALAPPDATA%\Programs` like
MinGW-w64. CMake and Ninja still come from MinGW-w64, at the end of the PATH.
A windowed program can't print, so `log_path` names a file (quoted: a colon
separates options); a file only appears when something is found.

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

Expected failures in that build: the unit test that reads past a vector's end
on purpose (clang's library doesn't catch it, ASan reports it in a file
instead), the 10,000 and 100,000 file sorts (slower than their limits), the
self-test's fault inside a DLL (ASan takes it before the crash log), and the
command-line check with a dead server first in PATH, which ends with
0xC00000BE under ASan.

Repeated runs, to find a step that fails now and then: 20 full runs, the last
five with half the cores busy (one job per core, so 4 on an 8-core PC):

```powershell
1..15 | ForEach-Object { powershell -File scripts\build.ps1 -Test *> "run$_.log"; "$_ $LASTEXITCODE" }
$busy = 1..4 | ForEach-Object { Start-Job { while ($true) {} } }
16..20 | ForEach-Object { powershell -File scripts\build.ps1 -Test *> "run$_.log"; "$_ $LASTEXITCODE" }
$busy | Stop-Job -PassThru | Remove-Job
```

Leak run: the self-test plus an hour of folders, tabs and filtering after
scenario 68's leak check, logging what the process holds once a minute:

```powershell
$env:QOQDIR_SOAK_MINUTES = 60
powershell -File tests\watch-windows.ps1 -Exe build\qoqdir-test.exe -Minutes 80
Remove-Item Env:QOQDIR_SOAK_MINUTES
```

The self-test must also pass at 100% scaling. On a screen scaled higher, run
a copy of `qoqdir-test.exe` with Properties, Compatibility, "Change high DPI
settings", "Override high DPI scaling behavior" ticked, scaled by System.

## 4. The icon

`res\qoqdir.ico` is drawn by `scripts\make-icon.ps1`: a yellow folder with a
red bookmark ribbon and a white Q on it, every shape from numbers in the
script, one picture per size Windows uses at 100 to 200% (the Q set by hand at
24 and 32 px). Run `powershell -File scripts\make-icon.ps1` after changing it;
the next build picks it up.

## 5. Release

Raise the version in `src\version.h` (both lines), commit and push, then tag
that commit and push the tag:

```powershell
git tag v0.3.5
git push origin v0.3.5
```

The release workflow (`.github\workflows\release.yml`) runs
`scripts\release.ps1` on GitHub with the GCC of section 1 and attests the zip
(a signed record that this workflow built it from that tag). The run's
`release` artifact has:

- `qoqdir-<version>.zip` to publish: exe, README, LICENSE, third-party
  notices;
- `qoqdir-<version>.zip.sha256` to publish next to it and put in the release
  notes;
- `qoqdir-<version>-debug.exe` to keep: the same exe with symbols, for
  turning crash-log offsets into source lines
  (`addr2line -e qoqdir-<version>-debug.exe 0x140000000+offset`).

Publish that zip, not one built locally: only it matches the attestation. Scan
it with Defender first (no admin rights needed; it should end with "found no
threats" and exit code 0):

```powershell
& "$env:ProgramFiles\Windows Defender\MpCmdRun.exe" -Scan -ScanType 3 -File "$PWD\qoqdir-0.3.5.zip" -DisableRemediation
```

To check a download: `Get-FileHash` should match the release notes, and
`gh attestation verify qoqdir-0.3.5.zip --repo waitingate/qoqdir` shows where
it was built.

`powershell -File scripts\release.ps1` also works locally, to try a release.
It refuses if the two lines of `version.h` disagree, the version is already
built or tagged, a build variable like `CXXFLAGS` is set, or the repository
path has a space. It builds the last commit in a clean copy, runs the unit
tests, exe checks and command-line checks on the exe that ships and the
self-test on `qoqdir-test.exe`, and leaves the three files in `release\`
(about five minutes). Delete them to build the same version again.

### Not done yet: signing, and VirusTotal

The exe isn't signed, so SmartScreen warns on first start and some antivirus
programs distrust it. Both need the owner's accounts:

- Signing: SignPath Foundation signs open-source projects for free
  (https://signpath.org). Once accepted, a step in `release.yml` would send the
  exe for signing before the zip is made. Azure's signing service and bought
  certificates cost money and need an identity check.
- VirusTotal: upload the published zip at https://www.virustotal.com (or use
  its `vt` tool). The result page is public. If a scanner flags it, report a
  false positive to that vendor. Uploading shares the file with VirusTotal's
  partners, which is fine once it's published.

## 6. The build on GitHub

`.github\workflows\build.yml` runs `scripts\build.ps1 -Test` on every push and
pull request, in four jobs (`-Werror` is in `CMakeLists.txt`, so a warning
fails there too):

- the winlibs GCC 13.2 of section 1, checked against its SHA-256, on the
  newest Windows runner, on Windows Server 2022, and on Windows 11 on ARM
  (running the x64 exe, as users there do);
- MSYS2's current GCC on the newest Windows, to catch new warnings early.

Each job keeps the exe and the logs.

## 7. When something goes wrong

- "running scripts is disabled on this system": see PowerShell scripts in
  section 1.
- `tests\exe-checks.ps1` finds a path into your user folder: a build without
  CMake left out `-ffile-prefix-map` (section 2).
- Explorer still shows an old icon: Windows caches icons; it catches up after a
  while.
- The program stopped on a bug or a failed runtime check: the last line of
  `%TEMP%\qoqdir-crash.log` says why.

The sources also cross-build on Linux with MinGW-w64, and Wine can run the
tests, but only as a quick check.
