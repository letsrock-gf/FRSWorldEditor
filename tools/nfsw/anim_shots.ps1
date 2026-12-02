# Proof that the editor's viewport moves what the game moves: opens a copy of an editor build in a scratch folder
# (never the user's folder, never writing to the game: FRS_WRITE_TRACKS), with FRS_ANIM_REPORT=1 (anim report lines in
# the log: every moving texture's placement and every animated part), then for each spot takes two captures
# -Gap seconds apart. The pair differs where something moves. The user's saved camera is put back afterwards.
# Usage: anim_shots.ps1 -Out <folder> -Spots 'x,y,z,yawDeg,pitchDeg,name;...' [-Source <bin folder>] [-Gap 2]
#        [-Game <game folder, default from game.ps1>] [-WriteTracks <folder holding frs-original: the edit list,
#        kept meshes and images read from there; a copy, never the game's>]
param([Parameter(Mandatory = $true)][string]$Out, [string]$Spots = '',
      [string]$Source = '', [double]$Gap = 2,
      [string]$Game = (& "$PSScriptRoot\game.ps1"), [string]$Tracks = '', [string]$WriteTracks = '', [string]$Pick = '')
if (Get-Process nfsw -ErrorAction SilentlyContinue) { "nfsw.exe is running: not starting the editor"; return }
$tools = $PSScriptRoot
if (-not $Source) { $Source = "$(Split-Path (Split-Path $tools))\build\bin\Release" }
$bin = "$Out\bin"
New-Item -ItemType Directory -Force $bin, "$Out\game", "$Out\tracks" | Out-Null
Copy-Item "$Source\FRSWorldEditor.exe" $bin -Force
function Unlink($path) { if (Test-Path $path) { cmd /c rmdir "$path" | Out-Null } }
Unlink "$Out\game\TRACKS"; Unlink "$Out\game\GLOBAL"
# -Tracks: a TRACKS folder of the caller's (one whose edit list carries lines under test); the game's otherwise.
cmd /c mklink /J "$Out\game\TRACKS" $(if ($Tracks) { $Tracks } else { "$Game\TRACKS" }) | Out-Null
cmd /c mklink /J "$Out\game\GLOBAL" "$Game\GLOBAL" | Out-Null
if (-not (Test-Path "$Out\game\nfsw.exe")) { New-Item -ItemType File "$Out\game\nfsw.exe" | Out-Null }
$log = "$bin\FRSWorldEditor.log"
Remove-Item $log -ErrorAction SilentlyContinue
$key = 'HKCU:\Software\FRSWorldEditorNFSW'
$savedCamera = (Get-ItemProperty -Path $key -Name Camera -ErrorAction SilentlyContinue).Camera
$env:FRS_GAME_FOLDER = "$Out\game"; $env:FRS_WRITE_TRACKS = $(if ($WriteTracks) { $WriteTracks } else { "$Out\tracks" }); $env:FRS_ANIM_REPORT = '1'
try {
    $p = Start-Process "$bin\FRSWorldEditor.exe" -WorkingDirectory $bin -PassThru
    $deadline = (Get-Date).AddMinutes(8)
    while ((Get-Date) -lt $deadline -and -not $p.HasExited) {
        if ((Test-Path $log) -and (Select-String -Path $log -Pattern 'region loaded' -Quiet)) { break }
        Start-Sleep -Seconds 2
    }
    Start-Sleep -Seconds 6
    Add-Type -Namespace As -Name W -MemberDefinition '[DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c); [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int hh, uint f);' -ErrorAction SilentlyContinue
    $p.Refresh(); $h = $p.MainWindowHandle
    [As.W]::ShowWindow($h, 4) | Out-Null                                            # SW_SHOWNOACTIVATE
    [As.W]::SetWindowPos($h, [IntPtr]1, 0, 0, 1600, 900, 0x0010) | Out-Null           # HWND_BOTTOM, SWP_NOACTIVATE
    Start-Sleep -Seconds 3
    # The report is written once the view has run 25 s.
    $deadline = (Get-Date).AddSeconds(60)
    while ((Get-Date) -lt $deadline -and -not (Select-String -Path $log -Pattern 'anim report: .* moving textures' -Quiet)) {
        Start-Sleep -Seconds 2
    }
    # -Pick <regex>: also every moving texture of the report whose line matches, from the view it suggests.
    if ($Pick) {
        foreach ($m in (Select-String -Path $log -Pattern "moving texture ([0-9A-F]{8}) (\S+) .*view (\S+)$")) {
            if ($m.Line -notmatch $Pick) { continue }
            $g = $m.Matches[0].Groups
            $Spots += ";$($g[3].Value),$($g[2].Value)"
        }
    }
    foreach ($spot in ($Spots -split ';' | Where-Object { $_.Trim() })) {
        $v = $spot -split ','
        $x = [single]$v[0]; $y = [single]$v[1]; $z = [single]$v[2]
        $yaw = [single]([double]$v[3] * [Math]::PI / 180); $pitch = [single]([double]$v[4] * [Math]::PI / 180)
        $name = $v[5].Trim()
        & "$tools\cam.ps1" -ProcessId $p.Id -X $x -Y $y -Z $z -Yaw $yaw -Pitch $pitch -Out "$Out\$name-a.png" -Command 1006
        Start-Sleep -Milliseconds ([int]($Gap * 1000))
        & "$tools\shot.ps1" -ProcessId $p.Id -Out "$Out\$name-b.png"
    }
} finally {
    Get-Process FRSWorldEditor -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$bin*" } | Stop-Process -Force
    Remove-Item Env:FRS_GAME_FOLDER, Env:FRS_WRITE_TRACKS, Env:FRS_ANIM_REPORT -ErrorAction SilentlyContinue
    if ($savedCamera) { Set-ItemProperty -Path $key -Name Camera -Value $savedCamera -Type Binary }
    Unlink "$Out\game\TRACKS"; Unlink "$Out\game\GLOBAL"
}
Select-String -Path $log -Pattern 'NFS World animations|anim report: .* moving textures|object animations:' | ForEach-Object { "  " + $_.Line }
