# In-game check of the road graph a bake writes (src/nfs/WorldRoadGraph.cpp), on the game's own files, undone at the end.
#   backup   TRACKS (top level + frs-original top level, names of its meshes/textures) and the editor's nfsw-models
#   bake     adds a short test road beside a road of the game's to the network, runs the editor's Roads > Bake
#   verify   verify_roadgraph.py and verify_table.py on the game's files
#   game     starts the game (-Launch, a command line that starts it and enters the world on its own), waits for
#            the world, compares the road tables in the game's memory with the file, lets it run, closes it
#   restore  puts everything back as backed up and compares
# The caller makes sure nobody else uses the game meanwhile and runs one stage at a time. The game folder comes from
# game.ps1 (FRS_GAME_FOLDER), the launch command from FRS_GAME_LAUNCH unless -Launch is given.
param([Parameter(Mandatory = $true)][ValidateSet('backup', 'bake', 'verify', 'game', 'restore')][string]$Stage,
      [string]$Backup = "$env:TEMP\frs-ingame-graph",
      [string]$Game = (& "$PSScriptRoot\game.ps1"), [string]$Exe = "$(Split-Path (Split-Path $PSScriptRoot))\build\bin\Release",
      [string]$Launch = $env:FRS_GAME_LAUNCH, [int]$RunSeconds = 90)
$tracks = "$Game\TRACKS"; $fo = "$tracks\frs-original"; $models = "$Exe\nfsw-models"; $tools = $PSScriptRoot
$log = "$Exe\FRSWorldEditor.log"

if ($Stage -eq 'backup') {
    if (Get-Process nfsw, FRSWorldEditor -ErrorAction SilentlyContinue) { 'game or editor running: stopped'; exit 1 }
    if (Test-Path "$Backup\done.txt") { 'a backup is already there: restore it first'; exit 1 }
    New-Item -ItemType Directory -Force "$Backup\tracks", "$Backup\frs-original", "$Backup\nfsw-models" | Out-Null
    robocopy $tracks "$Backup\tracks" /LEV:1 /R:1 /W:1 /NFL /NDL /NJH /NP | Select-Object -Last 4
    robocopy $fo "$Backup\frs-original" /LEV:1 /R:1 /W:1 /NFL /NDL /NJH /NP | Select-Object -Last 4
    robocopy $models "$Backup\nfsw-models" /E /R:1 /W:1 /NFL /NDL /NJH /NP | Select-Object -Last 4
    foreach ($d in 'meshes', 'textures') { Get-ChildItem "$fo\$d" -Recurse -File | ForEach-Object { $_.FullName.Substring($fo.Length) } | Set-Content "$Backup\$d-names.txt" }
    Get-ChildItem $tracks, $fo -File | ForEach-Object { '{0} {1} {2}' -f $_.Length, $_.LastWriteTimeUtc.Ticks, $_.FullName.Substring($tracks.Length) } | Set-Content "$Backup\done.txt"
    "backup: $((Get-Content "$Backup\done.txt").Count) files listed in $Backup"
    exit 0
}

if ($Stage -eq 'bake') {
    if (-not (Test-Path "$Backup\done.txt")) { 'no backup: stopped'; exit 1 }
    if (Get-Process nfsw, FRSWorldEditor -ErrorAction SilentlyContinue) { 'game or editor running: stopped'; exit 1 }
    # The test road of test_roadbake.ps1: both ends within 30 m of a road of the game's, so both join it.
    Add-Content -Path "$models\roads-L5RA.txt" -Encoding ascii -Value @(
        'node 9001 6642 -1250 128.6 0 0', 'node 9002 6646 -1282 128.1 0 0',
        'segment 9001 9001 9002 1 1 3.5 10 RDP_LANEA_YS_AA_KT RDP_LANEB_WD_AA_KT 2 0.15 ARC_SIDEWALK_E 0 0 1 ARC_BARRIERTYPEFWY_WH 4 0')
    Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Lg {
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint msg, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc proc, IntPtr l);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassNameW(IntPtr h, System.Text.StringBuilder b, int n);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetDlgItemTextW(IntPtr h, int id, System.Text.StringBuilder b, int n);
    public static IntPtr Find(uint pid, string cls, bool close, out string text) {
        IntPtr found = IntPtr.Zero; string t = null;
        EnumWindows((h, l) => { uint owner; GetWindowThreadProcessId(h, out owner); if (owner != pid) return true;
            var b = new System.Text.StringBuilder(128); GetClassNameW(h, b, 128);
            if (b.ToString() != cls) return true;
            var s = new System.Text.StringBuilder(2048); GetDlgItemTextW(h, 0xFFFF, s, 2048); t = s.ToString();
            found = h; if (close) PostMessageW(h, 0x0010, IntPtr.Zero, IntPtr.Zero); return false; }, IntPtr.Zero);
        text = t; return found;
    }
}
'@
    $p = Start-Process "$Exe\FRSWorldEditor.exe" -WorkingDirectory $Exe -PassThru
    Start-Sleep 3
    $deadline = (Get-Date).AddMinutes(8)
    while ((Get-Date) -lt $deadline -and -not $p.HasExited -and -not (Select-String -Path $log -Pattern 'region loaded' -Quiet -ErrorAction SilentlyContinue)) { Start-Sleep 2 }
    Start-Sleep 6
    $text = $null; $main = [Lg]::Find([uint32]$p.Id, 'FRSWorldEditor.MainWindow', $false, [ref]$text)
    if ($main -eq [IntPtr]::Zero -or $p.HasExited) { 'editor window not found'; if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }; exit 1 }
    [Lg]::PostMessageW($main, 0x0111, [IntPtr]47106, [IntPtr]::Zero) | Out-Null
    $done = 'roads: baked|nothing was baked|could not|Could not'
    $deadline = (Get-Date).AddMinutes(15)
    while ((Get-Date) -lt $deadline -and -not $p.HasExited -and -not (Select-String -Path $log -Pattern $done -Quiet)) {
        $null = [Lg]::Find([uint32]$p.Id, '#32770', $true, [ref]$text); if ($text) { "  MESSAGE: $($text -replace "`r?`n", ' | ')" }
        Start-Sleep 2
    }
    Start-Sleep 8
    $null = [Lg]::Find([uint32]$p.Id, '#32770', $true, [ref]$text); if ($text) { "  MESSAGE: $($text -replace "`r?`n", ' | ')" }
    Select-String -Path $log -Pattern 'roads: \d+ roads|road graph|road segments listed|NFS World save|roads: baked|nothing was baked|ould not|stall: the window' |
        Select-Object -Last 16 | ForEach-Object { '  ' + $_.Line.Substring(0, [Math]::Min(300, $_.Line.Length)) }
    Start-Sleep 2
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
    exit 0
}

if ($Stage -eq 'verify') {
    '--- verify_roadgraph'; python "$tools\verify_roadgraph.py" "$fo\L5RA.BUN" "$tracks\L5RA.BUN" "$tracks\STREAML5RA_25000.BUN" | Select-Object -Last 8
    '--- verify_table';     python "$tools\verify_table.py" $tracks "$fo\L5RA.BUN" $fo $tracks | Select-Object -Last 3
    exit 0
}

if ($Stage -eq 'game') {
    if (Get-Process nfsw -ErrorAction SilentlyContinue) { 'a game is already running: stopped'; exit 1 }
    Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Mem {
    [DllImport("kernel32.dll")] public static extern IntPtr OpenProcess(uint access, bool inherit, int pid);
    [DllImport("kernel32.dll")] public static extern bool ReadProcessMemory(IntPtr h, IntPtr at, byte[] buffer, int size, out int read);
    [DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr h);
    [DllImport("psapi.dll")] public static extern bool EnumProcessModulesEx(IntPtr h, [Out] IntPtr[] modules, int cb, out int needed, uint filter);
    public static byte[] Read(IntPtr h, long at, int size) { var b = new byte[size]; int n; return ReadProcessMemory(h, (IntPtr)at, b, size, out n) && n == size ? b : null; }
    public static long Base(IntPtr h) { var m = new IntPtr[1]; int n; return EnumProcessModulesEx(h, m, IntPtr.Size, out n, 3) ? m[0].ToInt64() : 0; }
}
'@
    # What the file says the game must hold: counts and the last record of each grown table.
    $expect = python -I -c @"
import sys, struct
sys.path.insert(0, r'$tools')
import road_network as rn
p, base = rn.carp(open(r'$tracks\L5RA.BUN', 'rb').read())
r = rn.rows(p)
for tag in (b'RNnd', b'RNsg', b'RNrd'):
    kind, size, count, start, row = r[tag]
    s = rn.STRIDE[tag]
    print(tag.decode(), count, s, p[start + (count - 1) * s:start + count * s].hex())
"@
    $expect | ForEach-Object { "  file: $_" }
    if (-not $Launch) { 'no launch command: give -Launch or set FRS_GAME_LAUNCH'; exit 1 }
    Start-Process cmd -ArgumentList '/c', $Launch -WorkingDirectory $Game -WindowStyle Hidden
    $deadline = (Get-Date).AddMinutes(3); $g = $null
    while ((Get-Date) -lt $deadline -and -not $g) { Start-Sleep 2; $g = Get-Process nfsw -ErrorAction SilentlyContinue | Select-Object -First 1 }
    if (-not $g) { 'the game did not start'; exit 1 }
    "game pid $($g.Id)"
    $h = [Mem]::OpenProcess(0x0410, $false, $g.Id)
    # The world is in when the game has bound the road tables (0x6F1790 sets 0xD11FC0 at the region's load);
    # the game may go on into the safehouse, so the flow value (6 = world) is only noted.
    $flow = -1; $flows = @(); $deadline = (Get-Date).AddMinutes(5); $base = 0; $bound = 0
    while ((Get-Date) -lt $deadline -and -not $g.HasExited -and -not $bound) {
        Start-Sleep 3
        if (-not $base) { $base = [Mem]::Base($h) }
        if (-not $base) { continue }
        $b = [Mem]::Read($h, $base + 0xCFC730 - 0x400000, 4); if ($b) { $flow = [BitConverter]::ToInt32($b, 0); if ($flows -notcontains $flow) { $flows += $flow } }
        $b = [Mem]::Read($h, $base + 0xD11FC0 - 0x400000, 4); if ($b) { $bound = [BitConverter]::ToUInt32($b, 0) }
    }
    "road tables bound: $([bool]$bound); flow values seen: $($flows -join ', '); exited: $($g.HasExited); base 0x$('{0:X}' -f $base)"
    if ($bound -and -not $g.HasExited) {
        Start-Sleep 15
        $globals = @{ RNnd = 0xD11FBC; RNsg = 0xD11FC0; RNrd = 0xD11FC8 }
        foreach ($line in $expect) {
            $tag, $count, $stride, $hex = $line -split ' '
            $ptr = [Mem]::Read($h, $base + $globals[$tag] - 0x400000, 4)
            $table = if ($ptr) { [BitConverter]::ToUInt32($ptr, 0) } else { 0 }
            $rec = if ($table) { [Mem]::Read($h, [long]$table + ([int]$count - 1) * [int]$stride, [int]$stride) } else { $null }
            $got = if ($rec) { -join ($rec | ForEach-Object { $_.ToString('x2') }) } else { '(unreadable)' }
            # Run-time bits differ by design (flags of a segment, a road's gate byte): the first bytes are the identity.
            $same = $got.Length -ge 12 -and $got.Substring(0, 12) -eq $hex.Substring(0, 12)
            "  $tag record $([int]$count - 1) in the game: $got  -> $(if ($same) { 'the file''s' } else { 'NOT the file''s' })"
        }
        "running $RunSeconds s in the world..."
        Start-Sleep $RunSeconds
        $g.Refresh()
        "after $RunSeconds s: exited $($g.HasExited), responding $($g.Responding)"
        $b = [Mem]::Read($h, $base + 0xCFC730 - 0x400000, 4); if ($b) { "flow now $([BitConverter]::ToInt32($b, 0))" }
    }
    [Mem]::CloseHandle($h) | Out-Null
    if (-not $g.HasExited) { Stop-Process -Id $g.Id -Force; 'game closed' }
    exit 0
}

if ($Stage -eq 'restore') {
    if (-not (Test-Path "$Backup\done.txt")) { 'no backup to restore'; exit 1 }
    if (Get-Process nfsw, FRSWorldEditor -ErrorAction SilentlyContinue) { 'game or editor running: stopped'; exit 1 }
    # Top-level files back as they were (robocopy copies what differs); files the test made there are removed
    # by name (no /PURGE: it would take the folders the backup does not hold, frs-original among them).
    robocopy "$Backup\tracks" $tracks /LEV:1 /R:1 /W:1 /NFL /NDL /NJH /NP | Select-Object -Last 4
    robocopy "$Backup\frs-original" $fo /LEV:1 /R:1 /W:1 /NFL /NDL /NJH /NP | Select-Object -Last 4
    foreach ($pair in @(@("$Backup\tracks", $tracks), @("$Backup\frs-original", $fo))) {
        $had = [Collections.Generic.HashSet[string]]::new([string[]]@(Get-ChildItem $pair[0] -File | ForEach-Object Name), [StringComparer]::OrdinalIgnoreCase)
        $new = @(Get-ChildItem $pair[1] -File | Where-Object { -not $had.Contains($_.Name) })
        $new | Remove-Item -Force
        "$($pair[1]) : $($new.Count) files made by the test removed"
    }
    robocopy "$Backup\nfsw-models" $models /MIR /R:1 /W:1 /NFL /NDL /NJH /NP | Select-Object -Last 4
    foreach ($d in 'meshes', 'textures') {
        $had = [Collections.Generic.HashSet[string]]::new([string[]](Get-Content "$Backup\$d-names.txt"))
        $new = @(Get-ChildItem "$fo\$d" -Recurse -File | Where-Object { -not $had.Contains($_.FullName.Substring($fo.Length)) })
        $new | Remove-Item -Force
        "$d : $($new.Count) files made by the test removed"
    }
    $now = Get-ChildItem $tracks, $fo -File | ForEach-Object { '{0} {1} {2}' -f $_.Length, $_.LastWriteTimeUtc.Ticks, $_.FullName.Substring($tracks.Length) }
    $diff = @(Compare-Object (Get-Content "$Backup\done.txt") $now)
    "restore: $($diff.Count) files differ from the backup's list"
    $diff | Select-Object -First 10 | ForEach-Object { "  $($_.SideIndicator) $($_.InputObject)" }
    if (-not $diff.Count) { Rename-Item "$Backup\done.txt" 'restored.txt'; 'restored: the game files are as backed up' }
    exit 0
}
