# Times a Qoqdir build against another one on this PC: how long a start takes until a folder of 3,000 and one of
# 30,000 items is shown, the CPU time, memory and GDI/USER handles the window then holds, and on the 30,000 a resize
# with its repaint, a repaint of the whole window, a page scrolled in the list, a step of the mouse wheel there and a
# Page Down (which Windows shows in steps when list boxes scroll smoothly, as they do by default); then a start on the
# 30,000 in icons, with the same timings (5.4; "n/a" for a build without icons). Each window starts quietly
# (SW_SHOWNOACTIVATE), behind whatever has the focus, from its own copy and settings in %TEMP%\qoqdir-bench. The two
# take turns, round by round, so a busy moment hits both, and go first in turn: an exe timed against a copy of itself
# painted and scrolled 5 to 11% slower when it always went first. The table gives medians. A round whose window was
# minimized meanwhile is not counted (a minimized window paints nothing). Busy programs make every time longer: compare
# only numbers taken in one run.
#     powershell -File scripts\bench.ps1                     build\qoqdir.exe against the newest release zip
#     powershell -File scripts\bench.ps1 -Against D:\old\qoqdir.exe -Rounds 15
param([string]$Exe = 'build\qoqdir.exe', [string]$Against = '', [int]$Rounds = 9)
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot)   # the repository

Add-Type -TypeDefinition @'
using System; using System.Diagnostics; using System.Runtime.InteropServices; using System.Text;
public static class Bench {
  [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)] struct STARTUPINFO { public int cb; public string lpReserved, lpDesktop, lpTitle; public int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags; public short wShowWindow, cbReserved2; public IntPtr lpReserved2, hStdInput, hStdOutput, hStdError; }
  [StructLayout(LayoutKind.Sequential)] struct PROCESS_INFORMATION { public IntPtr hProcess, hThread; public int dwProcessId, dwThreadId; }
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode)] static extern bool CreateProcess(string app, StringBuilder cmd, IntPtr pa, IntPtr ta, bool inherit, uint flags, IntPtr env, string dir, ref STARTUPINFO si, out PROCESS_INFORMATION pi);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string cls, string title);
  [DllImport("user32.dll")] static extern IntPtr SendMessage(IntPtr h, uint msg, IntPtr wp, IntPtr lp);
  [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int hh, uint flags);
  [DllImport("user32.dll")] static extern bool RedrawWindow(IntPtr h, IntPtr rc, IntPtr rgn, uint flags);
  [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
  [DllImport("user32.dll")] public static extern int GetGuiResources(IntPtr process, int which);
  // INVALIDATE, ERASE, ALLCHILDREN, UPDATENOW, FRAME: all of the window painted again before the call returns.
  const uint Everything = 0x0001 | 0x0004 | 0x0080 | 0x0100 | 0x0400;
  // Starts a command line with a window that takes no focus (SW_SHOWNOACTIVATE). Returns the process id, 0 if none.
  public static int Start(string cmd, string dir) {
    var si = new STARTUPINFO(); si.cb = Marshal.SizeOf(si); si.dwFlags = 1; si.wShowWindow = 4;
    PROCESS_INFORMATION pi;
    if (!CreateProcess(null, new StringBuilder(cmd), IntPtr.Zero, IntPtr.Zero, false, 0, IntPtr.Zero, dir, ref si, out pi)) return 0;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess); return pi.dwProcessId;
  }
  static IntPtr List(IntPtr window) { return FindWindowEx(window, IntPtr.Zero, "SysListView32", null); }
  public static int View(IntPtr window) {   // LVM_GETVIEW: 0 icons, 1 details
    return (int)SendMessage(List(window), 0x108F, IntPtr.Zero, IntPtr.Zero);
  }
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode)]
  public static extern bool WritePrivateProfileString(string section, string key, string value, string file);
  public static int Items(IntPtr window) {   // the rows its list holds, -1 before there is one
    IntPtr list = List(window);
    return list == IntPtr.Zero ? -1 : SendMessage(list, 0x1004, IntPtr.Zero, IntPtr.Zero).ToInt32();   // LVM_GETITEMCOUNT
  }
  // Milliseconds per resize (two sizes in turn) with all of the window painted again.
  public static double Resizes(IntPtr window, int n) {
    var sw = Stopwatch.StartNew();
    for (int i = 0; i < n; i++) {
      SetWindowPos(window, IntPtr.Zero, 0, 0, i % 2 == 0 ? 1000 : 1200, i % 2 == 0 ? 700 : 820, 0x0002 | 0x0004 | 0x0010);
      RedrawWindow(window, IntPtr.Zero, IntPtr.Zero, Everything);
    }
    return sw.Elapsed.TotalMilliseconds / n;
  }
  public static double Repaints(IntPtr window, int n) {   // milliseconds per repaint of all of the window
    var sw = Stopwatch.StartNew();
    for (int i = 0; i < n; i++) RedrawWindow(window, IntPtr.Zero, IntPtr.Zero, Everything);
    return sw.Elapsed.TotalMilliseconds / n;
  }
  // Milliseconds per scroll down the list, painted: 500 pixels (way 0), a step of the wheel (1), Page Down (2).
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT rc);
  [StructLayout(LayoutKind.Sequential)] struct RECT { public int Left, Top, Right, Bottom; }
  public static double Scrolls(IntPtr window, int n, int way) {
    IntPtr list = List(window);
    RECT rc; GetWindowRect(list, out rc);
    var over = new IntPtr((((rc.Top + rc.Bottom) / 2) << 16) | (((rc.Left + rc.Right) / 2) & 0xFFFF));
    var sw = Stopwatch.StartNew();
    for (int i = 0; i < n; i++) {
      if (way == 0) SendMessage(list, 0x1014, IntPtr.Zero, new IntPtr(500));   // LVM_SCROLL
      if (way == 1) SendMessage(list, 0x020A, new IntPtr(unchecked((int)0xFF880000)), over);   // WM_MOUSEWHEEL, -120
      if (way == 2) SendMessage(list, 0x0115, new IntPtr(3), IntPtr.Zero);   // WM_VSCROLL, SB_PAGEDOWN
      RedrawWindow(list, IntPtr.Zero, IntPtr.Zero, 0x0100);
    }
    return sw.Elapsed.TotalMilliseconds / n;
  }
}
'@

$root = Join-Path $env:TEMP 'qoqdir-bench'
New-Item -ItemType Directory -Force $root | Out-Null

# The two programs, each copied to a folder of its own: its settings file and crash log stay there.
function Copied([string]$label, [string]$from) {
    $dir = Join-Path $root $label
    New-Item -ItemType Directory -Force (Join-Path $dir 'temp') | Out-Null
    $exe = Join-Path $dir 'qoqdir.exe'
    if ($from.EndsWith('.zip')) {
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $zip = [IO.Compression.ZipFile]::OpenRead((Resolve-Path $from).Path)
        try { $zip.Entries | Where-Object Name -eq 'qoqdir.exe' | ForEach-Object { [IO.Compression.ZipFileExtensions]::ExtractToFile($_, $exe, $true) } }
        finally { $zip.Dispose() }
    } else {
        Copy-Item -LiteralPath $from $exe -Force
    }
    $exe
}
if (-not $Against) {
    $Against = Get-ChildItem release -Filter 'qoqdir-*.zip' -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -match '^qoqdir-(\d+\.\d+\.\d+)\.zip$' } |
        Sort-Object { [version]($_.Name -replace '^qoqdir-|\.zip$') } | Select-Object -Last 1 -ExpandProperty FullName
    if (-not $Against) { throw 'No release zip in release\: name another build with -Against.' }
}
$otherLabel = if ($Against -match 'qoqdir-(\d+\.\d+\.\d+)\.zip$') { "v$($Matches[1])" } else { 'other' }
$programs = [ordered]@{ 'this build' = (Copied 'this-build' $Exe); $otherLabel = (Copied 'other' $Against) }

# The folders: plain files of a dozen types (each its own icon and type name) and some subfolders. Made once, kept.
function Folder([string]$name, [int]$files, [int]$folders) {
    $dir = Join-Path $root $name
    if ((Test-Path $dir) -and @(Get-ChildItem -LiteralPath $dir -Force).Count -eq $files + $folders) { return $dir }
    if (Test-Path $dir) { Remove-Item -LiteralPath $dir -Recurse -Force }
    New-Item -ItemType Directory $dir | Out-Null
    $types = '.txt', '.pdf', '.jpg', '.png', '.docx', '.xlsx', '.zip', '.cpp', '.md', '.log', '.csv', '.mp3'
    $words = 'report', 'photo', 'notes', 'data', 'draft'
    $random = [Random]::new(7)
    for ($i = 0; $i -lt $folders; $i++) { [void][IO.Directory]::CreateDirectory((Join-Path $dir ('folder {0:D4}' -f $i))) }
    for ($i = 0; $i -lt $files; $i++) {
        $file = 'file {0:D5} {1}{2}' -f $i, $words[$random.Next(5)], $types[$random.Next(12)]
        [IO.File]::WriteAllBytes((Join-Path $dir $file), [byte[]]::new($random.Next(5000)))
    }
    $dir
}
$folders = [ordered]@{ '3000' = (Folder '3k' 2950 50); '30000' = (Folder '30k' 29800 200) }   # keys as text: a number picks by place
# What a round starts each program on: the folder, and whether in icons. The paint timings are taken on the 30,000.
$starts = [ordered]@{ '3000' = @('3000', $false); '30000' = @('30000', $false); 'icons' = @('30000', $true) }

# One start of a program on a folder: the time until its list holds every item, what the window holds a moment later
# (icons and type names in), and on the big folder the paint timings. $null if the window was minimized meanwhile, or
# showed no icons when asked for them.
function Run([string]$exe, [string]$folder, [int]$items, [bool]$paint, [bool]$icons) {
    $env:TEMP = Join-Path (Split-Path $exe) 'temp'; $env:TMP = $env:TEMP
    $view = if ($icons) { '1' } else { '0' }   # in its settings (5.11)
    [void][Bench]::WritePrivateProfileString('Window', 'IconView', $view, (Join-Path (Split-Path $exe) 'qoqdir.ini'))
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $id = [Bench]::Start("`"$exe`" --tab=`"$folder`"", (Split-Path $exe))
    if (-not $id) { throw "can't start $exe" }
    $p = Get-Process -Id $id
    [void]$p.Handle   # kept open, so that its numbers can be read till the end
    $shown = $null
    while ($clock.ElapsedMilliseconds -lt 20000) {
        $p.Refresh()
        if ($p.HasExited) { break }
        if ($p.MainWindowHandle -ne [IntPtr]::Zero -and [Bench]::Items($p.MainWindowHandle) -eq $items) {
            $shown = $clock.ElapsedMilliseconds
            break
        }
        Start-Sleep -Milliseconds 5
    }
    Start-Sleep -Milliseconds 2000
    $p.Refresh()
    $window = $p.MainWindowHandle
    if ($icons -and [Bench]::View($window) -ne 0) { $shown = $null }
    $r = [ordered]@{ shown = $shown; cpu = $p.TotalProcessorTime.TotalMilliseconds; ws = $p.WorkingSet64 / 1MB
                     private = $p.PrivateMemorySize64 / 1MB; gdi = [Bench]::GetGuiResources($p.Handle, 0)
                     user = [Bench]::GetGuiResources($p.Handle, 1) }
    $minimized = [Bench]::IsIconic($window)
    if ($paint -and -not $minimized) {
        $r.resize = [Bench]::Resizes($window, 30)
        $r.repaint = [Bench]::Repaints($window, 30)
        $r.scroll = [Bench]::Scrolls($window, 30, 0)
        $r.wheel = [Bench]::Scrolls($window, 30, 1)
        $r.pagedown = [Bench]::Scrolls($window, 30, 2)
        $minimized = [Bench]::IsIconic($window)
    }
    [void]$p.CloseMainWindow()
    if (-not $p.WaitForExit(5000)) { $p.Kill(); [void]$p.WaitForExit(3000) }
    if ($minimized -or $null -eq $shown) { return $null }
    [pscustomobject]$r
}

"Timing $($programs.Keys -join ' and ') in $Rounds rounds (a warm-up first)..."
foreach ($exe in $programs.Values) {
    foreach ($s in $starts.Values) { [void](Run $exe $folders[$s[0]] $s[0] ($s[0] -eq '30000') $s[1]) }
}
$results = @{}
$labels = @($programs.Keys)
foreach ($label in $labels) { foreach ($k in $starts.Keys) { $results["$label $k"] = @() } }
for ($round = 0; $round -lt $Rounds; $round++) {
    $turn = if ($round % 2) { $labels[1], $labels[0] } else { $labels }
    foreach ($k in $starts.Keys) {
        $n, $icons = $starts[$k]
        foreach ($label in $turn) {
            $r = Run $programs[$label] $folders[$n] $n ($n -eq '30000') $icons
            if ($r) { $results["$label $k"] += $r }
        }
    }
}

function Median($values) {
    $sorted = @($values | Where-Object { $null -ne $_ } | Sort-Object)
    if (-not $sorted.Count) { return $null }
    $sorted[[int][math]::Floor($sorted.Count / 2)]
}
$lines = @(
    @('shown, 3,000 items', '3000', 'shown', 'ms', 0), @('shown, 30,000 items', '30000', 'shown', 'ms', 0),
    @('CPU time (30,000)', '30000', 'cpu', 'ms', 0), @('working set (30,000)', '30000', 'ws', 'MB', 1),
    @('private memory (30,000)', '30000', 'private', 'MB', 1), @('GDI handles', '30000', 'gdi', '', 0),
    @('USER handles', '30000', 'user', '', 0), @('resize + repaint', '30000', 'resize', 'ms', 1),
    @('repaint of the window', '30000', 'repaint', 'ms', 1), @('page scroll in the list', '30000', 'scroll', 'ms', 1),
    @('wheel step in the list', '30000', 'wheel', 'ms', 1), @('Page Down in the list', '30000', 'pagedown', 'ms', 1),
    @('shown, 30,000 in icons', 'icons', 'shown', 'ms', 0), @('repaint, in icons', 'icons', 'repaint', 'ms', 1),
    @('wheel step, in icons', 'icons', 'wheel', 'ms', 1), @('Page Down, in icons', 'icons', 'pagedown', 'ms', 1))
''
'{0,-26}{1,16}{2,16}{3,10}' -f '', $labels[0], $labels[1], 'change'
foreach ($line in $lines) {
    $name, $n, $field, $unit, $digits = $line
    $a = Median ($results["$($labels[0]) $n"] | ForEach-Object { $_.$field })
    $b = Median ($results["$($labels[1]) $n"] | ForEach-Object { $_.$field })
    $show = { param($v) if ($null -eq $v) { 'n/a' } else { "$([math]::Round($v, $digits)) $unit".Trim() } }
    $change = if ($a -and $b) { '{0:+0;-0;0}%' -f (100 * ($a - $b) / $b) } else { '' }
    '{0,-26}{1,16}{2,16}{3,10}' -f $name, (& $show $a), (& $show $b), $change
}
'{0,-26}{1,16}{2,16}' -f 'rounds counted', $results["$($labels[0]) 30000"].Count, $results["$($labels[1]) 30000"].Count
