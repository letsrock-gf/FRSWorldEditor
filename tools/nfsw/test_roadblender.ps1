# Isolated test of a baked road piece edited in Blender on NFS World (own build, posted messages, scratch folders;
# never writes to the game, never starts while nfsw.exe runs). The road network is test_roadbake.ps1's road and a
# second segment after it, so the bake makes more than the one piece edited. From a worktree, set FRS_GAME_FOLDER
# to the game first (game.ps1 otherwise looks two folders above the repository).
#  A  Roads > Bake, keep A1
#  E  the first piece (FRS_TEST_SELECT=FRS_ROAD_S1_) exported as Edit in Blender does, edited by Blender in the
#     background (the editor's frs_quickedit.py + blender_edit.py: half of it raised 2 units, Ctrl+S), taken in the
#     way a save in Blender is (FRS_TEST_IMPORT); Ctrl+Z, Save, keep U1; taken in again, Save, keep E1
#  B  Roads > Bake again, keep B1
#  D  the editor started again (the list read back), Roads > Bake again, keep D1
#  C  Roads > Remove baked roads, keep C2
# Then verify_roadblender.py reads them (the edited piece stays as edited, the rest is rebuilt as the first bake).
# Usage: test_roadblender.ps1 -Out <folder> [-Exe <bin folder>] [-Blender <blender.exe>] [-LockScript <lock script>]
param([Parameter(Mandatory = $true)][string]$Out, [string]$Exe = "$(Split-Path (Split-Path $PSScriptRoot))\build\bin\Release",
      [string]$Blender, [string]$LockScript = $env:FRS_GAME_LOCK, [string]$LockOwner = 'blender',
      [double]$X = 6642, [double]$Y = -1250, [double]$Z = 128.6, [double]$X2 = 6646,
      [double]$Y2 = -1282, [double]$Z2 = 128.1)
if (Get-Process nfsw -ErrorAction SilentlyContinue) { "nfsw.exe is running: not starting the editor"; return }
$tools = $PSScriptRoot
$repo = Split-Path (Split-Path $tools)
$log = "$Exe\FRSWorldEditor.log"
if (-not $Blender) {
    $Blender = Get-ChildItem 'C:\Program Files\Blender Foundation\Blender*\blender.exe' -ErrorAction SilentlyContinue |
        Sort-Object FullName | Select-Object -Last 1 -ExpandProperty FullName
}
if (-not $Blender -or -not (Test-Path $Blender)) { "Blender not found: pass -Blender"; return }
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class Rbl {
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
    // A message box the editor opened (class #32770 of its process): its text, then closed (WM_CLOSE).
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
# Before every step the run stops (the editor closed) when the game is running. With -LockScript (or FRS_GAME_LOCK), a
# script that holds a lock on the game for a while (<script> acquire|release -Owner <name>, exit code 0 when taken),
# the lock is also taken again before every step, since the run can take longer than such a lock lasts, and the run
# stops when someone else holds it.
function Guard {
    if (Get-Process nfsw -ErrorAction SilentlyContinue) { throw "nfsw.exe started: stopped" }
    if (-not $LockScript) { return }
    # Taken again (released, then acquired) so its time starts now; a second "acquire" alone keeps the old time.
    powershell -File $LockScript release -Owner $LockOwner | Out-Null
    powershell -File $LockScript acquire -Owner $LockOwner -Purpose 'editor test' -WaitSeconds 0 | Out-Null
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
    $script:main = [Rbl]::MainOf([uint32]$p.Id)
    return $main -ne [IntPtr]::Zero
}
# Posts a command and waits (5 minutes at most) until the log has one more line matching $done; a message box the
# editor opens meanwhile is printed and answered OK.
function Run([uint32]$id, [string]$done) {
    Guard
    $before = @(Select-String -Path $log -Pattern $done).Count
    [Rbl]::PostMessageW($main, 0x0111, [IntPtr]$id, [IntPtr]::Zero) | Out-Null
    $deadline = (Get-Date).AddMinutes(5)
    while ((Get-Date) -lt $deadline -and -not $p.HasExited -and @(Select-String -Path $log -Pattern $done).Count -le $before) {
        $box = [Rbl]::Dialog([uint32]$p.Id)
        if ($box) { "  MESSAGE: $($box -replace "`r?`n", ' | ')" }
        Start-Sleep -Seconds 2
    }
    Start-Sleep -Seconds 3
    $box = [Rbl]::Dialog([uint32]$p.Id)
    if ($box) { "  MESSAGE: $($box -replace "`r?`n", ' | ')" }
}
function Lines($pattern, $n = 12) { Select-String -Path $log -Pattern $pattern | Select-Object -Last $n | ForEach-Object { "  " + $_.Line } }
function Keep($step) {
    $dir = "$Out\$step"; if (Test-Path $dir) { Remove-Item $dir -Recurse -Force }
    if (Test-Path "$Out\tracks") { Copy-Item "$Out\tracks" $dir -Recurse } else { New-Item -ItemType Directory $dir | Out-Null }
    $list = "$dir\frs-original\L5RA-edits.txt"
    "  kept $step : list $(if (Test-Path $list) { (Get-Content $list | Measure-Object -Line).Lines } else { 0 }) lines"
}
$save = 40404; $undo = 40420; $bake = 47106; $unbake = 47107; $export = 40120; $import = 40121
$baked = 'roads: baked|nothing was baked|could not|Could not|Roads baked: every piece'
$staged = 'mesh edit: staged|mesh edit: left alone|import threw'

# --- scratch folders: the game is a junction to Data2015\TRACKS and \GLOBAL (read only) ------------
Unlink "$Out\game\TRACKS"; Unlink "$Out\game\GLOBAL"
foreach ($dir in 'tracks', 'edit', 'A1', 'U1', 'E1', 'B1', 'D1', 'C2' | ForEach-Object { "$Out\$_" }) { if (Test-Path $dir) { Remove-Item $dir -Recurse -Force } }
New-Item -ItemType Directory -Force "$Out\game", "$Out\tracks", "$Out\edit" | Out-Null
cmd /c mklink /J "$Out\game\TRACKS" "$(& $PSScriptRoot\game.ps1)\TRACKS" | Out-Null
cmd /c mklink /J "$Out\game\GLOBAL" "$(& $PSScriptRoot\game.ps1)\GLOBAL" | Out-Null
if (-not (Test-Path "$Out\game\nfsw.exe")) { New-Item -ItemType File "$Out\game\nfsw.exe" | Out-Null }

# --- the road network (test_roadbake.ps1's): the build's own models folder, emptied of earlier roads first -------
$models = "$Exe\nfsw-models"
New-Item -ItemType Directory -Force $models | Out-Null
Get-ChildItem $models -File | Where-Object { $_.Name -match '^(roads|terrain|ground|lights)-' } | Remove-Item
$inv = [Globalization.CultureInfo]::InvariantCulture
Set-Content -Path "$models\roads-L5RA.txt" -Encoding ascii -Value @(
    "FRSROADS 2",
    [string]::Format($inv, "node 1 {0} {1} {2} 0 0", $X, $Y, $Z),
    [string]::Format($inv, "node 2 {0} {1} {2} 0 0", $X2, $Y2, $Z2),
    [string]::Format($inv, "node 3 {0} {1} {2} 0 0", 2 * $X2 - $X, 2 * $Y2 - $Y, 2 * $Z2 - $Z),
    "segment 1 1 2 1 1 3.5 10 RDP_LANEA_YS_AA_KT RDP_LANEB_WD_AA_KT 2 0.15 ARC_SIDEWALK_E 0 0 1 ARC_BARRIERTYPEFWY_WH 4 0",
    "segment 2 2 3 1 1 3.5 10 RDP_LANEA_YS_AA_KT RDP_LANEB_WD_AA_KT 2 0.15 ARC_SIDEWALK_E 0 0 1 ARC_BARRIERTYPEFWY_WH 4 0")

$obj = "$Out\edit\piece.obj"
Remove-Item Env:FRS_TEST_TEXTURE -ErrorAction SilentlyContinue
$env:FRS_GAME_FOLDER = "$Out\game"
$env:FRS_WRITE_TRACKS = "$Out\tracks"
$env:FRS_TEST_EXPORT = $obj
$env:FRS_TEST_IMPORT = $obj
$env:FRS_TEST_SELECT = 'FRS_ROAD_S1_'
try {
    "=== A: bake"
    if (-not (Start-Editor)) { "editor window not found"; return }
    Run $bake $baked
    Lines 'roads:|NFS World save|left alone|refus|error' 8
    Keep 'A1'
    if (-not (Test-Path "$Out\A1\frs-original\L5RA-edits.txt")) { "the bake wrote nothing: stopped"; return }

    "=== E: the first piece to Blender and back; Ctrl+Z, save; again, save"
    Run $export 'exported|pick: FRS_TEST_SELECT|could not be written'
    $deadline = (Get-Date).AddSeconds(60)
    while ((Get-Date) -lt $deadline -and -not (Test-Path "$Out\edit\piece.json")) { Start-Sleep -Seconds 1 }
    Start-Sleep -Seconds 2
    $box = [Rbl]::Dialog([uint32]$p.Id); if ($box) { "  MESSAGE: $($box -replace "`r?`n", ' | ')" }
    Lines 'pick: FRS_TEST_SELECT|exported' 3
    if (-not (Test-Path $obj)) { "nothing exported: stopped"; return }
    Copy-Item $obj "$Out\edit\piece-exported.obj"
    & $Blender --background --factory-startup --python "$repo\blender\frs_quickedit.py" --python "$tools\blender_edit.py" -- $obj 2>&1 |
        Where-Object { $_ -match 'FRS|Error|error' } | ForEach-Object { "  $_" }
    if (-not (Test-Path "$obj.sent")) { "Blender did not send the OBJ: stopped"; return }
    Run $import $staged
    Lines 'mesh edit|quick edit|new model .* staged' 6
    Run $undo 'undo: Blender edit|undo: nothing|undo: '
    Lines 'undo:' 3
    Run $save 'NFS World save|save failed'
    Keep 'U1'
    Run $import $staged
    Lines 'mesh edit|new model .* staged' 4
    Run $save 'NFS World save|save failed'
    Keep 'E1'
    Copy-Item $log "$Out\AE.log"

    "=== B: bake again"
    Run $bake $baked
    Lines 'roads: (baked|.*kept|.*not built)|NFS World save' 5
    Keep 'B1'
    Copy-Item $log "$Out\B.log"

    "=== D: start again (the list read back), bake again"
    if (-not (Start-Editor)) { "editor window not found"; return }
    Run $bake $baked
    Lines 'roads: (baked|.*kept|.*not built)|NFS World save' 5
    Keep 'D1'

    "=== C: remove the baked roads"
    Run $unbake 'NFS World save|could not'
    Lines 'roads:|NFS World save' 4
    Keep 'C2'
    Copy-Item $log "$Out\DC.log"
} finally {
    if ($p -and -not $p.HasExited) { Stop-Process -Id $p.Id -Force }
    Remove-Item Env:FRS_WRITE_TRACKS, Env:FRS_GAME_FOLDER, Env:FRS_TEST_EXPORT, Env:FRS_TEST_IMPORT, Env:FRS_TEST_SELECT -ErrorAction SilentlyContinue
    Unlink "$Out\game\TRACKS"; Unlink "$Out\game\GLOBAL"
}
"=== checks"
python "$tools\verify_roadblender.py" $Out
