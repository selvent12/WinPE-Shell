# Part of WinPE-Shell. Own code, GNU LGPL 2.1 or later.
<#
.SYNOPSIS
  Runs INSIDE the WinPE image at startup (a WinPE-ShellStart run step). Extend mode + native resolution/refresh per
  monitor + primary/position from <base>\config\display.json (<base> = the folder above this script's bin\).
  Retries until the GPU driver has enumerated the outputs. Log: <base>\logs\display.log
  Then the default scale, applied LIVE (WinPE-ShellUI.exe scale <percent>; the shell restarts if it already runs):
  "scale" (percent, e.g. 150) or "dpiMode" (uniform100..uniform200) from the first file found:
    <drive>:\<StickConfig> on the boot stick = a removable or external (USB, SD, FireWire) drive, or the drive WinPE was
    started from, that has the file <drive>:\<StickMarker> (editable without a new image; the internal disks of the PC
    being examined are ignored; WPS_STICK_ALLOW_FIXED=1 in the environment accepts them, for test VMs),
    else <base>\config\display.json (from the image). Only the scale is taken from the file on the drive.
  -StickMarker '' disables the boot-stick lookup.
#>
param(
    [string]$Config = (Join-Path (Split-Path $PSScriptRoot -Parent) 'config\display.json'),
    [string]$Dll    = (Join-Path $PSScriptRoot 'DisplayLayout.dll'),
    [string]$Log    = (Join-Path (Split-Path $PSScriptRoot -Parent) 'logs\display.log'),
    [string]$Ui     = (Join-Path (Split-Path $PSScriptRoot -Parent) 'WinPE-ShellUI.exe'),
    [string]$StickMarker = 'MyPE\mype-stick',            # relative to a drive root; same file as JS_STARTMENU.extra_folders_marker
    [string]$StickConfig = 'MyPE\config\display.json',   # relative to the root of the drive with the marker
    [int]$TimeoutSec = 60
)
$ErrorActionPreference = 'Continue'
$logDir = Split-Path $Log
if ($logDir) { New-Item -ItemType Directory -Force $logDir | Out-Null }
function Write-Log($m) { $l = "{0:yyyy-MM-dd HH:mm:ss} {1}" -f (Get-Date), $m; Add-Content -Path $Log -Value $l; Write-Host $l }

# default scale (percent) from a display.json: "scale" or "dpiMode"; 0 = none
function Get-ScaleFrom([string]$file) {
    try {
        if ((Get-Item -LiteralPath $file -Force -ErrorAction Stop).Length -gt 64KB) { throw 'file larger than 64 KB' }
        $j = Get-Content -LiteralPath $file -Raw -ErrorAction Stop | ConvertFrom-Json
        $v = 0
        if ($j.PSObject.Properties['scale'] -and "$($j.scale)" -match '^\d{3}$') { $v = [int]"$($j.scale)" }
        elseif ($j.PSObject.Properties['dpiMode'] -and "$($j.dpiMode)" -match '^uniform(\d{3})$') { $v = [int]$Matches[1] }
        if ($v -ge 100 -and $v -le 500) { return $v }
        if ($v) { Write-Log "scale: $v% in $file is outside 100..500, ignored" }
    } catch { Write-Log "scale: cannot read $file ($($_.Exception.Message))" }
    0
}
function Set-StartScale {
    $pct = 0; $src = ''
    foreach ($d in $(if ($StickMarker) { [IO.DriveInfo]::GetDrives() } else { @() })) {
        if ($d.Name -like 'X:*' -or $d.DriveType -notin 'Fixed', 'Removable' -or -not $d.IsReady) { continue }
        if (-not ('BootStick' -as [type])) { Write-Log 'scale: DisplayLayout.dll not loaded, boot stick not searched'; break }
        if (-not [BootStick]::PlainFile((Join-Path $d.RootDirectory.FullName $StickMarker))) { continue }   # not the boot stick
        if (-not [BootStick]::DriveOk($d.Name[0])) { Write-Log "scale: $($d.Name) has the marker file but is an internal disk, ignored"; continue }
        $f = Join-Path $d.RootDirectory.FullName $StickConfig
        if ([BootStick]::PlainFile($f)) { $pct = Get-ScaleFrom $f; if ($pct) { $src = $f; break } }
    }
    if (-not $pct) { $pct = Get-ScaleFrom $Config; $src = $Config }
    if (-not $pct) { Write-Log 'scale: no default in the configuration'; return }
    $ui = $Ui
    if (-not (Test-Path $ui)) { Write-Log "scale: $ui missing, default $pct% not applied"; return }
    $p = Start-Process $ui -ArgumentList 'scale', $pct -PassThru -Wait
    Write-Log "scale: default $pct% from $src -> WinPE-ShellUI scale exit=$($p.ExitCode) (details in winpe-shellui.log)"
}

try {
    Add-Type -Path $Dll
    $cfg = Get-Content $Config -Raw | ConvertFrom-Json
    Write-Log "config: mode=$($cfg.mode) primary=$($cfg.primary) dpiMode=$($cfg.dpiMode)"
    $want = @($cfg.monitors).Count
    $t0 = Get-Date
    do {
        $mons = @([DisplayLayout]::List() | Where-Object { $_.Modes.Count -gt 0 })
        $paths = [DisplayLayout]::AllPathCount()
        Write-Log ("waiting: outputs with modes={0} allPaths={1} adapters={2}" -f $mons.Count, $paths, (($mons | ForEach-Object Adapter | Select-Object -Unique) -join ' / '))
        # outputs of a real GPU driver; "-notmatch" on the whole list was already true with one of them
        if (@($mons | Where-Object { $_.Adapter -notmatch 'Basic Display' }).Count -ge $want) { break }
        Start-Sleep -Seconds 3
    } while (((Get-Date) - $t0).TotalSeconds -lt $TimeoutSec)

    if ($cfg.mode -eq 'extend') { $rc = [DisplayLayout]::Extend(); Write-Log "SetDisplayConfig(EXTEND) rc=$rc"; Start-Sleep -Seconds 2 }
    $mons = @([DisplayLayout]::List() | Where-Object { $_.Modes.Count -gt 0 })
    foreach ($m in $mons) { Write-Log ("found {0} [{1}] active={2} primary={3} current={4}x{5}@{6} pos={7},{8} modes={9}" -f $m.Device, $m.Adapter, $m.Active, $m.Primary, $m.Width, $m.Height, $m.Hz, $m.X, $m.Y, $m.Modes.Count) }

    if ($mons.Count -lt 2) {
        # Fallback: one monitor (Basic Display / GOP) - use fallbackResolution if offered, never block boot
        $fb = $cfg.fallbackResolution; $m = $mons | Select-Object -First 1
        if ($m) {
            $mode = $m.Modes | Where-Object { $_ -like "$($fb.width)x$($fb.height)@*" } | Sort-Object { [int]($_ -split '@')[1] } -Descending | Select-Object -First 1
            if ($mode) { $hz = [int]($mode -split '@')[1]; $rc = [DisplayLayout]::Stage($m.Device, $fb.width, $fb.height, $hz, 0, 0, $true); $rc2 = [DisplayLayout]::Apply(); Write-Log "fallback $mode on $($m.Device): stage=$rc apply=$rc2" }
            else { Write-Log "fallback: $($fb.width)x$($fb.height) not offered by $($m.Device); keeping current" }
        }
        return
    }
    # map config monitors to outputs by native (largest) mode
    $assign = @{}
    foreach ($c in $cfg.monitors) {
        $cand = $mons | Where-Object { -not $assign.ContainsValue($_.Device) -and ($_.Modes -like "$($c.width)x$($c.height)@*") } |
                Sort-Object { ($_.Modes | ForEach-Object { $w, $r = $_ -split '@'; $a, $b = $w -split 'x'; [int]$a * [int]$b } | Measure-Object -Maximum).Maximum } -Descending | Select-Object -First 1
        if ($cand) { $assign[$c.id] = $cand.Device; Write-Log "map $($c.id) ($($c.width)x$($c.height)) -> $($cand.Device)" } else { Write-Log "WARN no output offers $($c.width)x$($c.height) for $($c.id)" }
    }
    # the main monitor: "primary", or the first one that is connected (Windows needs one at 0,0)
    $here = @($cfg.monitors | Where-Object { $assign.ContainsKey($_.id) })
    if (-not $here) { Write-Log 'WARN no configured monitor is connected; layout unchanged'; return }
    $prim = $here | Where-Object id -eq $cfg.primary | Select-Object -First 1
    if (-not $prim) { $prim = $here[0]; Write-Log "WARN primary '$($cfg.primary)' is not connected, using $($prim.id)" }
    $left = 0; $right = [int]$prim.width     # 3 and more monitors: next to each other, not on top of each other
    foreach ($c in $here) {
        $dev = $assign[$c.id]; $m = $mons | Where-Object Device -eq $dev
        $hz = $c.refresh; if (-not ($m.Modes -contains "$($c.width)x$($c.height)@$hz")) { $hz = ($m.Modes | Where-Object { $_ -like "$($c.width)x$($c.height)@*" } | ForEach-Object { [int]($_ -split '@')[1] } | Measure-Object -Maximum).Maximum; Write-Log "WARN $($c.id): $($c.refresh) Hz not offered, using $hz Hz" }
        $isPrim = $c.id -eq $prim.id
        $x = 0
        if (-not $isPrim) {
            if ($c.position -eq 'left') { $left -= [int]$c.width; $x = $left } else { $x = $right; $right += [int]$c.width }
        }
        $rc = [DisplayLayout]::Stage($dev, [int]$c.width, [int]$c.height, [int]$hz, $x, 0, $isPrim)
        Write-Log "stage $($c.id) $dev $($c.width)x$($c.height)@$hz pos=$x,0 primary=$isPrim rc=$rc"
    }
    $rc = [DisplayLayout]::Apply(); Write-Log "apply rc=$rc"
    Start-Sleep -Seconds 2
    foreach ($m in [DisplayLayout]::List() | Where-Object { $_.Active }) { Write-Log ("result {0} {1}x{2}@{3} pos={4},{5} primary={6}" -f $m.Device, $m.Width, $m.Height, $m.Hz, $m.X, $m.Y, $m.Primary) }
} catch { Write-Log "ERROR $($_.Exception.Message)" }
finally { try { Set-StartScale } catch { Write-Log "scale: ERROR $($_.Exception.Message)" } }   # also after the one-monitor fallback (return)
