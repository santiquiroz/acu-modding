$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
& "$(& "$PSScriptRoot\find-vs.ps1")\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null

function Build-Lib([string]$Tree, [string]$Name) {
    msbuild "$Tree\CommonLibACU\$Name\$Name.vcxproj" -nologo -v:minimal -m `
        -p:Configuration=Release -p:Platform=x64 -p:PlatformToolset=v145 "-p:SolutionDir=$Tree\"
    if ($LASTEXITCODE -ne 0) { throw "${Name}: build falló ($LASTEXITCODE)" }
}

foreach ($name in 'ACU-RE', 'AutoAssemblerKinda', 'DearImGui', 'Serialization') { Build-Lib "$root\src\ACUFixes" $name }
# The installed loader (0.9.3) rejects plugins built against HEAD's API 0.9.3.1, so this one comes from the tag.
Build-Lib "$root\src\ACUFixes-v0.9.3" 'Common_PluginSide'
'OK ACUFixes libs'
