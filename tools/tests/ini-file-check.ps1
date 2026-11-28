Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
Import-Module "$PSScriptRoot\..\IniFile.psm1" -Force

$script:Failures = [System.Collections.Generic.List[string]]::new()
$script:Checks = 0

function Assert-Equal {
    param(
        [Parameter(Mandatory)][string]$Name,
        [Parameter()][AllowNull()][object]$Expected,
        [Parameter()][AllowNull()][object]$Actual
    )

    $script:Checks++
    $equal = $false
    if ($null -eq $Expected) {
        $equal = $null -eq $Actual
    } elseif ($Expected -is [array]) {
        if ($Actual -is [array] -and $Expected.Count -eq $Actual.Count) {
            $equal = $true
            for ($index = 0; $index -lt $Expected.Count; $index++) {
                if (-not [object]::Equals($Expected[$index], $Actual[$index])) {
                    $equal = $false
                    break
                }
            }
        }
    } else {
        $equal = [object]::Equals($Expected, $Actual)
    }

    if (-not $equal) {
        $script:Failures.Add("$Name expected '$Expected' but got '$Actual'")
    }
}

function Test-NewlineRoundTrip {
    param([Parameter(Mandatory)][string]$NewLine)

    $tempPath = [System.IO.Path]::GetTempFileName()
    try {
        $expectedLines = [string[]]@('[Graphics]', 'ProxyLibrary=')
        $rawText = ($expectedLines -join $NewLine) + $NewLine
        $encoding = New-Object System.Text.UTF8Encoding $false
        [System.IO.File]::WriteAllText($tempPath, $rawText, $encoding)

        $ini = Read-IniFile -Path $tempPath
        Assert-Equal -Name "newline detected ($([int]$NewLine.Length))" -Expected $NewLine -Actual $ini.NewLine
        Assert-Equal -Name 'round-trip lines' -Expected $expectedLines -Actual $ini.Lines

        Write-IniFile -Path $tempPath -Lines $ini.Lines -NewLine $ini.NewLine
        $bytes = [System.IO.File]::ReadAllBytes($tempPath)
        $hasBom = $bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF
        Assert-Equal -Name 'UTF-8 output has no BOM' -Expected $false -Actual $hasBom
        Assert-Equal -Name 'written newline round-trip' -Expected $rawText -Actual ([System.IO.File]::ReadAllText($tempPath))
    } finally {
        if (Test-Path -LiteralPath $tempPath) {
            Remove-Item -LiteralPath $tempPath
        }
    }
}

$sections = [string[]]@('[A]', 'X=1', '[B]', 'X=2')
Assert-Equal -Name 'gets key in requested section' -Expected '2' -Actual (Get-IniValue -Lines $sections -Section 'B' -Key 'X')

$caseLines = [string[]]@('[Graphics]', 'proxyLibrary=')
Assert-Equal -Name 'section and key lookup is case-insensitive' -Expected '' -Actual (Get-IniValue -Lines $caseLines -Section 'graphics' -Key 'PROXYLIBRARY')
Assert-Equal -Name 'missing key returns null' -Expected $null -Actual (Get-IniValue -Lines $caseLines -Section 'Graphics' -Key 'Missing')

$replaceInput = [string[]]@('[Graphics]', 'Tessellation=0')
$replaceCopy = [string[]]@($replaceInput)
$replaced = Set-IniValue -Lines $replaceInput -Section 'Graphics' -Key 'Tessellation' -Value '1'
Assert-Equal -Name 'replaces existing key' -Expected ([string[]]@('[Graphics]', 'Tessellation=1')) -Actual $replaced
Assert-Equal -Name 'set leaves input unchanged' -Expected $replaceCopy -Actual $replaceInput

$inserted = Set-IniValue -Lines ([string[]]@('[A]', 'X=1', '', '[B]', 'X=2')) -Section 'A' -Key 'Y' -Value '3'
Assert-Equal -Name 'inserts before trailing blank and next section' -Expected ([string[]]@('[A]', 'X=1', 'Y=3', '', '[B]', 'X=2')) -Actual $inserted

$appended = Set-IniValue -Lines ([string[]]@('[A]', 'X=1')) -Section 'B' -Key 'Y' -Value '3'
Assert-Equal -Name 'appends missing section' -Expected ([string[]]@('[A]', 'X=1', '', '[B]', 'Y=3')) -Actual $appended

$oneLine = Set-IniValue -Lines ([string[]]@('[Graphics]')) -Section 'Graphics' -Key 'DistanceLOD' -Value '0'
Assert-Equal -Name 'one-line set result remains a two-item array' -Expected 2 -Actual $oneLine.Count

$removed = Remove-IniKey -Lines ([string[]]@('[A]', 'X=1', '[B]', 'X=2')) -Section 'B' -Key 'X'
Assert-Equal -Name 'removes key only from named section' -Expected ([string[]]@('[A]', 'X=1', '[B]')) -Actual $removed

Test-NewlineRoundTrip -NewLine "`r`n"
Test-NewlineRoundTrip -NewLine "`n"

if ($script:Failures.Count -gt 0) {
    foreach ($failure in $script:Failures) {
        Write-Output $failure
    }
    exit 1
}

Write-Output "OK $script:Checks checks"
exit 0