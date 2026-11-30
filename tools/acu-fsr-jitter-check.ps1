param(
    [string[]]$Modes = @('on', 'on jitter|cb 0 0', 'on jitter'),
    [string]$OutDir = "C:\personal\acu-modding\screenshots\fsr-jitter-$(Get-Date -Format 'yyyyMMdd-HHmmss')"
)
# Compares FSR variants on the running game: each mode is "<fsr tokens>|<jitter file>" (jitter part optional).
$ErrorActionPreference = 'Stop'
$tools = $PSScriptRoot
$plugins = "C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin's Creed Unity\ACUFixes\plugins"
$py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

function Save-Snap([string]$Name) {
    $p = Get-Process ACU | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
    $file = Join-Path $OutDir "$Name.png"
    & $py -I "$tools\wgc-snap.py" ($p.MainWindowHandle.ToInt64()) $file | Out-Null
    $file
}

function Get-Diff([string]$A, [string]$B) {
    & $py -I -c "import sys,numpy as n;from PIL import Image as I;a=n.asarray(I.open(sys.argv[1]).convert('L'),float)[200:1300,800:2400];b=n.asarray(I.open(sys.argv[2]).convert('L'),float)[200:1300,800:2400];print('%.2f' % n.abs(a-b).mean())" $A $B
}

function Get-Sharpness([string]$A) {
    & $py -I -c "import sys,numpy as n;from PIL import Image as I;a=n.asarray(I.open(sys.argv[1]).convert('L'),float)[200:1300,800:2400];l=4*a[1:-1,1:-1]-a[:-2,1:-1]-a[2:,1:-1]-a[1:-1,:-2]-a[1:-1,2:];print('%.2f' % l.std())" $A
}

function Read-Fps {
    $file = Join-Path $plugins 'ACUUpscale-fps.txt'
    $before = Get-Date
    while (((Get-Date) - $before).TotalSeconds -lt 6) {
        if ((Test-Path $file) -and (Get-Item $file).LastWriteTime -gt $before) { return (Get-Content $file) }
        Start-Sleep -Milliseconds 300
    }
    'fps file not updated'
}

$fsrFile = Join-Path $plugins 'ACUUpscale-fsr.txt'
$jitterFile = Join-Path $plugins 'ACUUpscale-jitter.txt'
$n = 0
foreach ($mode in $Modes) {
    $n++
    $fsr, $jitter = $mode -split '\|', 2
    Set-Content -Path $fsrFile -Value $fsr -NoNewline
    if ($jitter) { Set-Content -Path $jitterFile -Value $jitter -NoNewline } else { Remove-Item $jitterFile -ErrorAction SilentlyContinue }
    Start-Sleep -Seconds 5
    $shots = 1..4 | ForEach-Object { $s = Save-Snap "m$n-$_"; Start-Sleep -Milliseconds 400; $s }
    $stability = (1..3 | ForEach-Object { [double](Get-Diff $shots[$_ - 1] $shots[$_]) } | Measure-Object -Average).Average
    "mode '$mode': fps $(Read-Fps) | sharpness $(Get-Sharpness $shots[0]) | stability (mean abs diff between shots) $('{0:N2}' -f $stability)"
}
Remove-Item $fsrFile, $jitterFile -ErrorAction SilentlyContinue
Start-Sleep -Seconds 3
$off = 1..2 | ForEach-Object { $s = Save-Snap "off-$_"; Start-Sleep -Milliseconds 400; $s }
"fsr off: sharpness $(Get-Sharpness $off[0]) | stability $(Get-Diff $off[0] $off[1])"
Get-Content (Join-Path $plugins 'ACUUpscale.log') -Tail 400 | Select-String 'cb jitter|jitter:|upscale:' | Select-Object -Last 4 | ForEach-Object { $_.Line.Substring(0, [Math]::Min(400, $_.Line.Length)) }
"OUT $OutDir"
