# A/B screenshots of the bounce light: writes live.ini, waits, grabs the screen (random_idk/grab.ps1).
#   ab_shots.ps1 <out folder> <strength>,<strength>[,...]   (comma list; strength 0 = bounce off; development build)
param([string]$Out, [double[]]$Strengths, [int]$Debug1 = 0, [double]$Radius = 12, [double]$Sun = 0, [int]$Mode = 1, [int]$Shadows = 6)
New-Item -ItemType Directory -Force $Out | Out-Null
foreach ($s in $Strengths) {
    $en = if ($s -gt 0) { 1 } else { 0 }
    & "$PSScriptRoot\set_live.ps1" -Enabled $en -Debug1 $Debug1 -Strength $s -Radius $Radius -Sun $Sun -Mode $Mode -Shadows $Shadows | Out-Null
    Start-Sleep -Milliseconds 1200
    & C:\code\Stormworks\random_idk\grab.ps1 (Join-Path $Out ("s{0}.png" -f $s))
}
Write-Output "done: $Out"
