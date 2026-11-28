param(
    [Parameter(Mandatory)][ValidateSet('On', 'Off', 'Status')][string]$Mode,
    [string]$GameDir = 'C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin''s Creed Unity',
    [string]$StagingDir = (Join-Path $PSScriptRoot '..\staging\dxvk'),
    [string]$BackupDir = (Join-Path $PSScriptRoot '..\backups'),
    [string]$AcuIni = (Join-Path $env:USERPROFILE 'Documents\Assassin''s Creed Unity\ACU.ini')
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'IniFile.psm1') -Force

$ManagedFiles = @('d3d11.dll', 'dxgi_dxvk.dll', 'dxvk.conf', 'commandline.txt')
$LodSettings = [ordered]@{
    Tessellation = '1'
    LODBlend = '1'
    DistanceLODEnabled = '1'
    DistanceLOD = '0'
    MaxNPCLODLevel = '5'
    MaxNumNPCs = '60'
    SmallObjectsCullDistanceModifier = '1'
    MediumObjectsCullDistanceModifier = '1'
}
$ReShadeIni = Join-Path $GameDir 'ReShade.ini'
$PreDxvkBackup = Join-Path $BackupDir 'ACU.ini.pre-dxvk'

function Get-FileSha256 {
    param([Parameter(Mandatory)][string]$Path)

    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}

function Test-AcuRunning {
    return (@(Get-Process -Name 'ACU' -ErrorAction SilentlyContinue).Count -gt 0)
}

function Assert-AcuStopped {
    if (Test-AcuRunning) {
        throw 'Cerrá el juego primero'
    }
}

function Get-IniFileValue {
    param(
        [Parameter(Mandatory)][string]$Path,
        [Parameter(Mandatory)][string]$Section,
        [Parameter(Mandatory)][string]$Key
    )

    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        return $null
    }
    $ini = Read-IniFile -Path $Path
    return Get-IniValue -Lines $ini.Lines -Section $Section -Key $Key
}

function Set-ReShadeProxy {
    param(
        [Parameter(Mandatory)][string]$Enabled,
        [Parameter(Mandatory)][AllowEmptyString()][string]$Library
    )

    $ini = Read-IniFile -Path $ReShadeIni
    $lines = Set-IniValue -Lines $ini.Lines -Section 'PROXY' -Key 'EnableProxyLibrary' -Value $Enabled
    $lines = Set-IniValue -Lines $lines -Section 'PROXY' -Key 'ProxyLibrary' -Value $Library
    Write-IniFile -Path $ReShadeIni -Lines $lines -NewLine $ini.NewLine
}

function Set-AcuLodSettings {
    $ini = Read-IniFile -Path $AcuIni
    foreach ($key in $LodSettings.Keys) {
        $ini.Lines = Set-IniValue -Lines $ini.Lines -Section 'Graphics' -Key $key -Value $LodSettings[$key]
    }
    Write-IniFile -Path $AcuIni -Lines $ini.Lines -NewLine $ini.NewLine
}

function Invoke-DxvkOn {
    Assert-AcuStopped
    if (-not (Test-Path -LiteralPath $ReShadeIni -PathType Leaf)) {
        throw "ReShade.ini not found: $ReShadeIni"
    }
    if (-not (Test-Path -LiteralPath $AcuIni -PathType Leaf)) {
        throw "ACU.ini not found: $AcuIni"
    }

    foreach ($name in $ManagedFiles) {
        $stagingPath = Join-Path $StagingDir $name
        if (-not (Test-Path -LiteralPath $stagingPath -PathType Leaf)) {
            throw "Missing staged managed file: $name"
        }
    }
    foreach ($name in $ManagedFiles) {
        $gamePath = Join-Path $GameDir $name
        if ((Test-Path -LiteralPath $gamePath -PathType Leaf) -and
            (Get-FileSha256 -Path $gamePath) -ne (Get-FileSha256 -Path (Join-Path $StagingDir $name))) {
            throw "Refusing to overwrite foreign file: $name"
        }
    }

    foreach ($name in $ManagedFiles) {
        Copy-Item -LiteralPath (Join-Path $StagingDir $name) -Destination (Join-Path $GameDir $name) -Force
        Write-Output "Copied $name into the game directory"
    }

    Set-ReShadeProxy -Enabled '1' -Library 'dxgi_dxvk.dll'
    Write-Output 'Enabled the ReShade proxy for DXVK'

    if (-not (Test-Path -LiteralPath $PreDxvkBackup -PathType Leaf)) {
        [System.IO.Directory]::CreateDirectory($BackupDir) | Out-Null
        Copy-Item -LiteralPath $AcuIni -Destination $PreDxvkBackup
        Write-Output "Created ACU.ini backup: $PreDxvkBackup"
    }

    Set-AcuLodSettings
    Write-Output 'Applied ACU.ini graphics settings'
}

function Invoke-DxvkOff {
    Assert-AcuStopped
    foreach ($name in $ManagedFiles) {
        $gamePath = Join-Path $GameDir $name
        if (-not (Test-Path -LiteralPath $gamePath -PathType Leaf)) {
            continue
        }

        $stagingPath = Join-Path $StagingDir $name
        if ((Test-Path -LiteralPath $stagingPath -PathType Leaf) -and
            (Get-FileSha256 -Path $gamePath) -eq (Get-FileSha256 -Path $stagingPath)) {
            Remove-Item -LiteralPath $gamePath
            Write-Output "Removed managed file $name"
        } else {
            Write-Warning "Keeping foreign or unverifiable file $name"
        }
    }

    if (Test-Path -LiteralPath $ReShadeIni -PathType Leaf) {
        Set-ReShadeProxy -Enabled '0' -Library ''
        Write-Output 'Disabled the ReShade proxy'
    } else {
        Write-Warning "ReShade.ini not found: $ReShadeIni"
    }

    if (-not (Test-Path -LiteralPath $PreDxvkBackup -PathType Leaf)) {
        Write-Warning "Pre-DXVK backup not found; ACU.ini was left untouched: $PreDxvkBackup"
        return
    }

    $backupIni = Read-IniFile -Path $PreDxvkBackup
    $currentIni = Read-IniFile -Path $AcuIni
    foreach ($key in $LodSettings.Keys) {
        $value = Get-IniValue -Lines $backupIni.Lines -Section 'Graphics' -Key $key
        if ($null -eq $value) {
            $currentIni.Lines = Remove-IniKey -Lines $currentIni.Lines -Section 'Graphics' -Key $key
        } else {
            $currentIni.Lines = Set-IniValue -Lines $currentIni.Lines -Section 'Graphics' -Key $key -Value $value
        }
    }
    Write-IniFile -Path $AcuIni -Lines $currentIni.Lines -NewLine $currentIni.NewLine
    Write-Output 'Restored ACU.ini graphics settings from backup'

    Remove-Item -LiteralPath $PreDxvkBackup
    Write-Output 'Deleted the pre-DXVK ACU.ini backup'
}

function Show-DxvkStatus {
    foreach ($name in $ManagedFiles) {
        $gamePath = Join-Path $GameDir $name
        $stagingPath = Join-Path $StagingDir $name
        if (-not (Test-Path -LiteralPath $gamePath -PathType Leaf)) {
            $state = 'absent'
        } elseif ((Test-Path -LiteralPath $stagingPath -PathType Leaf) -and
            (Get-FileSha256 -Path $gamePath) -eq (Get-FileSha256 -Path $stagingPath)) {
            $state = 'staging'
        } else {
            $state = 'foreign'
        }
        Write-Output "${name}: $state"
    }

    foreach ($key in @('EnableProxyLibrary', 'ProxyLibrary')) {
        $value = Get-IniFileValue -Path $ReShadeIni -Section 'PROXY' -Key $key
        if ($null -eq $value) {
            $value = '(none)'
        }
        Write-Output "ReShade PROXY $key=$value"
    }
    foreach ($key in $LodSettings.Keys) {
        $value = Get-IniFileValue -Path $AcuIni -Section 'Graphics' -Key $key
        if ($null -eq $value) {
            $value = '(none)'
        }
        Write-Output "ACU.ini Graphics $key=$value"
    }

    $running = if (Test-AcuRunning) { 'yes' } else { 'no' }
    $backupExists = if (Test-Path -LiteralPath $PreDxvkBackup -PathType Leaf) { 'yes' } else { 'no' }
    Write-Output "ACU running: $running"
    Write-Output "Pre-DXVK backup exists: $backupExists"
}

switch ($Mode) {
    'On' { Invoke-DxvkOn }
    'Off' { Invoke-DxvkOff }
    'Status' { Show-DxvkStatus }
}