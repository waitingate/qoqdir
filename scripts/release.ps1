# Makes a release from the last commit. It builds it in a clean copy, runs the unit tests, the exe checks and the CLI
# checks on the exe that ships, and the self-test (on qoqdir-test.exe, the same compiled app plus the self-test). It
# leaves in release\ the zip to publish with its SHA-256 (printed, and in a .sha256 file to publish beside it), and a
# debug copy of the exe to keep: the shipped exe with its symbols, which turns crash-log offsets into source lines (see
# src/crashlog.cpp). Needs the build tools on the PATH, or where the build guide puts them (find-tools.ps1). The release
# workflow on GitHub runs it on a version's tag (docs/BUILDING.md, section 5).
#     powershell -File scripts\release.ps1
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot)   # the repository
# The C++ flags name the build folder (release\work) in a list that is split at spaces.
if ($PWD.Path.Contains(' ')) {
    throw "Move the repository to a path without spaces first: the build flags name a folder in it, split at spaces."
}
# A build setting left in the environment would change the shipped exe where no check can see it: a compiler flag or
# launcher CMake reads, another toolchain, or a folder GCC searches. Refuse to build with any of them set.
foreach ($name in (Get-ChildItem Env:).Name) {
    if ($name -match '^CMAKE_\w+_(COMPILER|LINKER)_LAUNCHER$' -or
        $name -in 'CC', 'CXX', 'CFLAGS', 'CXXFLAGS', 'LDFLAGS', 'RC', 'RCFLAGS', 'CMAKE_TOOLCHAIN_FILE', 'CPATH',
            'C_INCLUDE_PATH', 'CPLUS_INCLUDE_PATH', 'LIBRARY_PATH', 'GCC_EXEC_PREFIX', 'COMPILER_PATH') {
        throw "Unset $name first: it would change the shipped exe, and no check would catch it."
    }
}
. "$PSScriptRoot\find-tools.ps1"
if (git status --porcelain) { throw 'Commit your changes first: a release is built from the last commit.' }
$header = Get-Content src\version.h -Raw
$version = [regex]::Match($header, 'QOQDIR_VERSION "([^"]+)"').Groups[1].Value
# The two lines that hold the version must agree: the exe's Properties come from both, the help box and crash log
# from the first.
$numbers = [regex]::Match($header, 'QOQDIR_VERSION_NUMBERS (\d+), (\d+), (\d+)').Groups[1..3].Value -join '.'
if ($numbers -ne $version) { throw "The versions differ: version.h says $version and $numbers." }
$out = Join-Path $PWD 'release'
# Don't overwrite a version that was already built: raise the version first (a released one is tagged, or its files
# are still in release\). Rebuilding the same number would make a different exe carry it and replace the debug copy.
$zip = Join-Path $out "qoqdir-$version.zip"
$tag = git tag --list "v$version"
if ((Test-Path $zip) -or ($tag -and (git rev-parse "v$version^{commit}") -ne (git rev-parse HEAD))) {
    throw "Version $version already built: raise it first (it is in release\, or tagged on another commit)."
}
$work = Join-Path $out 'work'
if (Test-Path $work) { Remove-Item $work -Recurse -Force }
$tests = "$work\src\tests"
function Check([string]$step) { if ($LASTEXITCODE) { throw "$step failed" } }

git clone --quiet . "$work\src"; Check 'git clone'
# Release's -Os (two files keep -O2, CMakeLists.txt), plus -g for the debug copy. Paths in it start at the work folder,
# and GCC doesn't record its command line, so the debug copy names no folder on this PC.
$flags = "-Os -g -DNDEBUG -gno-record-gcc-switches -ffile-prefix-map=$($work -replace '\\', '/')=."
cmake -S "$work\src" -B "$work\build" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo "-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=$flags"
Check 'cmake'
cmake --build "$work\build"; Check 'build'
& "$work\build\unit_tests.exe"; Check 'unit tests'
$exe = "$work\qoqdir.exe"
strip -o $exe "$work\build\qoqdir.exe"; Check 'strip'
RunScript "$tests\exe-checks.ps1" -Exe $exe; Check 'exe checks'
RunScript "$tests\cli-checks.ps1" -Exe $exe; Check 'CLI checks'
RunScript "$tests\watch-windows.ps1" -Exe "$work\build\qoqdir-test.exe" -Log $selfTestLog; Check 'self-test'

# The zip holds the exe, README, LICENSE and the notices for what else is in the exe.
Compress-Archive -Force -DestinationPath $zip -Path "$work\src\README.md", "$work\src\LICENSE", $exe,
    "$work\src\THIRD-PARTY-NOTICES.txt"
Copy-Item "$work\build\qoqdir.exe" "$out\qoqdir-$version-debug.exe" -Force
Remove-Item $work -Recurse -Force
# The SHA-256 for the release notes, as Get-FileHash shows it, and in a file to publish beside the zip, as sha256sum
# reads it ("<hash>  <name>").
$hash = (Get-FileHash $zip -Algorithm SHA256).Hash
[IO.File]::WriteAllText("$zip.sha256", "$($hash.ToLower())  qoqdir-$version.zip`n")
"$zip"; "SHA-256: $hash"
