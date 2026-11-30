# Launch Eden, advance to gameplay, sweep the right stick, and report the camera deltas and the flip
# pacing. Self-contained (no other PowerShell file is dot-sourced).
#
#   1. launch Eden with the NRO (any running eden is closed first)
#   2. wait for the EMULATOR window, wait 25 s (load + intro)
#   3. keyboard X (= console A), 5 s, X, 3 s, X, 6 s  -> Quest Log 1 is loaded
#   4. wait for the camera trace to show gameplay steps
#   5. hold the right stick right, left, up, down (each with a pause after it)
#   6. report: per-run camera deltas (plateau, ramp, gaps) and the [gx2 flips] cadence
#
# Focus is keyboard only: bring Eden forward, SetFocus on the emulator window. Nothing is clicked -
# the picture is a touch surface in the emulator and in the game.

param(
    [string]$Nro = 'D:\Programowanie\Switch\SwitchWakerHD\build\switch-dk\wwhd.nro',
    [string]$EdenExe = 'D:\Nintendo Switch\eden\eden-portable\eden.exe',
    [string]$WorkDir = 'C:\Users\maniman303\AppData\Roaming\eden\sdmc\switch\wwhd',
    [string]$TracePath = 'C:\Users\maniman303\AppData\Roaming\eden\sdmc\camera_eden.txt',
    [int]$LoadSec = 25,
    [int]$WindowWaitSec = 90,
    [int]$SettleSec = 4,
    [int]$HoldRightMs = 5000,
    [int]$HoldLeftMs = 5000,
    [int]$HoldUpMs = 2500,
    [int]$HoldDownMs = 2500,
    [int]$BetweenMs = 2000,
    [switch]$NoCamera,
    [switch]$Probe
)
$ErrorActionPreference = 'Stop'

if (-not ('EdenWin2' -as [type])) {
Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;

public static class EdenWin2
{
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [StructLayout(LayoutKind.Sequential)] public struct KEYBDINPUT { public ushort wVk, wScan; public uint dwFlags, time; public IntPtr extra; }
    [StructLayout(LayoutKind.Sequential)] public struct MOUSEINPUT { public int dx, dy; public uint data, flags, time; public IntPtr extra; }
    [StructLayout(LayoutKind.Explicit)]  public struct INPUTUNION { [FieldOffset(0)] public MOUSEINPUT mi; [FieldOffset(0)] public KEYBDINPUT ki; }
    [StructLayout(LayoutKind.Sequential)] public struct INPUT { public uint type; public INPUTUNION u; }
    [StructLayout(LayoutKind.Sequential)]
    public struct GUITHREADINFO
    {
        public int cbSize; public uint flags;
        public IntPtr hwndActive, hwndFocus, hwndCapture, hwndMenuOwner, hwndMoveSize, hwndCaret;
        public RECT rcCaret;
    }

    public delegate bool EnumProc(IntPtr h, IntPtr l);

    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr l);
    [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr p, EnumProc cb, IntPtr l);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, IntPtr unused);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool BringWindowToTop(IntPtr h);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern IntPtr SetActiveWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern IntPtr SetFocus(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
    [DllImport("user32.dll")] public static extern bool AttachThreadInput(uint a, uint b, bool attach);
    [DllImport("user32.dll")] public static extern bool GetGUIThreadInfo(uint tid, ref GUITHREADINFO info);
    [DllImport("kernel32.dll")] public static extern uint GetCurrentThreadId();
    [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
    [DllImport("user32.dll")] public static extern uint SendInput(uint n, INPUT[] p, int cb);

    public static List<IntPtr> WindowsOfPid(uint pid)
    {
        var list = new List<IntPtr>();
        EnumWindows(delegate (IntPtr h, IntPtr l)
        {
            uint wpid; GetWindowThreadProcessId(h, out wpid);
            if (wpid == pid && IsWindowVisible(h)) list.Add(h);
            return true;
        }, IntPtr.Zero);
        return list;
    }

    public static List<IntPtr> ChildrenOf(IntPtr parent)
    {
        var list = new List<IntPtr>();
        EnumChildWindows(parent, delegate (IntPtr h, IntPtr l) { list.Add(h); return true; }, IntPtr.Zero);
        return list;
    }

    // the foreground lock workaround: ALT tap, then bring forward and activate
    public static bool HardFocus(IntPtr hwnd)
    {
        if (hwnd == IntPtr.Zero) return false;
        if (IsIconic(hwnd)) ShowWindow(hwnd, 9);
        uint pid, tpid;
        uint target = GetWindowThreadProcessId(hwnd, out pid);
        IntPtr fg = GetForegroundWindow();
        uint fgThread = fg == IntPtr.Zero ? 0 : GetWindowThreadProcessId(fg, out tpid);
        uint self = GetCurrentThreadId();
        bool aTarget = target != self && AttachThreadInput(self, target, true);
        bool aFg = fgThread != 0 && fgThread != self && fgThread != target && AttachThreadInput(self, fgThread, true);
        try
        {
            keybd_event(0x12, 0, 0, UIntPtr.Zero);
            keybd_event(0x12, 0, 2, UIntPtr.Zero);
            BringWindowToTop(hwnd);
            SetForegroundWindow(hwnd);
            SetActiveWindow(hwnd);
            SetFocus(hwnd);
            if (GetForegroundWindow() != hwnd)
            {
                ShowWindow(hwnd, 6);
                System.Threading.Thread.Sleep(150);
                ShowWindow(hwnd, 9);
                BringWindowToTop(hwnd);
                SetForegroundWindow(hwnd);
            }
            return GetForegroundWindow() == hwnd;
        }
        finally
        {
            if (aTarget) AttachThreadInput(self, target, false);
            if (aFg) AttachThreadInput(self, fgThread, false);
        }
    }

    // keyboard focus for a window of another thread: attach, SetFocus, detach
    public static bool FocusChild(IntPtr hwnd)
    {
        if (hwnd == IntPtr.Zero) return false;
        uint pid;
        uint target = GetWindowThreadProcessId(hwnd, out pid);
        uint self = GetCurrentThreadId();
        bool attached = target != self && AttachThreadInput(self, target, true);
        try { SetFocus(hwnd); }
        finally { if (attached) AttachThreadInput(self, target, false); }
        return HasKeyboardFocus(hwnd);
    }

    public static bool HasKeyboardFocus(IntPtr hwnd)
    {
        uint pid;
        uint tid = GetWindowThreadProcessId(hwnd, out pid);
        var gti = new GUITHREADINFO();
        gti.cbSize = Marshal.SizeOf(typeof(GUITHREADINFO));
        if (!GetGUIThreadInfo(tid, ref gti)) return false;
        return gti.hwndFocus == hwnd;
    }

    // key down / up with the virtual key and scan code (dwFlags 0), the form that works here
    public static void Key(ushort vk, ushort scan, bool up)
    {
        INPUT[] a = new INPUT[1];
        a[0].type = 1;
        a[0].u.ki.wVk = vk;
        a[0].u.ki.wScan = scan;
        a[0].u.ki.dwFlags = up ? 2u : 0u;
        SendInput(1, a, Marshal.SizeOf(typeof(INPUT)));
    }
}
'@
}

# keyboard key -> (vk, scan). Right stick: right = L, left = J, up = I, down = K (sdl2-config.ini)
$script:Stick = @{
    right = @{ vk = 0x4C; scan = 0x26 }
    left  = @{ vk = 0x4A; scan = 0x24 }
    up    = @{ vk = 0x49; scan = 0x17 }
    down  = @{ vk = 0x4B; scan = 0x25 }
}
$script:KeyX = @{ vk = 0x58; scan = 0x2D }   # keyboard X = console A

function Get-EdenWindow {
    $p = Get-Process -Name eden -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $p) { return [IntPtr]::Zero }
    $best = [IntPtr]::Zero; $bestArea = 0
    foreach ($h in [EdenWin2]::WindowsOfPid([uint32]$p.Id)) {
        $r = New-Object EdenWin2+RECT
        if (-not [EdenWin2]::GetWindowRect($h, [ref]$r)) { continue }
        $a = ($r.R - $r.L) * ($r.B - $r.T)
        if ($a -gt $bestArea) { $bestArea = $a; $best = $h }
    }
    return $best
}

function Get-EmulatorWindow {
    $top = Get-EdenWindow
    if ($top -eq [IntPtr]::Zero) { return [IntPtr]::Zero }
    $best = [IntPtr]::Zero; $bestArea = 0
    foreach ($c in [EdenWin2]::ChildrenOf($top)) {
        if (-not [EdenWin2]::IsWindowVisible($c)) { continue }
        $r = New-Object EdenWin2+RECT
        if (-not [EdenWin2]::GetWindowRect($c, [ref]$r)) { continue }
        $a = ($r.R - $r.L) * ($r.B - $r.T)
        if ($a -gt $bestArea) { $bestArea = $a; $best = $c }
    }
    return $best
}

# THE focus method: bring Eden forward, give the emulator window keyboard focus. No clicks.
function Focus-Eden {
    $top = Get-EdenWindow
    $emu = Get-EmulatorWindow
    if ($top -eq [IntPtr]::Zero -or $emu -eq [IntPtr]::Zero) { return $false }
    $null = [EdenWin2]::HardFocus($top)
    Start-Sleep -Milliseconds 150
    $null = [EdenWin2]::FocusChild($emu)
    Start-Sleep -Milliseconds 150
    return ([EdenWin2]::GetForegroundWindow() -eq $top)
}

function Hold([string]$Name, [string]$KeyLetter, [hashtable]$Key, [int]$Ms) {
    if (-not (Focus-Eden)) { Write-Host "!! '$Name' not sent: Eden is not in the foreground"; return $false }
    Write-Host ("holding {0} (right stick {1}) for {2} ms" -f $KeyLetter, $Name, $Ms)
    [EdenWin2]::Key($Key.vk, $Key.scan, $false)
    Start-Sleep -Milliseconds $Ms
    [EdenWin2]::Key($Key.vk, $Key.scan, $true)
    Write-Host ("released {0}" -f $KeyLetter)
    return $true
}

function Tap-X([string]$Name) {
    if (-not (Focus-Eden)) { Write-Host "!! '$Name' not sent: Eden is not in the foreground"; return $false }
    [EdenWin2]::Key($script:KeyX.vk, $script:KeyX.scan, $false)
    Start-Sleep -Milliseconds 170
    [EdenWin2]::Key($script:KeyX.vk, $script:KeyX.scan, $true)
    Write-Host "sent keyboard X ($Name)"
    return $true
}

function Stop-Eden {
    $p = Get-Process -Name eden -ErrorAction SilentlyContinue
    if (-not $p) { return }
    foreach ($proc in $p) { try { $proc.CloseMainWindow() | Out-Null } catch { } }
    $deadline = (Get-Date).AddSeconds(4)
    while ((Get-Date) -lt $deadline -and (Get-Process -Name eden -ErrorAction SilentlyContinue)) { Start-Sleep -Milliseconds 200 }
    if (Get-Process -Name eden -ErrorAction SilentlyContinue) {
        Get-Process -Name eden | Stop-Process -Force
        Start-Sleep -Seconds 1
    }
}

# settings.ini [dev]: the trace and pacing options (the host environment is not forwarded to the game)
function Set-GameSettings {
    $path = Join-Path $WorkDir 'settings.ini'
    if (-not (Test-Path $path)) { Write-Host "!! no $path"; return }
    $lines = @(Get-Content $path | Where-Object { $_ -notmatch '^WWHD_PORTABLE_LOAD=' })
    $want = @('WWHD_SAVE_DIR=save-lighthouse', "WWHD_MODS_TRACE=$(Split-Path -Leaf $TracePath)",
              'WWHD_LOG_FLIP_PACING=1', 'WWHD_LOG_VSYNC=1', 'WWHD_LOG_HITCH_MS=34', 'WWHD_INTERP=0')
    $out = @(); $placed = $false
    foreach ($l in $lines) {
        if ($l -match '^(WWHD_[A-Z_]+)=' -and ($want -match ('^' + [regex]::Escape($Matches[1]) + '='))) { continue }
        $out += $l
        if (-not $placed -and $l -match '^\[dev\]') { foreach ($w in $want) { $out += $w }; $placed = $true }
    }
    if (-not $placed) { $out += ''; $out += '[dev]'; foreach ($w in $want) { $out += $w } }
    Set-Content -Path $path -Value $out
}

function TraceHas([string]$pattern) {
    if (-not (Test-Path $TracePath)) { return $false }
    return [bool](Select-String -Path $TracePath -Pattern $pattern -Quiet)
}

function LogHas([string]$pattern) {
    if (-not $script:LogPath -or -not (Test-Path $script:LogPath)) { return $false }
    return [bool](Select-String -Path $script:LogPath -Pattern $pattern -Quiet)
}

# Does the stick actually turn the camera? True when the trace has a manual-camera step with a real
# yaw or pitch delta (a menu/load transition can trace "camera mode=manual" with a zero delta).
function Test-CameraMoves {
    if (-not (Test-Path $TracePath)) { return $false }
    $tail = @(Get-Content $TracePath -Tail 400)
    foreach ($l in $tail) {
        if ($l -match 'camera mode=manual .*dU=(-?\d+)' -and [math]::Abs([int]$Matches[1]) -gt 400) { return $true }
    }
    return $false
}

# ---------------------------------------------------------------- probe mode
# With -Probe, attach to an Eden already in gameplay and test whether a vertical/horizontal hold
# releases: the last manual-camera line is printed once a second after a 1 s hold.
function Last-CameraLine {
    if (-not (Test-Path $TracePath)) { return '(no trace)' }
    $l = Get-Content $TracePath -Tail 300 | Where-Object { $_ -match 'camera mode=manual' } | Select-Object -Last 1
    if (-not $l) { return '(no manual camera line)' }
    return $l
}

if ($Probe) {
    Write-Host 'probe: Eden must already be in gameplay'
    Write-Host ('  before: {0}' -f (Last-CameraLine))
    foreach ($p in @(@{ n = 'up'; k = 'I'; t = $script:Stick.up }, @{ n = 'down'; k = 'K'; t = $script:Stick.down },
                     @{ n = 'right'; k = 'L'; t = $script:Stick.right }, @{ n = 'left'; k = 'J'; t = $script:Stick.left })) {
        $null = Hold $p.n $p.k $p.t 1000
        for ($i = 1; $i -le 4; $i++) {
            Start-Sleep -Seconds 1
            Write-Host ('  {0} +{1}s: {2}' -f $p.n, $i, (Last-CameraLine))
        }
    }
    exit 0
}

# ---------------------------------------------------------------- run
Set-GameSettings
Stop-Eden
Start-Sleep -Seconds 1
Remove-Item $TracePath -ErrorAction SilentlyContinue
$logDir = Join-Path $WorkDir 'logs'
$preLogs = @(Get-ChildItem $logDir -Filter 'wwhd_*.log' | ForEach-Object { $_.Name })
Write-Host 'launching eden'
Start-Process -FilePath $EdenExe -ArgumentList @('-g', "`"$Nro`"") -WorkingDirectory $WorkDir | Out-Null

$deadline = (Get-Date).AddSeconds($WindowWaitSec)
$emu = [IntPtr]::Zero
while ((Get-Date) -lt $deadline -and $emu -eq [IntPtr]::Zero) {
    Start-Sleep -Milliseconds 500
    $emu = Get-EmulatorWindow
}
if ($emu -eq [IntPtr]::Zero) { Write-Host 'no emulator window appeared'; exit 1 }
Write-Host ("emulator window up; waiting {0} s" -f $LoadSec)
Start-Sleep -Seconds $LoadSec

$null = Tap-X 'title -> file select'
Start-Sleep -Seconds 5
$null = Tap-X 'Quest Log -> panel'
Start-Sleep -Seconds 3
$null = Tap-X 'Start'
Start-Sleep -Seconds 8

# Readiness is read from the trace, not from the log: dCamera_c::manualCamera only traces once the
# run is really in gameplay. A single line is not enough (menu/load transitions trace too), so a short
# right-stick hold is repeated until the trace shows a real camera movement.
$tries = 0
while (-not (Test-CameraMoves) -and $tries -lt 10) {
    $tries++
    Write-Host ("warm-up right hold {0}" -f $tries)
    $null = Hold 'right' 'L' $script:Stick.right 1200
    Start-Sleep -Seconds 2
}
if (-not (Test-CameraMoves)) { Write-Host '!! the stick does not move the camera yet: not in gameplay'; exit 1 }
Write-Host 'in gameplay'
Start-Sleep -Seconds $SettleSec

if (-not $NoCamera) {
    $null = Hold 'right' 'L' $script:Stick.right $HoldRightMs
    Start-Sleep -Milliseconds $BetweenMs
    $null = Hold 'left' 'J' $script:Stick.left $HoldLeftMs
    Start-Sleep -Milliseconds $BetweenMs
    $null = Hold 'up' 'I' $script:Stick.up $HoldUpMs
    Start-Sleep -Milliseconds $BetweenMs
    $null = Hold 'down' 'K' $script:Stick.down $HoldDownMs
    Start-Sleep -Milliseconds $BetweenMs
}
Write-Host 'sweep done (eden left running)'

# ---------------------------------------------------------------- report: camera trace
function Report-Camera {
    if (-not (Test-Path $TracePath)) { Write-Host 'no trace file'; return }
    $rows = New-Object System.Collections.Generic.List[object]
    foreach ($m in (Get-Content $TracePath)) {
        if ($m -match '^(\d+) camera mode=manual U=(-?\d+) dU=(-?\d+) V=(-?\d+)') {
            $rows.Add([pscustomobject]@{ Step = [long]$Matches[1]; dU = [int]$Matches[3]; V = [int]$Matches[4] })
        }
    }
    # the trace prints the absolute pitch V, so the pitch delta is the difference of consecutive rows
    # (an s16 angle: a wrap is not a move)
    for ($i = $rows.Count - 1; $i -ge 1; $i--) {
        $d = $rows[$i].V - $rows[$i - 1].V
        if ([math]::Abs($d) -gt 30000) { $d = 0 }
        $rows[$i] | Add-Member -NotePropertyName dV -NotePropertyValue $d -Force
    }
    if ($rows.Count) { $rows[0] | Add-Member -NotePropertyName dV -NotePropertyValue 0 -Force }
    Write-Host ("`ncamera trace: {0} logic steps with the manual camera" -f $rows.Count)
    if ($rows.Count -eq 0) { return }

    # full-speed stretches on each axis
    foreach ($axis in 'dU', 'dV') {
        $start = -1; $sign = 0; $runs = @()
        for ($i = 0; $i -lt $rows.Count; $i++) {
            $d = $rows[$i].$axis
            $big = [math]::Abs($d) -gt 400
            $sg = [math]::Sign($d)
            if ($big -and $start -lt 0) { $start = $i; $sign = $sg }
            elseif ($start -ge 0 -and (-not $big -or $sg -ne $sign)) {
                $runs += [pscustomobject]@{ I = $start; N = $i - $start; Sign = $sign }
                $start = -1
                if ($big) { $start = $i; $sign = $sg }
            }
        }
        if ($start -ge 0) { $runs += [pscustomobject]@{ I = $start; N = $rows.Count - $start; Sign = $sign } }
        Write-Host ("`n{0}: {1} stretch(es) with |delta| > 400" -f $axis, $runs.Count)
        foreach ($r in $runs) {
            $vals = @(); for ($k = $r.I; $k -lt $r.I + $r.N; $k++) { $vals += $rows[$k].$axis }
            $abs = @($vals | ForEach-Object { [math]::Abs($_) })
            $sorted = $abs | Sort-Object
            $plateau = @($abs | Where-Object { $_ -ge ($sorted[-1] * 0.9) })
            $pmean = 0.0; $pdev = 0.0; $pmin = 0; $pmax = 0
            if ($plateau.Count -gt 0) {
                $pmean = ($plateau | Measure-Object -Average).Average
                $pmax = ($plateau | Measure-Object -Maximum).Maximum
                $pmin = ($plateau | Measure-Object -Minimum).Minimum
                $pdev = [math]::Sqrt((($plateau | ForEach-Object { ($_ - $pmean) * ($_ - $pmean) } | Measure-Object -Sum).Sum) / $plateau.Count)
            }
            $ripple = 0.0
            if ($pmean -gt 0) { $ripple = ($pdev / $pmean) * 100 }
            # step continuity inside the stretch
            $gaps = 0
            for ($k = $r.I + 1; $k -lt $r.I + $r.N; $k++) { if ($rows[$k].Step -ne $rows[$k - 1].Step + 1) { $gaps++ } }
            # ramp: first 14 values of the stretch
            $ramp = @(); for ($k = $r.I; $k -lt [math]::Min($r.I + 14, $r.I + $r.N); $k++) { $ramp += $rows[$k].$axis }
            Write-Host ("  from step {0,7}: {1,4} steps ({2:N2} s), sign {3}" -f $rows[$r.I].Step, $r.N, ($r.N / 30.0), $r.Sign)
            Write-Host ("    plateau n={0} min={1} max={2} mean={3:N1} sd={4:N2} ripple={5:N2}%" -f `
                    $plateau.Count, $pmin, $pmax, $pmean, $pdev, $ripple)
            Write-Host ("    ramp    {0}" -f ($ramp -join ' '))
            Write-Host ("    step gaps inside the stretch: {0}" -f $gaps)
        }
    }
    # any zero-delta hole between two full-speed steps of the same sign (a dropped camera update)
    $holes = 0
    for ($i = 1; $i -lt $rows.Count - 1; $i++) {
        if ($rows[$i].dU -eq 0 -and [math]::Abs($rows[$i - 1].dU) -gt 400 -and [math]::Abs($rows[$i + 1].dU) -gt 400 -and
            [math]::Sign($rows[$i - 1].dU) -eq [math]::Sign($rows[$i + 1].dU) -and
            $rows[$i].Step -eq $rows[$i - 1].Step + 1 -and $rows[$i + 1].Step -eq $rows[$i].Step + 1) { $holes++ }
    }
    Write-Host ("`nzero-delta holes inside a dU hold: {0}" -f $holes)

    # release: the first 8 steps after the longest full-speed stretch (a clean ease-out falls
    # monotonically to 0; an overshoot or a jump is a defect)
    $longest = $null
    $start = -1; $sign = 0
    for ($i = 0; $i -lt $rows.Count; $i++) {
        $d = $rows[$i].dU
        $big = [math]::Abs($d) -gt 400
        $sg = [math]::Sign($d)
        if ($big -and $start -lt 0) { $start = $i; $sign = $sg }
        elseif ($start -ge 0 -and (-not $big -or $sg -ne $sign)) {
            if (-not $longest -or ($i - $start) -gt $longest.N) { $longest = [pscustomobject]@{ I = $start; N = $i - $start } }
            $start = -1
            if ($big) { $start = $i; $sign = $sg }
        }
    }
    if ($longest) {
        $at = $longest.I + $longest.N
        $tail = @(); for ($k = $at; $k -lt [math]::Min($at + 8, $rows.Count); $k++) { $tail += $rows[$k].dU }
        Write-Host ("release after the longest stretch (steps {0}..): {1}" -f $rows[$at].Step, ($tail -join ' '))
    }
}

# ---------------------------------------------------------------- report: pacing
function Report-Pacing {
    $logDir = Join-Path $WorkDir 'logs'
    $log = Get-ChildItem $logDir -Filter 'wwhd_*.log' | Where-Object { $_.Length -gt 0 } |
           Sort-Object CreationTime -Descending | Select-Object -First 1
    if (-not $log) { Write-Host 'no session log'; return }
    Write-Host ("`nsession log: {0}" -f $log.Name)
    $flips = @(Select-String -Path $log.FullName -Pattern '^\[gx2 flips\]' | ForEach-Object { $_.Line })
    if (-not $flips.Count) { Write-Host 'no [gx2 flips] lines (WWHD_LOG_FLIP_PACING off?)'; return }
    Write-Host ("{0} flip windows:" -f $flips.Count)
    foreach ($f in $flips) { Write-Host "  $f" }
    $bad = @($flips | Where-Object { $_ -match '>34 ms (\d+) of' -and [int]$Matches[1] -gt 0 })
    Write-Host ("windows with a frame over 34 ms: {0} of {1}" -f $bad.Count, $flips.Count)
    $last = $flips[-1]
    if ($last -match 'p50 ([\d.]+) p95 ([\d.]+) p99 ([\d.]+) max ([\d.]+)') {
        Write-Host ("last window: p50 {0} p95 {1} p99 {2} max {3} ms" -f $Matches[1], $Matches[2], $Matches[3], $Matches[4])
    }
}

Report-Camera
Report-Pacing
