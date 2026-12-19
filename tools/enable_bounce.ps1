# Installs the current dist zip and turns on the bounce lighting ([bounce] enabled=1) in the user's
# settings.overrides.ini (UTF-16; SWML reads it on top of settings.default.ini). Pass -Debug1 to also show only the
# bounce light: that view only exists in the development build, so -Debug1 installs the -dev zip
# (build.bat dev; package.py --dev).
param([switch]$Debug1)
function Set-IniKey([string]$text, [string]$section, [string]$key, [string]$value) {
    $sec = [regex]::Escape($section)
    if ($text -notmatch "(?m)^\[$sec\]") { return $text.TrimEnd() + "`r`n`r`n[$section]`r`n$key=$value`r`n" }
    $m = [regex]::Match($text, "(?ms)^\[$sec\][^\[]*")
    $body = $m.Value
    if ($body -match "(?m)^$key=") { $body = $body -replace "(?m)^$key=[^\r\n]*", "$key=$value" }
    else { $body = $body -replace "^(\[$sec\][^\r\n]*)(\r?\n|$)", "`$1`r`n$key=$value`r`n" }
    return $text.Substring(0, $m.Index) + $body + $text.Substring($m.Index + $m.Length)
}
& "$PSScriptRoot\install.ps1" -Dev:$Debug1
$ini = "$env:LOCALAPPDATA\swml\mods\glass_reflections\settings.overrides.ini"
$text = if (Test-Path $ini) { Get-Content $ini -Raw -Encoding Unicode } else { "; User overrides only. Omitted keys use shipped defaults.`r`n" }
$text = Set-IniKey $text 'bounce' 'enabled' '1'
if ($Debug1) { $text = Set-IniKey $text 'bounce' 'debug' '1' }
Set-Content -Path $ini -Value $text -Encoding Unicode -NoNewline
Write-Output "bounce enabled in $ini"
Get-Content $ini -Encoding Unicode
