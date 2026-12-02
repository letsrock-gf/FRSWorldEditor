# Isolated test of the heavy physics presets (io::kPhysicsPresets 4 and 5): a scratch save of the game as installed,
# with a minivan given "Heavy (scaffoldpipe, 1000 kg)" and a dumpster given "Very heavy (heavymetalobject, 3000 kg)"
# added to the scratch list in section 1907, then the props verifier on every written section. Never writes to the
# game. Never run it while nfsw.exe runs.
# Usage: test_physics_heavy.ps1 -Out <scratch folder> [-Exe <bin folder>] [-Game <Data2015>]
param([Parameter(Mandatory = $true)][string]$Out, [string]$Exe = "$(Split-Path (Split-Path $PSScriptRoot))\build\bin\Release",
      [string]$Game = (& "$PSScriptRoot\game.ps1"))
$tools = $PSScriptRoot
# XO_Minivan_1b_00 (bhash 11839388) and XOs_DumpsterA_1b_00 (E2F42DFE), upright, beside the section's own physical
# placements; the last field is the preset.
$lines = @(
    'P 1907 1907 11839388 1 0 0 0 0 1 0 0 0 0 1 0 -1160 -530 78.78 1 4',
    'P 1907 1907 E2F42DFE 1 0 0 0 0 1 0 0 0 0 1 0 -1175 -530 78.78 1 5'
)
& "$tools\scratch_save.ps1" -Out $Out -Exe $Exe -Game $Game -AddLines $lines
if ($LASTEXITCODE -eq 2) { return }
"--- the two placements read back by the editor"
Select-String -Path "$Out\frs-original\L5RA-edits.txt" -Pattern '^P 1907 1907 (11839388|E2F42DFE) ' | ForEach-Object { $_.Line }
"--- props verifier (scaffoldpipe A29F0FBA, heavymetalobject 6A05DD31 must each be named by an added prop)"
Push-Location $Out
try {
    $written = (Get-ChildItem . -Filter 'STREAML5RA_*.BUN').Name
    python "$tools\verify_props.py" --table L5RA.BUN --original "$Game\TRACKS\frs-original\L5RA.BUN" `
        --expect A29F0FBA,6A05DD31 @written | Select-Object -Last 4
} finally { Pop-Location }
