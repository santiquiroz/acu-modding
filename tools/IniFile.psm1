Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Read-IniFile {
    param(
        [Parameter(Mandatory)][string]$Path
    )

    $rawText = [System.IO.File]::ReadAllText($Path)
    $newLine = if ($rawText.Contains("`r`n")) { "`r`n" } else { "`n" }
    $parts = $rawText.Split([string[]]@($newLine), [System.StringSplitOptions]::None)
    if ($rawText.EndsWith($newLine) -and $parts.Length -gt 0 -and $parts[$parts.Length - 1] -eq '') {
        if ($parts.Length -eq 1) {
            $parts = [string[]]@()
        } else {
            $parts = $parts[0..($parts.Length - 2)]
        }
    }

    return [pscustomobject]@{
        Lines = [string[]]$parts
        NewLine = $newLine
    }
}

function Write-IniFile {
    param(
        [Parameter(Mandatory)][string]$Path,
        [Parameter(Mandatory)][AllowEmptyCollection()][AllowEmptyString()][string[]]$Lines,
        [Parameter(Mandatory)][string]$NewLine
    )

    $encoding = New-Object System.Text.UTF8Encoding $false
    [System.IO.File]::WriteAllText($Path, (($Lines -join $NewLine) + $NewLine), $encoding)
}

function Get-IniValue {
    param(
        [Parameter(Mandatory)][AllowEmptyCollection()][AllowEmptyString()][string[]]$Lines,
        [Parameter(Mandatory)][string]$Section,
        [Parameter(Mandatory)][string]$Key
    )

    $sectionPattern = '^\s*\[' + [regex]::Escape($Section) + '\]\s*$'
    $keyPattern = '^\s*' + [regex]::Escape($Key) + '\s*='
    $inSection = $false

    foreach ($line in $Lines) {
        if (-not $inSection) {
            if ([regex]::IsMatch($line, $sectionPattern, [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)) {
                $inSection = $true
            }
            continue
        }

        if ($line.StartsWith('[')) {
            return $null
        }

        if ([regex]::IsMatch($line, $keyPattern, [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)) {
            $equalsIndex = $line.IndexOf('=')
            return $line.Substring($equalsIndex + 1).Trim()
        }
    }

    return $null
}

function Set-IniValue {
    param(
        [Parameter(Mandatory)][AllowEmptyCollection()][AllowEmptyString()][string[]]$Lines,
        [Parameter(Mandatory)][string]$Section,
        [Parameter(Mandatory)][string]$Key,
        [Parameter(Mandatory)][AllowEmptyString()][string]$Value
    )

    $result = [System.Collections.Generic.List[string]]::new()
    foreach ($line in $Lines) {
        $result.Add($line)
    }

    $sectionPattern = '^\s*\[' + [regex]::Escape($Section) + '\]\s*$'
    $keyPattern = '^\s*' + [regex]::Escape($Key) + '\s*='
    $sectionIndex = -1
    for ($index = 0; $index -lt $result.Count; $index++) {
        if ([regex]::IsMatch($result[$index], $sectionPattern, [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)) {
            $sectionIndex = $index
            break
        }
    }

    if ($sectionIndex -lt 0) {
        if ($result.Count -gt 0 -and -not [string]::IsNullOrWhiteSpace($result[$result.Count - 1])) {
            $result.Add('')
        }
        $result.Add("[$Section]")
        $result.Add("$Key=$Value")
        $output = [string[]]$result.ToArray()
        return ,$output
    }

    $sectionEnd = $result.Count
    for ($index = $sectionIndex + 1; $index -lt $result.Count; $index++) {
        if ($result[$index].StartsWith('[')) {
            $sectionEnd = $index
            break
        }
    }

    for ($index = $sectionIndex + 1; $index -lt $sectionEnd; $index++) {
        if ([regex]::IsMatch($result[$index], $keyPattern, [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)) {
            $result[$index] = "$Key=$Value"
            $output = [string[]]$result.ToArray()
            return ,$output
        }
    }

    $insertIndex = $sectionIndex
    for ($index = $sectionIndex + 1; $index -lt $sectionEnd; $index++) {
        if (-not [string]::IsNullOrWhiteSpace($result[$index])) {
            $insertIndex = $index
        }
    }
    $result.Insert($insertIndex + 1, "$Key=$Value")
    $output = [string[]]$result.ToArray()
    return ,$output
}

function Remove-IniKey {
    param(
        [Parameter(Mandatory)][AllowEmptyCollection()][AllowEmptyString()][string[]]$Lines,
        [Parameter(Mandatory)][string]$Section,
        [Parameter(Mandatory)][string]$Key
    )

    $result = [System.Collections.Generic.List[string]]::new()
    foreach ($line in $Lines) {
        $result.Add($line)
    }

    $sectionPattern = '^\s*\[' + [regex]::Escape($Section) + '\]\s*$'
    $keyPattern = '^\s*' + [regex]::Escape($Key) + '\s*='
    $inSection = $false
    for ($index = 0; $index -lt $result.Count; $index++) {
        if (-not $inSection) {
            if ([regex]::IsMatch($result[$index], $sectionPattern, [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)) {
                $inSection = $true
            }
            continue
        }

        if ($result[$index].StartsWith('[')) {
            break
        }

        if ([regex]::IsMatch($result[$index], $keyPattern, [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)) {
            $result.RemoveAt($index)
            break
        }
    }

    $output = [string[]]$result.ToArray()
    return ,$output
}

Export-ModuleMember -Function Read-IniFile, Write-IniFile, Get-IniValue, Set-IniValue, Remove-IniKey