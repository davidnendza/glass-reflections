# Unpack dist/glass_reflections-<version>.zip into the SWML mods folder.
$root = Split-Path -Parent $PSScriptRoot
$ver = (Select-String -Path "$root\mod.ini" -Pattern '^version=(.+)$').Matches[0].Groups[1].Value.Trim()
$zip = "$root\dist\glass_reflections-$ver.zip"
$dst = "$env:LOCALAPPDATA\swml\mods\glass_reflections"
New-Item -ItemType Directory -Force $dst | Out-Null
$keep = Test-Path "$dst\settings.ini"
Expand-Archive -Force $zip $dst
Write-Output "installed $zip -> $dst (existing settings.ini kept: $keep)"
Get-ChildItem $dst | Select-Object Name, Length, LastWriteTime | Format-Table -AutoSize
