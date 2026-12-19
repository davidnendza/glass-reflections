# Unpack dist/glass_reflections-<version>.zip (or -dev.zip with -Dev) into the SWML mods folder.
param([switch]$Dev)
$root = Split-Path -Parent $PSScriptRoot
$ver = (Select-String -Path "$root\mod.ini" -Pattern '^version=(.+)$').Matches[0].Groups[1].Value.Trim()
$suffix = if ($Dev) { "-dev" } else { "" }
$zip = "$root\dist\glass_reflections-$ver$suffix.zip"
$dst = "$env:LOCALAPPDATA\swml\mods\glass_reflections"
New-Item -ItemType Directory -Force $dst | Out-Null
$keep = Test-Path "$dst\settings.overrides.ini"
Expand-Archive -Force $zip $dst
Write-Output "installed $zip -> $dst (user settings in settings.overrides.ini kept: $keep)"
Get-ChildItem $dst | Select-Object Name, Length, LastWriteTime | Format-Table -AutoSize
