# Isolated test of the gizmo on several selected objects (own build, posted messages, scratch folders; never writes
# to the game, never starts while nfsw.exe runs). FRS_TEST_REDO turns on the commands only the tests send
# (ui/UndoRegistry.h): three copies of a map object placed around it and selected, seen from above; each selected
# object's position, heading and scale logged; one gizmo drag sent to the view as mouse messages (Viewport::
# TestGizmoDrag: X arrow 5 m, Z ring 90 degrees with Ctrl, X box twice as far out with Ctrl), let go, or called off
# with Esc or the right button.
#  For each of move, rotate about the group's centre, rotate each about its own origin, scale each, scale about the
#  centre: the drag, what it did to all three, one more step to undo, Ctrl+Z puts all three back, Ctrl+Y does it
#  again, Ctrl+Z. Then Esc and the right button in mid-drag leave all three as they were and no step. Then a
#  screenshot of the editor per pivot mode, and the same group rotate and move on two copies and the map object.
# Usage: test_gizmo_multi.ps1 -Out <scratch folder> [-Exe <bin folder>] [-Game <Need for Speed World folder>] [-LockScript <lock script>]
param([Parameter(Mandatory = $true)][string]$Out, [string]$Exe,
      [string]$Game = (& "$PSScriptRoot\game.ps1"), [string]$LockScript = $env:FRS_GAME_LOCK,
      [string]$LockOwner = 'gizmo')
if (-not $Exe) { $Exe = Join-Path (Split-Path (Split-Path (Split-Path $MyInvocation.MyCommand.Path))) 'build\bin\Release' }
if (Get-Process nfsw -ErrorAction SilentlyContinue) { "nfsw.exe is running: not starting the editor"; return }
$log = "$Exe\FRSWorldEditor.log"
Add-Type -ReferencedAssemblies System.Drawing @'
using System;
using System.Drawing;
using System.Runtime.InteropServices;
public static class Gz {
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint msg, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc proc, IntPtr l);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassNameW(IntPtr h, System.Text.StringBuilder b, int n);
    [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
    public struct RECT { public int L, T, R, B; }
    public static IntPtr MainOf(uint pid) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((h, l) => { uint owner; GetWindowThreadProcessId(h, out owner); if (owner != pid) return true;
            var b = new System.Text.StringBuilder(128); GetClassNameW(h, b, 128);
            if (b.ToString() == "FRSWorldEditor.MainWindow") { found = h; return false; } return true; }, IntPtr.Zero);
        return found;
    }
    public static void Save(IntPtr h, string path) {
        RECT r; GetWindowRect(h, out r);
        using (var bmp = new Bitmap(r.R - r.L, r.B - r.T)) {
            using (var g = Graphics.FromImage(bmp)) { IntPtr dc = g.GetHdc(); PrintWindow(h, dc, 2); g.ReleaseHdc(dc); }
            bmp.Save(path);
        }
    }
}
'@
[Gz]::SetProcessDPIAware() | Out-Null
function Unlink($path) { if (Test-Path $path) { cmd /c rmdir "$path" | Out-Null } }
# With -LockScript (or FRS_GAME_LOCK), a script that holds a lock on the game (<script> acquire|release -Owner <name>,
# exit code 0 when taken), the run takes it and stops when someone else holds it.
function Guard {
    if (Get-Process nfsw -ErrorAction SilentlyContinue) { throw "nfsw.exe started: stopped" }
    if (-not $LockScript) { return }
    powershell -File $LockScript acquire -Owner $LockOwner -Purpose 'editor gizmo test' -WaitSeconds 600 | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "the game lock is someone else's: stopped" }
}
function Run([uint32]$id, [string]$done, [int]$settle = 1) {
    if (Get-Process nfsw -ErrorAction SilentlyContinue) { throw "nfsw.exe started: stopped" }
    $before = @(Select-String -Path $log -Pattern $done).Count
    [Gz]::PostMessageW($main, 0x0111, [IntPtr]$id, [IntPtr]::Zero) | Out-Null
    $deadline = (Get-Date).AddMinutes(2)
    while ((Get-Date) -lt $deadline -and -not $p.HasExited -and @(Select-String -Path $log -Pattern $done).Count -le $before) {
        Start-Sleep -Milliseconds 300
    }
    Start-Sleep -Seconds $settle
}
function Last($pattern) { (Select-String -Path $log -Pattern $pattern | Select-Object -Last 1).Line }
$failed = 0
function Check([bool]$ok, [string]$what) { if ($ok) { "   ok   $what" } else { "   FAIL $what"; $script:failed++ } }
$inv = [Globalization.CultureInfo]::InvariantCulture
# Each selected object as the state command logs it: @{ x; y; z; h (heading, degrees); s (scale) }.
function Objects {
    Run $stateCmd 'gizmo test: state' 0
    $line = Last 'gizmo test: state'
    @(($line -split '\|') | Select-Object -Skip 1 | ForEach-Object {
        $v = @($_.Trim() -split ' ' | ForEach-Object { [double]::Parse($_, $inv) })
        [pscustomobject]@{ x = $v[0]; y = $v[1]; z = $v[2]; h = $v[3]; s = $v[4] }
    })
}
function Steps {
    Run $redoStateCmd 'redo test: objects' 0
    if ((Last 'redo test: objects') -match ', (\d+) to undo, (\d+) to redo') { [int]$Matches[1] } else { -1 }
}
function Fmt($objs) { ($objs | ForEach-Object { [string]::Format($inv, '({0:F2} {1:F2} {2:F2} h{3:F1} s{4:F3})', $_.x, $_.y, $_.z, $_.h, $_.s) }) -join ' ' }
function Turn($a, $b) { $d = ($b - $a) % 360; if ($d -gt 180) { $d -= 360 }; if ($d -le -180) { $d += 360 }; $d }
function Same($a, $b, [double]$tol = 0.01) {
    if ($a.Count -ne $b.Count) { return $false }
    for ($i = 0; $i -lt $a.Count; $i++) {
        if ([math]::Abs($a[$i].x - $b[$i].x) -gt $tol -or [math]::Abs($a[$i].y - $b[$i].y) -gt $tol -or
            [math]::Abs($a[$i].z - $b[$i].z) -gt $tol -or [math]::Abs((Turn $a[$i].h $b[$i].h)) -gt 0.05 -or
            [math]::Abs($a[$i].s - $b[$i].s) -gt 0.001) { return $false }
    }
    $true
}
function Centre($objs) {
    $n = $objs.Count
    [pscustomobject]@{ x = ($objs | Measure-Object x -Sum).Sum / $n; y = ($objs | Measure-Object y -Sum).Sum / $n; z = ($objs | Measure-Object z -Sum).Sum / $n }
}
# What one drag did to the objects, against what it should have.
function Verify([string]$kind, $before, $after) {
    $c = Centre $before
    $ok = $after.Count -eq $before.Count -and $before.Count -ge 2
    $detail = ''
    switch ($kind) {
        'move' {
            $dx = $after[0].x - $before[0].x; $dy = $after[0].y - $before[0].y; $dz = $after[0].z - $before[0].z
            for ($i = 0; $i -lt $before.Count; $i++) {
                $ok = $ok -and [math]::Abs($after[$i].x - $before[$i].x - $dx) -lt 0.01 -and [math]::Abs($after[$i].y - $before[$i].y - $dy) -lt 0.01 -and
                      [math]::Abs($after[$i].z - $before[$i].z - $dz) -lt 0.01 -and [math]::Abs((Turn $before[$i].h $after[$i].h)) -lt 0.05 -and
                      [math]::Abs($after[$i].s - $before[$i].s) -lt 0.001
            }
            $ok = $ok -and [math]::Sqrt($dx * $dx + $dy * $dy + $dz * $dz) -gt 3
            $detail = [string]::Format($inv, 'all shifted by ({0:F3} {1:F3} {2:F3})', $dx, $dy, $dz)
        }
        { $_ -in 'rotate group', 'rotate each' } {
            $t = Turn $before[0].h $after[0].h
            $ok = $ok -and [math]::Abs([math]::Abs($t) - 90) -lt 0.05
            $r = $t * [math]::PI / 180; $cs = [math]::Cos($r); $sn = [math]::Sin($r)
            for ($i = 0; $i -lt $before.Count; $i++) {
                $ok = $ok -and [math]::Abs((Turn $before[$i].h $after[$i].h) - $t) -lt 0.05 -and [math]::Abs($after[$i].s - $before[$i].s) -lt 0.001
                if ($kind -eq 'rotate group') {
                    $ox = $before[$i].x - $c.x; $oy = $before[$i].y - $c.y
                    $ok = $ok -and [math]::Abs($after[$i].x - ($c.x + $ox * $cs - $oy * $sn)) -lt 0.01 -and
                          [math]::Abs($after[$i].y - ($c.y + $ox * $sn + $oy * $cs)) -lt 0.01 -and [math]::Abs($after[$i].z - $before[$i].z) -lt 0.01
                } else {
                    $ok = $ok -and [math]::Abs($after[$i].x - $before[$i].x) -lt 0.01 -and [math]::Abs($after[$i].y - $before[$i].y) -lt 0.01 -and
                          [math]::Abs($after[$i].z - $before[$i].z) -lt 0.01
                }
            }
            $detail = [string]::Format($inv, 'each turned {0:F2} degrees; {1}', $t,
                $(if ($kind -eq 'rotate group') { 'positions turned the same about the centre' } else { 'positions kept' }))
        }
        { $_ -in 'scale group', 'scale each' } {
            $k = $after[0].s / $before[0].s
            $ok = $ok -and [math]::Abs($k - 2) -lt 0.06
            for ($i = 0; $i -lt $before.Count; $i++) {
                $ok = $ok -and [math]::Abs($after[$i].s / $before[$i].s - $k) -lt 0.001 -and [math]::Abs((Turn $before[$i].h $after[$i].h)) -lt 0.05
                if ($kind -eq 'scale group') {
                    $ok = $ok -and [math]::Abs($after[$i].x - ($c.x + ($before[$i].x - $c.x) * $k)) -lt 0.01 -and
                          [math]::Abs($after[$i].y - ($c.y + ($before[$i].y - $c.y) * $k)) -lt 0.01 -and
                          [math]::Abs($after[$i].z - ($c.z + ($before[$i].z - $c.z) * $k)) -lt 0.01
                } else {
                    $ok = $ok -and [math]::Abs($after[$i].x - $before[$i].x) -lt 0.01 -and [math]::Abs($after[$i].y - $before[$i].y) -lt 0.01 -and
                          [math]::Abs($after[$i].z - $before[$i].z) -lt 0.01
                }
            }
            $detail = [string]::Format($inv, 'each scaled x{0:F4}; {1}', $k,
                $(if ($kind -eq 'scale group') { 'distances from the centre x the same' } else { 'positions kept' }))
        }
    }
    Check $ok "$kind : $detail"
}
# One kept drag: what it did, one step more, Ctrl+Z puts every object back, Ctrl+Y does it again, Ctrl+Z.
function Case([string]$kind, [uint32]$mode, [uint32]$pivot) {
    "--- $kind"
    Run $pivot 'gizmo pivot:' 0
    [Gz]::PostMessageW($main, 0x0111, [IntPtr]$mode, [IntPtr]::Zero) | Out-Null; Start-Sleep -Milliseconds 500
    $before = Objects; $n0 = Steps
    Run $dragCmd 'gizmo test: drag' 1
    "  $(Last 'gizmo test: drag')"
    $after = Objects; $n1 = Steps
    "  before: $(Fmt $before)"
    "  after:  $(Fmt $after)"
    Verify $kind $before $after
    Check ($n1 -eq $n0 + 1) "one drag of $($before.Count) objects is one step to undo ($n0 -> $n1)"
    Run $undo '\bundo: (class|struct|nothing)' 1
    Check (Same $before (Objects)) "Ctrl+Z puts all $($before.Count) back ($(Last '\bundo: (class|struct|nothing)'))"
    Run $redo '\bredo: (class|struct|nothing)' 1
    Check (Same $after (Objects)) "Ctrl+Y does it again to all $($before.Count)"
    Run $undo '\bundo: (class|struct|nothing)' 1
    Check (Same $before (Objects)) 'Ctrl+Z again: back as before'
}
function Cancel([string]$how, [uint32]$cmd) {
    "--- called off with $how (scale about the centre)"
    Run $pivotGroup 'gizmo pivot:' 0
    [Gz]::PostMessageW($main, 0x0111, [IntPtr]$scale, [IntPtr]::Zero) | Out-Null; Start-Sleep -Milliseconds 500
    $before = Objects; $n0 = Steps
    Run $cmd 'gizmo test: drag' 1
    "  $(Last 'gizmo test: drag')"
    $after = Objects; $n1 = Steps
    Check ((Last 'gizmo test: drag') -match '; grabbed$' -and (Same $before $after) -and $n1 -eq $n0) "$how in mid-drag: all $($before.Count) as they were, no step ($n0 -> $n1)"
}

$undo = 40420; $redo = 40421; $move = 40416; $rotate = 40417; $scale = 40418
$pivotGroup = 40425; $pivotEach = 40426
$redoStateCmd = 44904; $placeCmd = 44909; $stateCmd = 44910; $dragCmd = 44911; $escCmd = 44912; $rightCmd = 44913; $mixedCmd = 44914

# --- scratch: the game is a junction to the game's TRACKS and GLOBAL (read only); writes go to $Out\tracks ---
New-Item -ItemType Directory -Force "$Out\game", "$Out\tracks" | Out-Null
Unlink "$Out\game\TRACKS"; Unlink "$Out\game\GLOBAL"
cmd /c mklink /J "$Out\game\TRACKS" "$Game\TRACKS" | Out-Null
cmd /c mklink /J "$Out\game\GLOBAL" "$Game\GLOBAL" | Out-Null
if (-not (Test-Path "$Out\game\nfsw.exe")) { New-Item -ItemType File "$Out\game\nfsw.exe" | Out-Null }
$env:FRS_GAME_FOLDER = "$Out\game"
$env:FRS_WRITE_TRACKS = "$Out\tracks"
$env:FRS_TEST_REDO = '1'

Guard
try {
    Get-Process FRSWorldEditor -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$Exe*" } | Stop-Process -Force
    Remove-Item $log -ErrorAction SilentlyContinue
    $p = Start-Process "$Exe\FRSWorldEditor.exe" -WorkingDirectory $Exe -PassThru
    $deadline = (Get-Date).AddMinutes(8)
    while ((Get-Date) -lt $deadline -and -not $p.HasExited) {
        if ((Test-Path $log) -and (Select-String -Path $log -Pattern 'region loaded' -Quiet)) { break }
        Start-Sleep -Seconds 2
    }
    Start-Sleep -Seconds 4
    $main = [Gz]::MainOf([uint32]$p.Id)
    if ($main -eq [IntPtr]::Zero) { "editor window not found"; $failed++; return }
    [Gz]::ShowWindow($main, 3) | Out-Null
    Start-Sleep -Seconds 2

    Run $placeCmd 'gizmo test: placed' 2
    "  $(Last 'gizmo test: placed')"
    Case 'move' $move $pivotGroup
    Case 'rotate group' $rotate $pivotGroup
    Case 'rotate each' $rotate $pivotEach
    Case 'scale each' $scale $pivotEach
    Case 'scale group' $scale $pivotGroup
    Cancel 'Esc' $escCmd
    Cancel 'the right button' $rightCmd

    "--- screenshots: rotate gizmo on the three copies, one per pivot mode"
    [Gz]::PostMessageW($main, 0x0111, [IntPtr]$rotate, [IntPtr]::Zero) | Out-Null
    foreach ($pair in @(@($pivotGroup, 'group'), @($pivotEach, 'each'))) {
        Run $pair[0] 'gizmo pivot:' 3
        $png = "$Out\gizmo-pivot-$($pair[1]).png"
        [Gz]::Save($main, $png)
        "  $png ($((Get-Item $png).Length) bytes); $(Last 'gizmo pivot:')"
    }

    "--- two copies and the map object (Ctrl-clicked)"
    Run $mixedCmd 'gizmo test: mixed' 1
    $mixed = Last 'gizmo test: mixed'
    "  $mixed"
    Check ($mixed -match 'selection 3: 2 placed, 1 the map object') 'mixed selection of two placed objects and one of the map'
    if ($mixed -match 'selection 3: 2 placed, 1 the map object') {
        Case 'rotate group' $rotate $pivotGroup
        Case 'move' $move $pivotGroup
    }
} finally {
    if ($p -and -not $p.HasExited) { $p.CloseMainWindow() | Out-Null; if (-not $p.WaitForExit(20000)) { $p.Kill() } }
    Start-Sleep -Seconds 1
    Get-Process FRSWorldEditor -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$Exe*" } | Stop-Process -Force
    if ($LockScript) { powershell -File $LockScript release -Owner $LockOwner | Out-Null }
    Unlink "$Out\game\TRACKS"; Unlink "$Out\game\GLOBAL"
    $tracks = @(Get-ChildItem "$Out\tracks" -Recurse -File -ErrorAction SilentlyContinue).Count
    "editor closed; $tracks files written to the scratch tracks folder"
    if ($failed) { "FAILED: $failed checks" } else { "all checks passed" }
}
