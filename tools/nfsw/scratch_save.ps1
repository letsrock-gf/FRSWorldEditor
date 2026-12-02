# Opens the game as installed (its edit list) in the editor of <Exe>, saves into a scratch folder (FRS_WRITE_TRACKS),
# closes. Never writes to the game. Refuses while nfsw.exe runs.
# Usage: scratch_save.ps1 -Out <folder> [-Exe <bin folder>] [-Game <Data2015>] [-AddLines <edit-list line>...]
# -AddLines go at the end of the scratch copy of the list (never the game's), so a test can place what it checks.
param([Parameter(Mandatory = $true)][string]$Out, [string]$Exe = "$(Split-Path (Split-Path $PSScriptRoot))\build-new\bin\Release",
      [string]$Game = (& "$PSScriptRoot\game.ps1"), [int]$Minutes = 20, [string[]]$AddLines = @(), [string]$AddKept = "")
# -AddKept <folder>: its subfolders (textures, objects) go into the scratch frs-original and its lines.txt at the end
# of the list -- what a tool that writes edit-list lines made, tried before it is installed.
if (Get-Process nfsw -ErrorAction SilentlyContinue) { 'nfsw.exe is running: nothing done'; exit 2 }
if (Get-Process FRSWorldEditor -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$Exe*" }) { 'that editor is open: nothing done'; exit 2 }
Add-Type 'using System; using System.Runtime.InteropServices; public static class SS { [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l); }' -ErrorAction SilentlyContinue
$log = "$Exe\FRSWorldEditor.log"
if (Test-Path $Out) { Remove-Item $Out -Recurse -Force }
New-Item -ItemType Directory -Force $Out | Out-Null
# The list, kept meshes/textures and shipped originals: read from FRS_WRITE_TRACKS\frs-original, so a copy (never a
# junction: the save writes the list there).
robocopy "$Game\TRACKS\frs-original" "$Out\frs-original" /E /NFL /NDL /NJH /NJS /NP | Out-Null
if ($AddKept) {
    robocopy $AddKept "$Out\frs-original" /E /XF lines.txt /NFL /NDL /NJH /NJS /NP | Out-Null
    if (Test-Path "$AddKept\lines.txt") { [IO.File]::AppendAllText("$Out\frs-original\L5RA-edits.txt", [IO.File]::ReadAllText("$AddKept\lines.txt")) }
}
if ($AddLines.Count) { [IO.File]::AppendAllText("$Out\frs-original\L5RA-edits.txt", (($AddLines | ForEach-Object { "$_`n" }) -join '')) }
try {
    Remove-Item $log -ErrorAction SilentlyContinue
    $env:FRS_GAME_FOLDER = $Game
    $env:FRS_WRITE_TRACKS = $Out
    $p = Start-Process "$Exe\FRSWorldEditor.exe" -WorkingDirectory $Exe -PassThru
    $dl = (Get-Date).AddMinutes($Minutes)
    while ((Get-Date) -lt $dl -and -not $p.HasExited -and -not ((Test-Path $log) -and (Select-String -Path $log -Pattern 'uploaded \d+ sections' -Quiet))) { Start-Sleep 2 }
    Start-Sleep 10; $p.Refresh()
    [SS]::PostMessageW($p.MainWindowHandle, 0x0111, [IntPtr]40404, [IntPtr]::Zero) | Out-Null
    while ((Get-Date) -lt $dl -and -not $p.HasExited -and -not (Select-String -Path $log -Pattern 'NFS World save|save failed|Could not' -Quiet)) { Start-Sleep 2 }
    Start-Sleep 3
} finally {
    if ($p -and -not $p.HasExited) { Stop-Process -Id $p.Id -Force }
    Remove-Item Env:FRS_GAME_FOLDER, Env:FRS_WRITE_TRACKS -ErrorAction SilentlyContinue
}
Copy-Item $log "$Out\editor.log"
Select-String -Path $log -Pattern 'NFS World save|\[error\]|save failed' | Select-Object -Last 3 | ForEach-Object { $_.Line.Substring(0, [Math]::Min(230, $_.Line.Length)) }
