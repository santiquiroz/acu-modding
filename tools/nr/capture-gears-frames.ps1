param([string]$GowRoot = 'C:\personal\gow2-recomp', [int[]]$Chapters = @(1..29), [int]$PerChapter = 40, [int]$LoadSec = 50, [int]$Seed = 0, [string]$OutDir = (Join-Path $env:LOCALAPPDATA ("acu-modding\nr\train\frames-game-gears-" + (Get-Date -Format yyyyMMdd-HHmmss))))

$ErrorActionPreference = 'Stop'
$leaf = Split-Path -Leaf $OutDir
$prefix = 'frames-game-gears-'
if ($leaf.StartsWith($prefix)) { $stamp = $leaf.Substring($prefix.Length) } else { $stamp = Get-Date -Format 'yyyyMMdd-HHmmss' }
$work = Join-Path $GowRoot "out\nr-capture\$stamp"
$helper = Join-Path $GowRoot 'scripts\coop-instances.ps1'
$gate = Join-Path $GowRoot 'out\idle-gate\wait-idle.ps1'
$seedUser = Join-Path $GowRoot 'out\nr-live\20261203-192257\inst1\user'
$py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
$converter = Join-Path $PSScriptRoot 'png_to_frame.py'
$pics = Join-Path ([Environment]::GetFolderPath('MyPictures')) 'Gears of War 2 PC'
$toggle = Join-Path $env:USERPROFILE '.claude\scripts\ollama-gpu-toggle.ps1'
$ollamaRoot = Join-Path $env:LOCALAPPDATA 'Programs\Ollama'
New-Item -ItemType Directory -Force $work | Out-Null
New-Item -ItemType Directory -Force $OutDir | Out-Null

# Append a timestamped line to job.log and the host: Log 'message'
function Log([string]$m) { $line = "$(Get-Date -Format HH:mm:ss) $m"; Add-Content -Path (Join-Path $work 'job.log') -Value $line; Write-Host $line }
# Run coop-instances.ps1 with -OutDir $work and return its exit code: Helper start -Count 1 -OutDir (unused, fixed to $work)
function Helper { $a = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $helper) + $args + @('-OutDir', $work); $r = (& powershell @a 2>&1 | Out-String).Trim(); $script:helperOut = $r; Log "  $($args[0]) -> $r"; return $LASTEXITCODE }
# Set a game cvar on instance 1: Set-Cvar gow2_nr false
function Set-Cvar([string]$name, [string]$value) { Helper cmd -Instance 1 -Command "!set $name $value" | Out-Null }
# Format a number with a dot decimal separator: Format-Num $rx
function Format-Num([double]$v) { return $v.ToString('0.###', [System.Globalization.CultureInfo]::InvariantCulture) }
# True while instance 1 still runs (status through Helper): Test-Running
function Test-Running { Helper status | Out-Null; $t = $script:helperOut; return (($t -notmatch 'running=False') -and ($t -notmatch 'USER RETURNED')) }
# Capture one F12 screenshot and convert it to a training frame: Capture-Frame 3 7
function Capture-Frame([int]$ch, [int]$i) {
    $script:shotN++
    $script:captures++
    $before = Get-Date
    Set-Cvar present_screenshot_request $script:shotN
    $new = $null
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while ($clock.Elapsed.TotalSeconds -lt 6) {
        $cand = Get-ChildItem $pics -Filter *.png -ErrorAction SilentlyContinue | Where-Object { $_.LastWriteTime -ge $before.AddSeconds(-1) } | Sort-Object LastWriteTime | Select-Object -Last 1
        if ($cand) { $new = $cand; break }
        Start-Sleep -Milliseconds 250
    }
    if (-not $new) { $script:missing++; Log ("  game_{0:00}_{1:000} missing PNG" -f $ch, $i); return }
    $dest = Join-Path $OutDir ("game_{0:00}_{1:000}.png" -f $ch, $i)
    & $py "$converter" "$($new.FullName)" "$dest" --min-mean 25 --min-std 20
    $code = $LASTEXITCODE
    if ($code -eq 0) { $script:saved++; Log ("  saved game_{0:00}_{1:000}.png" -f $ch, $i) }
    elseif ($code -eq 4) { $script:skipped++; Log ("  skipped game_{0:00}_{1:000}.png" -f $ch, $i) }
    else { $script:missing++; Log ("  converter exit $code for game_{0:00}_{1:000}.png" -f $ch, $i) }
    Remove-Item -LiteralPath $new.FullName -Force -ErrorAction SilentlyContinue
}

$wasOllama = $false
foreach ($p in (Get-Process -ErrorAction SilentlyContinue)) { try { if ($p.Path -like "$ollamaRoot*") { $wasOllama = $true; break } } catch { } }
if ($wasOllama) { & $toggle pause }
$script:helperOut = ''
$script:saved = 0
$script:skipped = 0
$script:missing = 0
$script:captures = 0
$script:shotN = 0
$script:alive = $true
$script:stopCode = 0
try {
    do { & powershell -NoProfile -ExecutionPolicy Bypass -File $gate -Seconds 180 -MaxWaitSec 540; $g = $LASTEXITCODE } while ($g -eq 75)
    if ($g -ne 0) { Log "idle gate exit $g"; exit $g }
    Log "idle: starting in $work"
    if ($Seed -ne 0) { $rnd = New-Object System.Random -ArgumentList $Seed } else { $rnd = New-Object System.Random }
    $common = '--fullscreen=true --resolution_scale=2 --gow2_render_scale=100 --gow2_temporal=false --gow2_upscaler=off --gow2_nr=false --gow2_frame_generation=off --present_hdr=false --gow2_update_check=false --gow2_update_auto_install=false --gow2_skip_intro_movies=true --gow2_show_fps=false'
    $code = Helper start -Count 1 -Width 2560 -Height 1440 -SeedUser $seedUser -Common $common
    if ($code -ne 0) { Log "start failed $code"; exit 1 }
    try {
        if ((Helper waitlog -Instance 1 -Pattern 'DEVCMD on:' -TimeoutSec 180) -ne 0) { throw 'no DEVCMD' }
        Start-Sleep -Seconds 10
        foreach ($ch in $Chapters) {
            if (-not $script:alive) { break }
            Log "chapter $ch"
            if ((Helper chapter -Chapter $ch -TimeoutSec 60) -ne 0) { Log "chapter $ch failed, next"; continue }
            Start-Sleep -Seconds $LoadSec
            Helper pad -Instance 1 -Pad Back -Hold 300 | Out-Null
            Start-Sleep -Seconds 8
            $s0 = $script:saved; $k0 = $script:skipped; $m0 = $script:missing
            for ($i = 1; $i -le $PerChapter; $i++) {
                if (-not $script:alive) { break }
                $rx = $rnd.NextDouble() * 1.6 - 0.8
                $ry = $rnd.NextDouble() * 0.6 - 0.3
                $lookMs = $rnd.Next(300, 1201)
                Helper hold -Instance 1 -Pad ("RX=" + (Format-Num $rx) + " RY=" + (Format-Num $ry)) | Out-Null
                Start-Sleep -Milliseconds $lookMs
                Helper release -Instance 1 | Out-Null
                $roll = $rnd.NextDouble()
                if ($roll -lt 0.7) {
                    $lx = $rnd.NextDouble() * 0.6 - 0.3
                    $walkMs = $rnd.Next(800, 3001)
                    Helper hold -Instance 1 -Pad ("LY=1 LX=" + (Format-Num $lx)) | Out-Null
                    Start-Sleep -Milliseconds $walkMs
                    Helper release -Instance 1 | Out-Null
                } elseif ($roll -lt 0.85) { Helper pad -Instance 1 -Pad A -Hold 200 | Out-Null }
                Start-Sleep -Milliseconds 1500
                Capture-Frame $ch $i
                if (($script:captures % 10) -eq 0) { if (-not (Test-Running)) { $script:alive = $false; Log 'instance gone, stopping'; break } }
            }
            Log ("chapter {0:00} saved {1} skipped {2} missing {3}" -f $ch, ($script:saved - $s0), ($script:skipped - $k0), ($script:missing - $m0))
        }
    } catch { Log "error: $_" }
    finally {
        $script:stopCode = Helper stop
        Log "stop exit $script:stopCode"
    }
} finally { if ($wasOllama) { & $toggle resume } }
if ($script:stopCode -eq 3) { Log 'user came back: captures may be partial' }
Log "capture: $script:saved frames in $OutDir"
if ($script:stopCode -eq 3) { exit 3 }
if ($script:saved -gt 0) { exit 0 } else { exit 1 }
