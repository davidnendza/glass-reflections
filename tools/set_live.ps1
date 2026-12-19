# Writes <mod dir>\live.ini; the running development build (build.bat dev) re-reads it within a quarter second (no
# restart). Delete live.ini to go back to the normal settings.
#   set_live.ps1 -Debug1 1 -Strength 12 -Probe
param([int]$Enabled = 1, [int]$Debug1 = 0, [double]$Strength = 12, [double]$Radius = 12, [double]$Sun = 0, [int]$Mode = 1, [int]$Shadows = 6, [int]$Blur = 1, [double]$ShadowMin = 0.05, [switch]$Probe)
$path = "$env:LOCALAPPDATA\swml\mods\glass_reflections\live.ini"
$lines = @('[bounce]', "enabled=$Enabled", "debug=$Debug1", "strength=$Strength", "radius=$Radius", "sun=$Sun", "mode=$Mode", "shadows=$Shadows", "blur=$Blur", "shadow_min=$ShadowMin")
if ($Probe) { $lines += "probe=" + [DateTime]::Now.Ticks }
Set-Content -Path $path -Value $lines -Encoding ascii
Get-Content $path
