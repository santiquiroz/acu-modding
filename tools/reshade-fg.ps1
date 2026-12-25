# ReShade crea una segunda instancia (ReShade2.ini) sobre la ventana de fotogramas generados. Con el mismo preset
# aplica los efectos dos veces: grano 14.4 en vez de 6.2 y 51 fps en vez de 63. Aquí se deja sin efectos.
param([string]$GameDir = "C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin's Creed Unity")
$ErrorActionPreference = 'Stop'

function Set-IniKey([string]$text, [string]$key, [string]$section, [string]$value) {
    $line = "$key=$value"
    $pattern = "(?m)^$key=[^\r\n]*"
    if ($text -match $pattern) { return [regex]::Replace($text, $pattern, { $line }) }
    $header = "(?m)^\[$section\][^\r\n]*"
    if ($text -match $header) { return [regex]::Replace($text, $header, { "[$section]`r`n$line" }) }
    return $text.TrimEnd() + "`r`n[$section]`r`n$line`r`n"
}

$preset = 'ACU-SinEfectos.ini'
$presets = Join-Path $GameDir 'reshade-presets'
New-Item -ItemType Directory -Force $presets | Out-Null
Copy-Item (Join-Path (Split-Path $PSScriptRoot -Parent) "reshade-presets\$preset") $presets -Force
$ini = Join-Path $GameDir 'ReShade2.ini'
$text = if (Test-Path $ini) { [IO.File]::ReadAllText($ini) } else { '' }
$text = Set-IniKey $text 'PresetPath' 'GENERAL' ".\reshade-presets\$preset"
$text = Set-IniKey $text 'SkipLoadingDisabledEffects' 'GENERAL' '1'
$text = Set-IniKey $text 'KeyEffects' 'INPUT' '0,0,0,0'
[IO.File]::WriteAllText($ini, $text)
"OK $ini -> $preset"