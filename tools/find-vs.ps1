# Visual Studio 2026 (18) with the x64 C++ tools (toolset v145): ACU_VS_DIR wins, else vswhere.
$dir = if ($env:ACU_VS_DIR) { $env:ACU_VS_DIR } else {
    & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -version '[18.0,19.0)' -products * `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
}
if (-not $dir) { throw 'falta Visual Studio 2026 (18) con las herramientas C++ x64: instalarlo (docs/compilar.md) o definir ACU_VS_DIR' }
$dir
