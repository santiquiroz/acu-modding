param([int]$SpamSeconds = 90, [int]$SpamEvery = 3, [int]$SnapEvery = 6, [string]$OutDir, [string]$SpamKey = 'SPACE')
$ErrorActionPreference = 'Stop'
$S = $PSScriptRoot
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
Start-Process 'uplay://launch/720/0'
$t0 = Get-Date
$p = $null
while (((Get-Date) - $t0).TotalSeconds -lt 480) {
    $p = Get-Process ACU -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
    if ($p) { break }
    Start-Sleep -Seconds 2
}
if (-not $p) { 'NO_WINDOW'; exit 1 }
"WINDOW after $([int]((Get-Date) - $t0).TotalSeconds)s pid=$($p.Id)"
$py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
$w0 = Get-Date
$nextSnap = 0; $nextKey = 4; $i = 0
while (((Get-Date) - $w0).TotalSeconds -lt $SpamSeconds) {
    $e = ((Get-Date) - $w0).TotalSeconds
    $p.Refresh()
    if ($p.HasExited) { "CRASH at ${e}s"; exit 2 }
    if ($e -ge $nextKey) { & "$S/acu-keys.ps1" -Keys $SpamKey -GapMs 50; $nextKey += $SpamEvery }
    if ($e -ge $nextSnap) {
        $i++; $f = Join-Path $OutDir ('s{0:D2}-{1:D3}.png' -f $i, [int]$e)
        & $py -I 'C:\personal\acu-modding\tools\wgc-snap.py' ($p.MainWindowHandle.ToInt64()) $f | Out-Null
        $nextSnap += $SnapEvery
    }
    Start-Sleep -Milliseconds 300
}
& python -c "
import sys, glob
from PIL import Image, ImageDraw
fs = sorted(glob.glob(sys.argv[1] + '/s*.png'))
th = [Image.open(f).convert('RGB').resize((320, 180)) for f in fs]
cols = 4; rows = (len(th) + cols - 1) // cols
sheet = Image.new('RGB', (cols * 320, rows * 196), 'black')
d = ImageDraw.Draw(sheet)
for n, (f, t) in enumerate(zip(fs, th)):
    x, y = (n % cols) * 320, (n // cols) * 196
    sheet.paste(t, (x, y + 16)); d.text((x + 4, y + 2), f.split('\\')[-1].split('/')[-1], fill='yellow')
sheet.save(sys.argv[1] + '/sheet.png'); print('sheet', len(th))
" $OutDir
"DONE pid=$($p.Id) hwnd=$($p.MainWindowHandle.ToInt64())"
