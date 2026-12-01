# Builds Qoqdir; with -Test it then runs every check, as is due before calling a change done (docs\BUILDING.md) and
# as the build on GitHub does. The tools come from the PATH, or else from where the guide puts them (find-tools.ps1).
#   powershell -File scripts\build.ps1          build\qoqdir.exe and build\qoqdir-test.exe
#   powershell -File scripts\build.ps1 -Test    then every check (docs\BUILDING.md, section 3)
param([switch]$Test)
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot)   # the repository
. "$PSScriptRoot\find-tools.ps1"
function Step([string]$name, [scriptblock]$run) {
    "== $name"
    & $run
    if ($LASTEXITCODE) { throw "$name failed" }
}

Step 'build' {   # any warning fails it (-Werror in CMakeLists.txt)
    cmake -S . -B build -G Ninja > $null
    if (-not $LASTEXITCODE) { cmake --build build }
}
if (-not $Test) { return }

Step 'unit tests' { build\unit_tests.exe }
Step 'exe checks' { RunScript tests\exe-checks.ps1 -Exe build\qoqdir.exe }
Step 'command-line checks' { RunScript tests\cli-checks.ps1 -Exe build\qoqdir.exe }
Step 'self-test' { RunScript tests\watch-windows.ps1 -Exe build\qoqdir-test.exe -Log $selfTestLog }
'all checks passed'
