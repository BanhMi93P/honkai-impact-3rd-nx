param(
    [int]$Seconds = 20,
    [string]$ScreenshotPath = 'e:\!port\Honkai Impact 3rd\.tmp\ryujinx_boot.png',
    [string]$RyujinxExe = ''
)

$ErrorActionPreference = 'Stop'
$root = 'e:\!port\Honkai Impact 3rd'
$tmp  = Join-Path $root '.tmp'
$env:TEMP = $tmp
$env:TMP  = $tmp
New-Item -ItemType Directory -Force -Path $tmp | Out-Null

# Prefer self-contained Ryujinx copied inside project folder
if (-not $RyujinxExe) {
    $candidates = @(
        (Join-Path $root 'ryujinx\Ryujinx.exe'),
        'E:\!port\sekiro\ryujinx\bin\Ryujinx.exe'
    )
    foreach ($c in $candidates) {
        if (Test-Path -LiteralPath $c) { $RyujinxExe = $c; break }
    }
}
if (-not $RyujinxExe -or -not (Test-Path -LiteralPath $RyujinxExe)) {
    throw "Ryujinx.exe not found."
}

$ryuDir = Split-Path -Parent $RyujinxExe
$portableDir = Join-Path $ryuDir 'portable'
$binLogs = Join-Path $ryuDir 'Logs'
if (Test-Path -LiteralPath (Join-Path $portableDir 'prod.keys')) {
    $dataDir = $portableDir
    $ryuLogsDir = if (Test-Path -LiteralPath $binLogs) { $binLogs } else { Join-Path $dataDir 'Logs' }
    $usePortableArg = $true
} else {
    $dataDir = Join-Path $env:APPDATA 'Ryujinx'
    $ryuLogsDir = if (Test-Path -LiteralPath $binLogs) { $binLogs } else { Join-Path $dataDir 'Logs' }
    $usePortableArg = $false
}

$sdSwitch   = Join-Path $dataDir 'sdcard\switch'
$junc       = Join-Path $sdSwitch 'Honkai-Impact-3rd-nx'
$swTarget   = Join-Path $root 'switch\Honkai-Impact-3rd-nx'
$nro        = Join-Path $swTarget 'Honkai-Impact-3rd-nx.nro'
$bh3LogsDir = Join-Path $swTarget 'logs'

if (-not (Test-Path -LiteralPath $nro)) { throw "NRO not found: $nro" }

# Ensure 0-byte NTFS Junction: <ryujinx>/sdcard/switch/Honkai-Impact-3rd-nx -> e:\!port\Honkai Impact 3rd\switch\Honkai-Impact-3rd-nx
New-Item -ItemType Directory -Force -Path $sdSwitch | Out-Null
if (Test-Path -LiteralPath $junc) {
    $item = Get-Item -LiteralPath $junc -Force
    if (-not ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        Remove-Item -LiteralPath $junc -Recurse -Force
        New-Item -ItemType Junction -Path $junc -Target $swTarget | Out-Null
        Write-Output "[ryu] Replaced dir with Junction: $junc -> $swTarget"
    } else {
        Write-Output "[ryu] Junction active: $junc -> $($item.Target)"
    }
} else {
    New-Item -ItemType Junction -Path $junc -Target $swTarget | Out-Null
    Write-Output "[ryu] Created Junction: $junc -> $swTarget"
}

Get-Process -Name 'Ryujinx' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 500

New-Item -ItemType Directory -Force -Path $bh3LogsDir, (Join-Path $bh3LogsDir 'shaders'), (Join-Path $bh3LogsDir 'dumped_shaders') | Out-Null
Get-ChildItem -LiteralPath $bh3LogsDir -File -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue

$startTime = Get-Date
$stdout = Join-Path $tmp 'ryu_stdout.txt'
$stderr = Join-Path $tmp 'ryu_stderr.txt'
Remove-Item -Force -ErrorAction SilentlyContinue $stdout, $stderr

Write-Output "[ryu] Launching $RyujinxExe (data=$dataDir) with $nro (${Seconds}s)..."
$ryuArgs = if ($usePortableArg) { @("-r", "`"$dataDir`"", "`"$nro`"") } else { @("`"$nro`"") }
$proc = Start-Process -FilePath $RyujinxExe -ArgumentList $ryuArgs -WorkingDirectory $ryuDir -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr

$deadline = $startTime.AddSeconds($Seconds)
while ((Get-Date) -lt $deadline) {
    if ($proc.HasExited) {
        Write-Output "[ryu] Exited early after $([math]::Round(((Get-Date) - $startTime).TotalSeconds, 1))s (code=$($proc.ExitCode))"
        break
    }
    Start-Sleep -Milliseconds 500
}

if (-not $proc.HasExited -and $ScreenshotPath) {
    try {
        Add-Type -AssemblyName System.Drawing
        Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public class Bh3WinRect {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr hWnd, IntPtr hdcBlt, uint nFlags);
}
"@
        $proc.Refresh()
        if ($proc.MainWindowHandle -ne [IntPtr]::Zero) {
            $r = New-Object Bh3WinRect+RECT
            [Bh3WinRect]::GetWindowRect($proc.MainWindowHandle, [ref]$r) | Out-Null
            $w = $r.Right - $r.Left
            $h = $r.Bottom - $r.Top
            if ($w -gt 0 -and $h -gt 0) {
                $bmp = New-Object System.Drawing.Bitmap $w, $h
                $g = [System.Drawing.Graphics]::FromImage($bmp)
                $hdc = $g.GetHdc()
                $ok = [Bh3WinRect]::PrintWindow($proc.MainWindowHandle, $hdc, 2)
                $g.ReleaseHdc($hdc)
                $g.Dispose()
                New-Item -ItemType Directory -Force -Path (Split-Path -Parent $ScreenshotPath) | Out-Null
                $bmp.Save($ScreenshotPath, [System.Drawing.Imaging.ImageFormat]::Png)
                $bmp.Dispose()
                Write-Output "[ryu] Saved screenshot: $ScreenshotPath (${w}x${h}, PrintWindow=$ok)"
            }
        }
    } catch {
        Write-Output "[ryu/WARN] Screenshot failed: $($_.Exception.Message)"
    }
}

if (-not $proc.HasExited) {
    try {
        $null = $proc.CloseMainWindow()
        if (-not $proc.WaitForExit(3000)) { $proc.Kill() }
    } catch {}
    Write-Output "[ryu] Stopped Ryujinx after ${Seconds}s."
}

Write-Output "`n=== HONKAI-IMPACT-3RD-NX LOGS ($bh3LogsDir) ==="
$files = Get-ChildItem -LiteralPath $bh3LogsDir -File -ErrorAction SilentlyContinue
if (-not $files) {
    Write-Output "(no log files created in $bh3LogsDir)"
}
foreach ($f in $files) {
    Write-Output "--- $($f.Name) ($($f.Length) B) ---"
    $lines = Get-Content -LiteralPath $f.FullName -ErrorAction SilentlyContinue
    if ($lines.Count -gt 120) {
        Write-Output "  [HEAD 60]"; $lines | Select-Object -First 60 | Write-Output
        Write-Output "  [... $($lines.Count - 120) skipped ...]"
        Write-Output "  [TAIL 60]"; $lines | Select-Object -Last 60 | Write-Output
    } else {
        $lines | Write-Output
    }
}

$sh1 = (Get-ChildItem -LiteralPath (Join-Path $bh3LogsDir 'shaders') -File -ErrorAction SilentlyContinue | Measure-Object).Count
$sh2 = (Get-ChildItem -LiteralPath (Join-Path $bh3LogsDir 'dumped_shaders') -File -ErrorAction SilentlyContinue | Measure-Object).Count
Write-Output "`n=== DUMPED SHADERS: shaders=$sh1 dumped_shaders=$sh2 ==="
if (Test-Path -LiteralPath $ryuLogsDir) {
    $latestRyuLog = Get-ChildItem -LiteralPath $ryuLogsDir -Filter 'Ryujinx_*.log' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if ($latestRyuLog -and $latestRyuLog.LastWriteTime -ge $startTime) {
        Write-Output "`n=== RYUJINX LOG TAIL ($($latestRyuLog.Name)) ==="
        Get-Content -LiteralPath $latestRyuLog.FullName -Tail 35 -ErrorAction SilentlyContinue | Write-Output
    }
}
