# Installs the current -dev zip (build.bat dev; package.py --dev: the frame trace only exists in the development
# build) and turns on the frame trace ([debug] trace=1) in the user's settings.overrides.ini (SWML reads overrides on
# top of settings.default.ini; the file is UTF-16). Also removes a leftover settings.ini from old SWML versions.
function Set-IniKey([string]$text, [string]$section, [string]$key, [string]$value) {
    $sec = [regex]::Escape($section)
    if ($text -notmatch "(?m)^\[$sec\]") { return $text.TrimEnd() + "`r`n`r`n[$section]`r`n$key=$value`r`n" }
    $m = [regex]::Match($text, "(?ms)^\[$sec\][^\[]*")
    $body = $m.Value
    if ($body -match "(?m)^$key=") { $body = $body -replace "(?m)^$key=[^\r\n]*", "$key=$value" }
    else { $body = $body -replace "^(\[$sec\][^\r\n]*)(\r?\n|$)", "`$1`r`n$key=$value`r`n" }
    return $text.Substring(0, $m.Index) + $body + $text.Substring($m.Index + $m.Length)
}
& "$PSScriptRoot\install.ps1" -Dev
$dir = "$env:LOCALAPPDATA\swml\mods\glass_reflections"
if (Test-Path "$dir\settings.ini") { Remove-Item "$dir\settings.ini" }
$ini = "$dir\settings.overrides.ini"
$text = if (Test-Path $ini) { Get-Content $ini -Raw -Encoding Unicode } else { "; User overrides only. Omitted keys use shipped defaults.`r`n" }
$text = Set-IniKey $text 'debug' 'trace' '1'
Set-Content -Path $ini -Value $text -Encoding Unicode -NoNewline
Write-Output "trace enabled in $ini"
Get-Content $ini -Encoding Unicode
