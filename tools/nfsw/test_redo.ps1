# Isolated test of Edit > Undo and Edit > Redo across every part of the editor (own build, posted messages, scratch
# folders; never writes to the game, never starts while nfsw.exe runs). FRS_TEST_REDO turns on four commands only this
# test sends (ui/UndoRegistry.h): an object placed, a collision square, a road node moved, and "redo test:" log lines
# with what the objects, the collision and the roads hold.
#  A  object, road, collision, object; Ctrl+Z four times (each part in reverse order, everything as at the start);
#     Ctrl+Y four times (each part in the original order, everything as after the edits); one more Ctrl+Y has
#     nothing to redo; Ctrl+Z, a new road edit, Ctrl+Y has nothing to redo (a new edit ends the redo steps).
#     The Edit menu's greying is logged by the state command after each phase.
#  C  a texture replaced twice (Replace with image): Ctrl+Z, Ctrl+Z, Ctrl+Y, Ctrl+Y, a new replacement ends the redo.
#  D  a marker placed, then moved: the same with Markers.
#  B  (editor started again) Roads > Bake, keep B1; Ctrl+Z, keep B2 (as before the bake); Ctrl+Y, keep B3, which
#     must be B1 byte for byte, and the road file as after the bake.
#  E  (at the end of B) the first baked piece out to Blender and back as test_roadblender.ps1 does, taken in the way a
#     save in Blender is: Ctrl+Z puts the mesh it had back, Ctrl+Y the edited one, a second save ends the redo.
#     Needs Blender (skipped, and said so, when not found).
# Usage: test_redo.ps1 -Out <scratch folder> [-Exe <bin folder>] [-SkipBake] [-Blender <blender.exe>]
# (From a worktree outside the repository's usual place, set FRS_GAME_FOLDER to the game first: game.ps1 finds it.)
param([Parameter(Mandatory = $true)][string]$Out, [string]$Exe = "$(Split-Path (Split-Path $PSScriptRoot))\build\bin\Release",
      [double]$X = 6642, [double]$Y = -1250, [double]$Z = 128.6, [double]$X2 = 6646, [double]$Y2 = -1282, [double]$Z2 = 128.1,
      [switch]$SkipBake, [string]$Blender, [string]$LockScript = $env:FRS_GAME_LOCK, [string]$LockOwner = 'redo')
if (Get-Process nfsw -ErrorAction SilentlyContinue) { "nfsw.exe is running: not starting the editor"; return }
$log = "$Exe\FRSWorldEditor.log"
$tools = $PSScriptRoot
$repo = Split-Path (Split-Path $tools)
if (-not $Blender) {
    $Blender = Get-ChildItem 'C:\Program Files\Blender Foundation\Blender*\blender.exe' -ErrorAction SilentlyContinue |
        Sort-Object FullName | Select-Object -Last 1 -ExpandProperty FullName
}
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class Rd {
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint msg, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc proc, IntPtr l);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassNameW(IntPtr h, System.Text.StringBuilder b, int n);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetDlgItemTextW(IntPtr h, int id, System.Text.StringBuilder b, int n);
    public static IntPtr MainOf(uint pid) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((h, l) => { uint owner; GetWindowThreadProcessId(h, out owner); if (owner != pid) return true;
            var b = new System.Text.StringBuilder(128); GetClassNameW(h, b, 128);
            if (b.ToString() == "FRSWorldEditor.MainWindow") { found = h; return false; } return true; }, IntPtr.Zero);
        return found;
    }
    // A message box the editor opened: its text, then closed (WM_CLOSE).
    public static string Dialog(uint pid) {
        string text = null;
        EnumWindows((h, l) => { uint owner; GetWindowThreadProcessId(h, out owner); if (owner != pid) return true;
            var b = new System.Text.StringBuilder(64); GetClassNameW(h, b, 64);
            if (b.ToString() != "#32770") return true;
            var t = new System.Text.StringBuilder(2048); GetDlgItemTextW(h, 0xFFFF, t, 2048);
            text = t.ToString(); PostMessageW(h, 0x0010, IntPtr.Zero, IntPtr.Zero); return false; }, IntPtr.Zero);
        return text;
    }
}
'@
function Unlink($path) { if (Test-Path $path) { cmd /c rmdir "$path" | Out-Null } }
# The run stops when the game is running. With -LockScript (or FRS_GAME_LOCK), a script that holds a lock on the game
# for a while (<script> acquire|release -Owner <name>, exit code 0 when taken), the lock is taken again before every
# start and command, since the run can last longer than such a lock, and the run stops when someone else holds it.
function Guard {
    if (Get-Process nfsw -ErrorAction SilentlyContinue) { throw "nfsw.exe started: stopped" }
    if (-not $LockScript -or -not (Test-Path $LockScript)) { return }
    powershell -File $LockScript release -Owner $LockOwner | Out-Null
    powershell -File $LockScript acquire -Owner $LockOwner -Purpose 'editor test' -WaitSeconds 900 | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "the game lock is someone else's: stopped" }
}
function Start-Editor {
    Guard
    Get-Process FRSWorldEditor -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$Exe*" } | Stop-Process -Force
    Remove-Item $log -ErrorAction SilentlyContinue
    $script:p = Start-Process "$Exe\FRSWorldEditor.exe" -WorkingDirectory $Exe -PassThru
    $deadline = (Get-Date).AddMinutes(8)
    while ((Get-Date) -lt $deadline -and -not $p.HasExited) {
        if ((Test-Path $log) -and (Select-String -Path $log -Pattern 'region loaded' -Quiet)) { break }
        Start-Sleep -Seconds 2
    }
    Start-Sleep -Seconds 4
    $script:main = [Rd]::MainOf([uint32]$p.Id)
    return $main -ne [IntPtr]::Zero
}
# Posts a command and waits (5 minutes at most) until the log has one more line matching $done; a message box the
# editor opens meanwhile is printed and closed.
function Run([uint32]$id, [string]$done, [int]$settle = 2) {
    Guard
    $before = @(Select-String -Path $log -Pattern $done).Count
    [Rd]::PostMessageW($main, 0x0111, [IntPtr]$id, [IntPtr]::Zero) | Out-Null
    $deadline = (Get-Date).AddMinutes(5)
    while ((Get-Date) -lt $deadline -and -not $p.HasExited -and @(Select-String -Path $log -Pattern $done).Count -le $before) {
        $box = [Rd]::Dialog([uint32]$p.Id)
        if ($box) { "  MESSAGE: $($box -replace "`r?`n", ' | ')" }
        Start-Sleep -Milliseconds 500
    }
    Start-Sleep -Seconds $settle
    $box = [Rd]::Dialog([uint32]$p.Id)
    if ($box) { "  MESSAGE: $($box -replace "`r?`n", ' | ')" }
}
function Last($pattern) { (Select-String -Path $log -Pattern $pattern | Select-Object -Last 1).Line }
# What the three parts hold, without the step counts: "objects <hash> | collision <n> <hash> | roads <hash>".
function State {
    Run $stateCmd 'redo test: objects' 1 | Out-Null
    $o = if ((Last 'redo test: objects') -match 'objects (\w+)') { $Matches[1] } else { '?' }
    $c = if ((Last 'redo test: collision') -match 'collision (\d+) polygons, (\w+)') { "$($Matches[1]) $($Matches[2])" } else { '?' }
    $r = if ((Last 'redo test: roads') -match 'segments, (\w+)') { $Matches[1] } else { '?' }
    "objects $o | collision $c | roads $r"
}
# Edit > Undo and Edit > Redo as the menu would show them now: "undo on, redo grey".
function Menu {
    Run $stateCmd 'redo test: objects' 1 | Out-Null
    if ((Last 'redo test: menu') -match 'menu (.*)$') { $Matches[1] } else { '?' }
}
# What one part holds, as the state command logs it: "textures", "blender" or "markers" -> "<count>, <hash>".
function Hash([string]$key) {
    Run $stateCmd 'redo test: objects' 1 | Out-Null
    $line = Last "redo test: $key "
    if ($line -match "redo test: $key (.*)$") { $Matches[1] } else { '?' }
}
# Ctrl+Z or Ctrl+Y through the Edit menu's command; returns which part took it ("undo: class X, stamp N").
function Step([uint32]$id) {
    $pattern = if ($id -eq $undo) { '\bundo: (class|struct|nothing)' } else { '\bredo: (class|struct|nothing)' }
    Run $id $pattern | Out-Null
    $line = Last $pattern
    if ($line -match '(undo|redo): (nothing to \w+)') { return $Matches[2] }
    # "class `anonymous namespace'::RoadsExtension, stamp 7": the last name before the stamp.
    if ($line -match '(undo|redo): (?:class|struct) (.*?), stamp') { return ($Matches[2] -split '::')[-1] }
    '?'
}
$failed = 0
function Check([bool]$ok, [string]$what) {
    if ($ok) { "   ok   $what" } else { "   FAIL $what"; $script:failed++ }
}
function Keep($step) {
    $dir = "$Out\$step"; if (Test-Path $dir) { Remove-Item $dir -Recurse -Force }
    if (Test-Path "$Out\tracks") { Copy-Item "$Out\tracks" $dir -Recurse } else { New-Item -ItemType Directory $dir | Out-Null }
    Copy-Item "$models\roads-L5RA.txt" "$dir\roads-L5RA.txt" -ErrorAction SilentlyContinue
    "  kept $step : $(@(Get-ChildItem $dir -Recurse -File).Count) files"
}
# Waits (5 minutes at most) until the log has more "NFS World save:" lines than $before: the files are written.
function Wait-Save([int]$before) {
    $deadline = (Get-Date).AddMinutes(5)
    while ((Get-Date) -lt $deadline -and -not $p.HasExited -and @(Select-String -Path $log -Pattern 'NFS World save:').Count -le $before) {
        Start-Sleep -Milliseconds 500
    }
    if (@(Select-String -Path $log -Pattern 'NFS World save:').Count -le $before) { "  no save in the log after the step" }
    Start-Sleep -Seconds 1
}
function Same($a, $b) {
    $fa = @(Get-ChildItem "$Out\$a" -Recurse -File | ForEach-Object { $_.FullName.Substring("$Out\$a".Length) } | Sort-Object)
    $fb = @(Get-ChildItem "$Out\$b" -Recurse -File | ForEach-Object { $_.FullName.Substring("$Out\$b".Length) } | Sort-Object)
    $diff = @(Compare-Object $fa $fb)
    $bad = @($fa | Where-Object { $fb -contains $_ } | Where-Object { (Get-FileHash "$Out\$a$_").Hash -ne (Get-FileHash "$Out\$b$_").Hash })
    Check ($diff.Count -eq 0 -and $bad.Count -eq 0) ("$b = $a byte for byte ($($fa.Count) files)" +
        $(if ($diff.Count -or $bad.Count) { ": $($diff.Count) only in one, differ: $(($bad + ($diff | ForEach-Object { $_.InputObject })) -join ', ')" }))
}
$undo = 40420; $redo = 40421; $bake = 47106
$placeCmd = 44901; $collisionCmd = 44902; $roadCmd = 44903; $stateCmd = 44904
$markerCmd = 44905; $markerMoveCmd = 44906; $textureCmd = 44907; $texture2Cmd = 44908
$export = 40120; $import = 40121
$staged = 'mesh edit: staged|mesh edit: left alone|import threw'
$baked = 'roads: baked|nothing was baked|could not|Could not'
$parts = @{ MainWindow = 'objects'; CollisionTools = 'collision'; RoadsExtension = 'roads' }

# --- scratch folders: the game is a junction to Data2015\TRACKS and \GLOBAL (read only) ------------
Unlink "$Out\game\TRACKS"; Unlink "$Out\game\GLOBAL"
foreach ($dir in 'tracks', 'B1', 'B2', 'B3' | ForEach-Object { "$Out\$_" }) { if (Test-Path $dir) { Remove-Item $dir -Recurse -Force } }
New-Item -ItemType Directory -Force "$Out\game", "$Out\tracks" | Out-Null
cmd /c mklink /J "$Out\game\TRACKS" "$(& $PSScriptRoot\game.ps1)\TRACKS" | Out-Null
cmd /c mklink /J "$Out\game\GLOBAL" "$(& $PSScriptRoot\game.ps1)\GLOBAL" | Out-Null
if (-not (Test-Path "$Out\game\nfsw.exe")) { New-Item -ItemType File "$Out\game\nfsw.exe" | Out-Null }

# --- the road network: the build's own models folder, emptied of earlier roads first ---------------
$models = "$Exe\nfsw-models"
function Write-Network {
    New-Item -ItemType Directory -Force $models | Out-Null
    Get-ChildItem $models -File | Where-Object { $_.Name -match '^(roads|terrain|ground|lights)-' } | Remove-Item
    $inv = [Globalization.CultureInfo]::InvariantCulture
    Set-Content -Path "$models\roads-L5RA.txt" -Encoding ascii -Value @(
        "FRSROADS 2",
        [string]::Format($inv, "node 1 {0} {1} {2} 0 0", $X, $Y, $Z),
        [string]::Format($inv, "node 2 {0} {1} {2} 0 0", $X2, $Y2, $Z2),
        "segment 1 1 2 1 1 3.5 10 RDP_LANEA_YS_AA_KT RDP_LANEB_WD_AA_KT 2 0.15 ARC_SIDEWALK_E 0 0 1 ARC_BARRIERTYPEFWY_WH 4 0")
}

Remove-Item Env:FRS_TEST_TEXTURE, Env:FRS_TEST_EXPORT, Env:FRS_TEST_IMPORT, Env:FRS_TEST_REVERT -ErrorAction SilentlyContinue
$env:FRS_GAME_FOLDER = "$Out\game"
$env:FRS_WRITE_TRACKS = "$Out\tracks"
$env:FRS_TEST_REDO = '1'
Add-Type -AssemblyName System.Drawing
foreach ($pair in @(@('image1.png', 'Red'), @('image2.png', 'Blue'))) {
    $bmp = New-Object System.Drawing.Bitmap 64, 64
    $g = [System.Drawing.Graphics]::FromImage($bmp); $g.Clear([System.Drawing.Color]::FromName($pair[1])); $g.Dispose()
    $bmp.Save("$Out\$($pair[0])", [System.Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose()
}
$env:FRS_TEST_REDO_IMAGE = "$Out\image1.png"
$env:FRS_TEST_REDO_IMAGE2 = "$Out\image2.png"
$obj = "$Out\edit\piece.obj"
Remove-Item "$Out\edit" -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force "$Out\edit" | Out-Null
$env:FRS_TEST_EXPORT = $obj; $env:FRS_TEST_IMPORT = $obj; $env:FRS_TEST_SELECT = 'FRS_ROAD_S1_'
try {
    "=== A: object, road, collision, object; undo all, redo all"
    Write-Network
    if (-not (Start-Editor)) { "editor window not found"; return }
    $s0 = State
    "  start:      $s0"
    $menu = (Menu); "  menu:       $menu"
    Check ($menu -eq 'undo grey, redo grey') 'at the start: Undo and Redo grey'
    Run $placeCmd 'redo test: placed|no object' | Out-Null
    Run $roadCmd 'redo test: road node' | Out-Null
    Run $collisionCmd 'redo test: collision square|no collision' | Out-Null
    Run $placeCmd 'redo test: placed|no object' | Out-Null
    $s4 = State
    "  4 edits:    $s4"
    $menu = (Menu); "  menu:       $menu"
    Check ($menu -eq 'undo on, redo grey') 'after the edits: Undo on, Redo grey'
    $order = @(1..4 | ForEach-Object { Step $undo })
    "  undone by:  $($order -join ', ')"
    Check (($order -join ',') -eq 'MainWindow,CollisionTools,RoadsExtension,MainWindow') 'Ctrl+Z takes the steps back newest first, each by its own part'
    $su = State
    "  undone:     $su"
    Check ($su -eq $s0) 'after four Ctrl+Z everything is as at the start'
    $menu = (Menu); "  menu:       $menu"
    Check ($menu -like '*redo on') 'after undo: Redo on'
    $order = @(1..4 | ForEach-Object { Step $redo })
    "  redone by:  $($order -join ', ')"
    Check (($order -join ',') -eq 'MainWindow,RoadsExtension,CollisionTools,MainWindow') 'Ctrl+Y puts them back oldest first, each by its own part'
    $sr = State
    "  redone:     $sr"
    Check ($sr -eq $s4) 'after four Ctrl+Y everything is as after the edits'
    Check ((Step $redo) -eq 'nothing to redo') 'a fifth Ctrl+Y has nothing to redo'
    $menu = (Menu); "  menu:       $menu"
    Check ($menu -eq 'undo on, redo grey') 'all redone: Redo grey'
    Step $undo | Out-Null
    Run $roadCmd 'redo test: road node' | Out-Null
    Check ((Step $redo) -eq 'nothing to redo') 'a new edit after Ctrl+Z ends the redo steps'
    Check ([bool](Last 'ends the steps that could be redone')) 'the log says the new edit ended them'
    Copy-Item $log "$Out\A.log"

    "=== C: a texture replaced twice; undo, redo"
    $t0 = Hash 'textures'; "  start: $t0"
    Run $textureCmd 'redo test: texture [0-9a-f]+ replaced|no texture|no image' | Out-Null
    $t1 = Hash 'textures'
    Run $texture2Cmd 'redo test: texture [0-9a-f]+ replaced|no texture|no image' | Out-Null
    $t2 = Hash 'textures'
    "  replaced: $t1 | $t2"
    Check ($t0 -ne $t1 -and $t1 -ne $t2) 'two replacements: three different states'
    Check ((Step $undo) -eq 'TextureUndo') 'Ctrl+Z takes the second replacement back (by the texture part)'
    Check ((Hash 'textures') -eq $t1) 'the first image is back'
    Check ((Step $undo) -eq 'TextureUndo') 'Ctrl+Z takes the first replacement back'
    Check ((Hash 'textures') -eq $t0) 'the texture is as shipped'
    Check ((Menu) -like '*redo on') 'Redo is on'
    Check ((Step $redo) -eq 'TextureUndo' -and (Hash 'textures') -eq $t1) 'Ctrl+Y puts the first image back'
    Check ((Step $redo) -eq 'TextureUndo' -and (Hash 'textures') -eq $t2) 'Ctrl+Y puts the second image back'
    Check ((Step $redo) -eq 'nothing to redo') 'nothing more to redo'
    Step $undo | Out-Null
    Run $textureCmd 'redo test: texture [0-9a-f]+ replaced|no texture|no image' | Out-Null
    Check ((Step $redo) -eq 'nothing to redo') 'a new replacement after Ctrl+Z ends the redo steps'

    "=== D: a marker placed, then moved; undo, redo"
    $m0 = Hash 'markers'; "  start: $m0"
    Run $markerCmd 'redo test: marker \d+ placed|no marker' | Out-Null
    # Markers stand in a region's free-roam zones (TRACKS\ROUTES<region>\PathsFreeRoam.bin); a game without that file
    # (NFS World's L5RA) has none to place, in the Library as here.
    if ((Last 'redo test: (marker \d+ placed|no marker)') -match 'no marker') {
        "  the region has no markers (no free-roam zones): D not run"
    } else {
    $m1 = Hash 'markers'
    Run $markerMoveCmd 'redo test: marker \d+ moved|no placed marker' | Out-Null
    $m2 = Hash 'markers'
    "  placed: $m1 | moved: $m2"
    Check ($m0 -ne $m1 -and $m1 -ne $m2) 'placed and moved: three different states'
    Check ((Step $undo) -eq 'MarkersExtension' -and (Hash 'markers') -eq $m1) 'Ctrl+Z takes the move back'
    Check ((Step $undo) -eq 'MarkersExtension' -and (Hash 'markers') -eq $m0) 'Ctrl+Z takes the placement back'
    Check ((Step $redo) -eq 'MarkersExtension' -and (Hash 'markers') -eq $m1) 'Ctrl+Y puts the marker back'
    Check ((Step $redo) -eq 'MarkersExtension' -and (Hash 'markers') -eq $m2) 'Ctrl+Y puts the move back'
    Check ((Step $redo) -eq 'nothing to redo') 'nothing more to redo'
    Step $undo | Out-Null
    Run $markerMoveCmd 'redo test: marker \d+ moved|no placed marker' | Out-Null
    Check ((Step $redo) -eq 'nothing to redo') 'a new marker edit after Ctrl+Z ends the redo steps'
    }

    if ($SkipBake) { return }
    "=== B: bake; Ctrl+Z; Ctrl+Y (editor started again)"
    Write-Network
    if (-not (Start-Editor)) { "editor window not found"; return }
    Run $bake $baked
    Keep 'B1'
    if (-not (Test-Path "$Out\B1\frs-original\L5RA-edits.txt")) { "the bake wrote nothing: stopped"; $failed++; return }
    # The step is logged first; the region is reopened and saved after it (seconds later), so the folder is kept
    # once that save is in the log.
    $saves = @(Select-String -Path $log -Pattern 'NFS World save:').Count
    $u = Step $undo
    Check ($u -eq 'RoadsExtension') "Ctrl+Z takes the bake back (by $u)"
    Wait-Save $saves
    Keep 'B2'
    $saves = @(Select-String -Path $log -Pattern 'NFS World save:').Count
    $r = Step $redo
    Check ($r -eq 'RoadsExtension') "Ctrl+Y bakes it again from the copy (by $r)"
    Wait-Save $saves
    Keep 'B3'
    Same 'B1' 'B3'
    $b1 = (Get-FileHash "$Out\B1\frs-original\L5RA-edits.txt").Hash; $b2 = if (Test-Path "$Out\B2\frs-original\L5RA-edits.txt") { (Get-FileHash "$Out\B2\frs-original\L5RA-edits.txt").Hash } else { 'none' }
    Check ($b1 -ne $b2) 'the undone bake (B2) differs from the bake (B1)'
    $menu = (Menu); "  menu:       $menu"
    Copy-Item $log "$Out\B.log"

    "=== E: the first baked piece to Blender and back; undo, redo"
    if (-not $Blender -or -not (Test-Path $Blender)) { "  Blender not found: pass -Blender (E not run)"; return }
    Run $export 'exported|pick: FRS_TEST_SELECT|could not be written' | Out-Null
    $deadline = (Get-Date).AddSeconds(60)
    while ((Get-Date) -lt $deadline -and -not (Test-Path "$Out\edit\piece.json")) { Start-Sleep -Seconds 1 }
    Start-Sleep -Seconds 2
    if (-not (Test-Path $obj)) { "  nothing exported: E stopped"; $failed++; return }
    & $Blender --background --factory-startup --python "$repo\blender\frs_quickedit.py" --python "$tools\blender_edit.py" -- $obj 2>&1 |
        Where-Object { $_ -match 'FRS|Error|error' } | ForEach-Object { "  $_" }
    if (-not (Test-Path "$obj.sent")) { "  Blender did not send the OBJ: E stopped"; $failed++; return }
    $b0 = Hash 'blender'; "  before: $b0"
    Run $import $staged | Out-Null
    $b1 = Hash 'blender'; "  saved:  $b1"
    Check ($b0 -ne $b1) 'the save from Blender changed the kept mesh'
    Check ((Step $undo) -eq 'BlenderUndo' -and (Hash 'blender') -eq $b0) 'Ctrl+Z puts the mesh it had back'
    Check ((Step $redo) -eq 'BlenderUndo' -and (Hash 'blender') -eq $b1) 'Ctrl+Y puts the edited mesh back'
    Check ((Step $redo) -eq 'nothing to redo') 'nothing more to redo'
    Step $undo | Out-Null
    Run $import $staged | Out-Null
    Check ((Step $redo) -eq 'nothing to redo') 'a second save from Blender after Ctrl+Z ends the redo steps'
    Copy-Item $log "$Out\E.log"
} catch {
    "STOPPED: $_"; $failed++
} finally {
    if ($p -and -not $p.HasExited) { Stop-Process -Id $p.Id -Force }
    Remove-Item Env:FRS_WRITE_TRACKS, Env:FRS_GAME_FOLDER, Env:FRS_TEST_REDO, Env:FRS_TEST_REDO_IMAGE, Env:FRS_TEST_REDO_IMAGE2, Env:FRS_TEST_EXPORT, Env:FRS_TEST_IMPORT, Env:FRS_TEST_SELECT -ErrorAction SilentlyContinue
    if ($LockScript -and (Test-Path $LockScript)) { powershell -File $LockScript release -Owner $LockOwner | Out-Null }
    Unlink "$Out\game\TRACKS"; Unlink "$Out\game\GLOBAL"
    "=== $(if ($failed) { "$failed check(s) FAILED" } else { 'all checks passed' })"
}
