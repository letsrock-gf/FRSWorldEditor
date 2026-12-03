# Isolated test of the gizmo on selected collision polygons (own build, posted messages, scratch folders; never writes
# to the game, never starts while nfsw.exe runs). FRS_TEST_REDO turns on the commands only the tests send
# (ui/UndoRegistry.h): a short barrier and two small pieces of ground near it selected with the collision shown, seen
# from above; each one's points logged (ground corners; a barrier's two ends as drawn and its stored heights); one gizmo
# drag sent to the view as mouse messages (Viewport::TestGizmoDrag: X arrow 5 m, Z ring 90 degrees with Ctrl, X box
# twice as far out with Ctrl), let go, or called off with Esc or the right button.
#  For each of move, rotate about the group's centre, rotate each about its own centre, scale each, scale about the
#  centre: what the drag did to every point against what it should have, one more step to undo, Ctrl+Z puts all back,
#  Ctrl+Y does it again, Ctrl+Z. Then Esc and the right button in mid-drag leave all as they were and no step. Then G
#  posted to the view: the gizmo turns to move, no modal move starts and the selection stays.
# Usage: test_gizmo_collision.ps1 -Out <scratch folder> [-Exe <bin folder>] [-Game <Need for Speed World folder>] [-LockScript <lock script>]
param([Parameter(Mandatory = $true)][string]$Out, [string]$Exe,
      [string]$Game = (& "$PSScriptRoot\game.ps1"), [string]$LockScript = $env:FRS_GAME_LOCK,
      [string]$LockOwner = 'gizmo-collision')
if (-not $Exe) { $Exe = Join-Path (Split-Path (Split-Path (Split-Path $MyInvocation.MyCommand.Path))) 'build\bin\Release' }
if (Get-Process nfsw -ErrorAction SilentlyContinue) { "nfsw.exe is running: not starting the editor"; return }
$log = "$Exe\FRSWorldEditor.log"
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class GzCollision {
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint msg, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc proc, IntPtr l);
    [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr parent, EnumProc proc, IntPtr l);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassNameW(IntPtr h, System.Text.StringBuilder b, int n);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
    static string ClassOf(IntPtr h) { var b = new System.Text.StringBuilder(128); GetClassNameW(h, b, 128); return b.ToString(); }
    public static IntPtr MainOf(uint pid) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((h, l) => { uint owner; GetWindowThreadProcessId(h, out owner); if (owner != pid) return true;
            if (ClassOf(h) == "FRSWorldEditor.MainWindow") { found = h; return false; } return true; }, IntPtr.Zero);
        return found;
    }
    public static IntPtr ViewOf(IntPtr main) {
        IntPtr found = IntPtr.Zero;
        EnumChildWindows(main, (h, l) => { if (ClassOf(h) == "FRSWorldEditor.Viewport") { found = h; return false; } return true; }, IntPtr.Zero);
        return found;
    }
}
'@
function Unlink($path) { if (Test-Path $path) { cmd /c rmdir "$path" | Out-Null } }
# With -LockScript (or FRS_GAME_LOCK), a script that holds a lock on the game (<script> acquire|release -Owner <name>,
# exit code 0 when taken), the run takes it and stops when someone else holds it.
function Guard {
    if (Get-Process nfsw -ErrorAction SilentlyContinue) { throw "nfsw.exe started: stopped" }
    if (-not $LockScript) { return }
    powershell -File $LockScript acquire -Owner $LockOwner -Purpose 'editor collision gizmo test' -WaitSeconds 600 | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "the game lock is someone else's: stopped" }
}
function Run([uint32]$id, [string]$done, [int]$settle = 1) {
    if (Get-Process nfsw -ErrorAction SilentlyContinue) { throw "nfsw.exe started: stopped" }
    $before = @(Select-String -Path $log -Pattern $done).Count
    [GzCollision]::PostMessageW($main, 0x0111, [IntPtr]$id, [IntPtr]::Zero) | Out-Null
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

# The state line: @{ undo; redo; gizmo; moving; found; polys = @(@{ b (barrier); pts = @(@(x, y, z)...); z = stored heights }) }
function State {
    Run $stateCmd 'collision gizmo test: state' 0
    $line = Last 'collision gizmo test: state'
    $head = ($line -split '\|')[0]
    $s = [pscustomobject]@{ undo = -1; redo = -1; gizmo = ''; moving = -1; found = ''; polys = @(); line = $head.Trim() }
    if ($head -match 'gizmo (\w+), moving (\d), found (\d+ \w+), (\d+) to undo, (\d+) to redo') {
        $s.gizmo = $Matches[1]; $s.moving = [int]$Matches[2]; $s.found = $Matches[3]; $s.undo = [int]$Matches[4]; $s.redo = [int]$Matches[5]
    }
    $s.polys = @(($line -split '\|') | Select-Object -Skip 1 | ForEach-Object {
        $parts = @($_.Trim() -split ' ')
        $v = @($parts | Select-Object -Skip 1 | ForEach-Object { [double]::Parse($_, $inv) })
        $barrier = $parts[0] -eq 'b'
        $n = if ($barrier) { 2 } else { [int](($v.Count) / 3) }
        $pts = @(for ($k = 0; $k -lt $n; $k++) { , @($v[3 * $k], $v[3 * $k + 1], $v[3 * $k + 2]) })
        [pscustomobject]@{ b = $barrier; pts = $pts; z = $(if ($barrier) { @($v[6..9]) } else { @() }) }
    })
    $s
}
function Fmt($polys) {
    ($polys | ForEach-Object {
        $tag = if ($_.b) { 'b' } else { 'g' }
        $tag + '[' + (($_.pts | ForEach-Object { [string]::Format($inv, '{0:F2} {1:F2} {2:F2}', $_[0], $_[1], $_[2]) }) -join ', ') + ']'
    }) -join ' '
}
# Same shapes: ground corners in 3D, a barrier's ends across the ground and its stored heights.
function Same($a, $b, [double]$tol = 0.02) {
    if ($a.Count -ne $b.Count -or $a.Count -eq 0) { return $false }
    for ($i = 0; $i -lt $a.Count; $i++) {
        if ($a[$i].pts.Count -ne $b[$i].pts.Count) { return $false }
        for ($k = 0; $k -lt $a[$i].pts.Count; $k++) {
            $dims = if ($a[$i].b) { 2 } else { 3 }
            for ($d = 0; $d -lt $dims; $d++) { if ([math]::Abs($a[$i].pts[$k][$d] - $b[$i].pts[$k][$d]) -gt $tol) { return $false } }
        }
        for ($k = 0; $k -lt $a[$i].z.Count; $k++) { if ($a[$i].z[$k] -ne $b[$i].z[$k]) { return $false } }
    }
    $true
}
function Mean($pts) {
    $sum = @(0.0, 0.0, 0.0)
    foreach ($q in $pts) { for ($d = 0; $d -lt 3; $d++) { $sum[$d] += $q[$d] } }
    @(($sum[0] / $pts.Count), ($sum[1] / $pts.Count), ($sum[2] / $pts.Count))
}
# What one drag did to every point, against what it should have.
function Verify([string]$kind, $before, $after) {
    $ok = $before.Count -eq 3 -and $after.Count -eq 3
    if (-not $ok) { Check $false "$kind : three polygons logged before and after"; return }
    $all = @(); foreach ($poly in $before) { $all += $poly.pts }
    $pivot = Mean $all
    $g = @($before | Where-Object { -not $_.b })[0]; $ga = @($after | Where-Object { -not $_.b })[0]
    $detail = ''
    # The change measured on the first ground polygon; every point is then checked against it.
    $d = @(($ga.pts[0][0] - $g.pts[0][0]), ($ga.pts[0][1] - $g.pts[0][1]), ($ga.pts[0][2] - $g.pts[0][2]))
    $e0 = @(($g.pts[1][0] - $g.pts[0][0]), ($g.pts[1][1] - $g.pts[0][1]), ($g.pts[1][2] - $g.pts[0][2]))
    $e1 = @(($ga.pts[1][0] - $ga.pts[0][0]), ($ga.pts[1][1] - $ga.pts[0][1]), ($ga.pts[1][2] - $ga.pts[0][2]))
    $angle = ([math]::Atan2($e1[1], $e1[0]) - [math]::Atan2($e0[1], $e0[0])) * 180 / [math]::PI
    while ($angle -gt 180) { $angle -= 360 }; while ($angle -le -180) { $angle += 360 }
    $k = [math]::Sqrt($e1[0] * $e1[0] + $e1[1] * $e1[1] + $e1[2] * $e1[2]) / [math]::Sqrt($e0[0] * $e0[0] + $e0[1] * $e0[1] + $e0[2] * $e0[2])
    switch -Wildcard ($kind) {
        'move' { $ok = $ok -and [math]::Sqrt($d[0] * $d[0] + $d[1] * $d[1] + $d[2] * $d[2]) -gt 3
                 $detail = [string]::Format($inv, 'all shifted by ({0:F3} {1:F3} {2:F3})', $d[0], $d[1], $d[2]) }
        'rotate*' { $ok = $ok -and [math]::Abs([math]::Abs($angle) - 90) -lt 0.05
                    $detail = [string]::Format($inv, 'turned {0:F3} degrees', $angle) }
        'scale*' { $ok = $ok -and [math]::Abs($k - 2) -lt 0.06
                   $detail = [string]::Format($inv, 'scaled x{0:F4}', $k) }
    }
    $r = $angle * [math]::PI / 180; $cs = [math]::Cos($r); $sn = [math]::Sin($r)
    $worst = 0.0
    for ($i = 0; $i -lt 3; $i++) {
        $c = if ($kind -like '*each') { Mean $before[$i].pts } else { $pivot }
        for ($j = 0; $j -lt $before[$i].pts.Count; $j++) {
            $q = $before[$i].pts[$j]; $o = @(($q[0] - $c[0]), ($q[1] - $c[1]), ($q[2] - $c[2]))
            $want = switch -Wildcard ($kind) {
                'move' { @(($q[0] + $d[0]), ($q[1] + $d[1]), ($q[2] + $d[2])) }
                'rotate*' { @(($c[0] + $o[0] * $cs - $o[1] * $sn), ($c[1] + $o[0] * $sn + $o[1] * $cs), $q[2]) }
                'scale*' { @(($c[0] + $o[0] * $k), ($c[1] + $o[1] * $k), ($c[2] + $o[2] * $k)) }
            }
            $dims = if ($before[$i].b) { 2 } else { 3 }
            for ($m = 0; $m -lt $dims; $m++) { $worst = [math]::Max($worst, [math]::Abs($after[$i].pts[$j][$m] - $want[$m])) }
        }
        if ($before[$i].b) { for ($m = 0; $m -lt 4; $m++) { $ok = $ok -and $after[$i].z[$m] -eq $before[$i].z[$m] } }
    }
    $ok = $ok -and $worst -lt 0.02
    $how = if ($kind -like '*each') { 'about each polygon''s own centre' } elseif ($kind -eq 'move') { 'every point the same' } else { 'about the group centre' }
    Check $ok ([string]::Format($inv, '{0} : {1}; {2}, worst point off by {3:F4} m; barrier heights kept', $kind, $detail, $how, $worst))
}
function Case([string]$kind, [uint32]$mode, [uint32]$pivot) {
    "--- $kind"
    Run $pivot 'gizmo pivot:' 0
    [GzCollision]::PostMessageW($main, 0x0111, [IntPtr]$mode, [IntPtr]::Zero) | Out-Null; Start-Sleep -Milliseconds 500
    $s0 = State
    Run $dragCmd 'gizmo test: drag' 1
    "  $(Last 'gizmo test: drag')"
    "  $(Last 'collision gizmo: ')"
    $s1 = State
    "  before: $(Fmt $s0.polys)"
    "  after:  $(Fmt $s1.polys)"
    Verify $kind $s0.polys $s1.polys
    Check ($s1.undo -eq $s0.undo + 1) "one drag of 3 polygons is one step to undo ($($s0.undo) -> $($s1.undo))"
    Run $undo '\bundo: (class|struct|nothing)' 1
    Check (Same $s0.polys (State).polys) "Ctrl+Z puts all 3 back ($(Last '\bundo: (class|struct|nothing)'))"
    Run $redo '\bredo: (class|struct|nothing)' 1
    Check (Same $s1.polys (State).polys) "Ctrl+Y does it again to all 3 ($(Last '\bredo: (class|struct|nothing)'))"
    Run $undo '\bundo: (class|struct|nothing)' 1
    Check (Same $s0.polys (State).polys) 'Ctrl+Z again: back as before'
}
function Cancel([string]$how, [uint32]$cmd) {
    "--- called off with $how (scale about the centre)"
    Run $pivotGroup 'gizmo pivot:' 0
    [GzCollision]::PostMessageW($main, 0x0111, [IntPtr]$scale, [IntPtr]::Zero) | Out-Null; Start-Sleep -Milliseconds 500
    $s0 = State
    Run $cmd 'gizmo test: drag' 1
    "  $(Last 'gizmo test: drag')"
    "  $(Last 'collision gizmo: ')"
    $s1 = State
    Check ((Last 'gizmo test: drag') -match '; grabbed$' -and (Last 'collision gizmo: ') -match 'called off' -and
           (Same $s0.polys $s1.polys) -and $s1.undo -eq $s0.undo) "$how in mid-drag: all 3 as they were, no step ($($s0.undo) -> $($s1.undo))"
}

$undo = 40420; $redo = 40421; $move = 40416; $rotate = 40417; $scale = 40418
$pivotGroup = 40425; $pivotEach = 40426
$dragCmd = 44911; $escCmd = 44912; $rightCmd = 44913; $pickCmd = 44915; $stateCmd = 44916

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
    $main = [GzCollision]::MainOf([uint32]$p.Id)
    if ($main -eq [IntPtr]::Zero) { "editor window not found"; $failed++; return }
    $view = [GzCollision]::ViewOf($main)
    [GzCollision]::ShowWindow($main, 3) | Out-Null
    Start-Sleep -Seconds 2

    Run $pickCmd 'collision gizmo test: picked' 2
    Select-String -Path $log -Pattern 'collision gizmo test: (barrier|picked)' | Select-Object -Last 12 | ForEach-Object { "  $($_.Line)" }
    Case 'move' $move $pivotGroup
    Case 'rotate group' $rotate $pivotGroup
    Case 'rotate each' $rotate $pivotEach
    Case 'scale each' $scale $pivotEach
    Case 'scale group' $scale $pivotGroup
    Cancel 'Esc' $escCmd
    Cancel 'the right button' $rightCmd

    "--- G posted to the view (the gizmo set to rotate first)"
    Run $pivotGroup 'gizmo pivot:' 0
    [GzCollision]::PostMessageW($main, 0x0111, [IntPtr]$rotate, [IntPtr]::Zero) | Out-Null; Start-Sleep -Milliseconds 500
    $s0 = State
    "  before: $($s0.line)"
    [GzCollision]::PostMessageW($view, 0x0100, [IntPtr]0x47, [IntPtr]0x00220001) | Out-Null
    Start-Sleep -Milliseconds 300
    [GzCollision]::PostMessageW($view, 0x0101, [IntPtr]0x47, [IntPtr]0xC0220001) | Out-Null
    Start-Sleep -Seconds 1
    $s1 = State
    "  after:  $($s1.line)"
    Check ($view -ne [IntPtr]::Zero -and $s0.gizmo -eq 'rotate' -and $s1.gizmo -eq 'move') "G brings up the move gizmo ($($s0.gizmo) -> $($s1.gizmo))"
    Check ($s1.moving -eq 0) 'G starts no modal move'
    Check ($s1.found -eq '3 same') "G leaves the selection (found $($s1.found))"
    Check ((Same $s0.polys $s1.polys) -and $s1.undo -eq $s0.undo) 'G changes no polygon and makes no step'
} catch { "   FAIL script error: $_"; $failed++ } finally {
    if ($p -and -not $p.HasExited) { $p.CloseMainWindow() | Out-Null; if (-not $p.WaitForExit(20000)) { $p.Kill() } }
    Start-Sleep -Seconds 1
    Get-Process FRSWorldEditor -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$Exe*" } | Stop-Process -Force
    if ($LockScript) { powershell -File $LockScript release -Owner $LockOwner | Out-Null }
    Unlink "$Out\game\TRACKS"; Unlink "$Out\game\GLOBAL"
    $tracks = @(Get-ChildItem "$Out\tracks" -Recurse -File -ErrorAction SilentlyContinue).Count
    "editor closed; $tracks files written to the scratch tracks folder"
    if ($failed) { "FAILED: $failed checks" } else { "all checks passed" }
}
