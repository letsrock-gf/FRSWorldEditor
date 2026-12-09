# Isolated test of the heavy physics presets (io::kPhysicsPresets 4 and 5): a scratch save of the game as installed,
# with a minivan given "Heavy (scaffoldpipe, 1000 kg)" and a dumpster given "Very heavy (heavymetalobject, 3000 kg)"
# added to the scratch list in section -Section at -X -Y -Z (the dumpster 15 m west of the minivan), then the props
# verifier on every written section. Never writes to the game. Never run it while nfsw.exe runs.
# The section and the point must be given: a section of the map and a point on its ground, near physical placements
# of its own (the script cannot tell which section holds a given point).
# Usage: test_physics_heavy.ps1 -Out <scratch folder> -Section <number> -X <x> -Y <y> -Z <z> [-Exe <bin folder>]
#        [-Game <Data2015>]
param([Parameter(Mandatory = $true)][string]$Out, [Parameter(Mandatory = $true)][uint32]$Section,
      [Parameter(Mandatory = $true)][double]$X, [Parameter(Mandatory = $true)][double]$Y,
      [Parameter(Mandatory = $true)][double]$Z,
      [string]$Exe = "$(Split-Path (Split-Path $PSScriptRoot))\build\bin\Release",
      [string]$Game = (& "$PSScriptRoot\game.ps1"))
$tools = $PSScriptRoot
$inv = [Globalization.CultureInfo]::InvariantCulture
# XO_Minivan_1b_00 (bhash 11839388) and XOs_DumpsterA_1b_00 (E2F42DFE), upright; the last field is the preset.
$lines = @(
    [string]::Format($inv, 'P {0} {0} 11839388 1 0 0 0 0 1 0 0 0 0 1 0 {1} {2} {3} 1 4', $Section, $X, $Y, $Z),
    [string]::Format($inv, 'P {0} {0} E2F42DFE 1 0 0 0 0 1 0 0 0 0 1 0 {1} {2} {3} 1 5', $Section, $X - 15, $Y, $Z)
)
& "$tools\scratch_save.ps1" -Out $Out -Exe $Exe -Game $Game -AddLines $lines
if ($LASTEXITCODE -eq 2) { return }
"--- the two placements read back by the editor"
Select-String -Path "$Out\frs-original\L5RA-edits.txt" -Pattern "^P $Section $Section (11839388|E2F42DFE) " | ForEach-Object { $_.Line }
"--- props verifier (scaffoldpipe A29F0FBA, heavymetalobject 6A05DD31 must each be named by an added prop)"
Push-Location $Out
try {
    $written = (Get-ChildItem . -Filter 'STREAML5RA_*.BUN').Name
    python "$tools\verify_props.py" --table L5RA.BUN --original "$Game\TRACKS\frs-original\L5RA.BUN" `
        --expect A29F0FBA,6A05DD31 @written | Select-Object -Last 4
} finally { Pop-Location }
