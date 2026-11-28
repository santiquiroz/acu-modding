Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$paths = @(
    (Join-Path $PSScriptRoot '..\dxvk-toggle.ps1'),
    (Join-Path $PSScriptRoot '..\IniFile.psm1'),
    (Join-Path $PSScriptRoot 'ini-file-check.ps1')
)
$failures = [System.Collections.Generic.List[string]]::new()

foreach ($path in $paths) {
    $tokens = $null
    $errors = $null
    [System.Management.Automation.Language.Parser]::ParseFile($path, [ref]$tokens, [ref]$errors) | Out-Null
    foreach ($parseError in $errors) {
        $failures.Add("${path}: $parseError")
    }
}

if ($failures.Count -gt 0) {
    foreach ($failure in $failures) {
        Write-Output $failure
    }
    exit 1
}

Write-Output 'OK parse'
exit 0