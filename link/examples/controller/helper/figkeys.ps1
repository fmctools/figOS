# figkeys for Windows: the Controller host's hands on Windows (link/examples/controller), the same line protocol as
# helper/figkeys.swift on macOS. One command a line on stdin, one line back ("ok ..." or "err ..."):
#   trusted [prompt]   always "ok yes": Windows asks no permission to post keys to the desktop the host runs on
#   locked             the screen is locked (yes / no): the lock screen (LogonUI) is up
#   front              the app in front: its id (the program's file name, lower case: msedge, spotify) and its name
#   media KEY          a media key: playpause next previous volup voldown mute
#   keys SPEC          a keystroke to the app in front: ctrl+shift+s, win+l, alt+left, space, f5 ... (cmd is ctrl)
#   volume [V]         the default output's volume, 0...1; with V: set it
#   brightness [V]     the built-in display's brightness, 0...1 (WMI; none on most desktops); with V: set it
# Run by controller.ts: powershell -NoProfile -ExecutionPolicy Bypass -File figkeys.ps1
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.InteropServices;

public static class FigKeys {
    [StructLayout(LayoutKind.Sequential)] struct KEYBDINPUT { public ushort wVk; public ushort wScan; public uint dwFlags; public uint time; public IntPtr dwExtraInfo; }
    [StructLayout(LayoutKind.Sequential)] struct MOUSEINPUT { public int dx; public int dy; public uint mouseData; public uint dwFlags; public uint time; public IntPtr dwExtraInfo; }
    [StructLayout(LayoutKind.Explicit)] struct INPUTUNION { [FieldOffset(0)] public MOUSEINPUT mi; [FieldOffset(0)] public KEYBDINPUT ki; }
    [StructLayout(LayoutKind.Sequential)] struct INPUT { public uint type; public INPUTUNION u; }
    [DllImport("user32.dll", SetLastError = true)] static extern uint SendInput(uint n, INPUT[] inputs, int size);
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);

    const uint KEYEVENTF_EXTENDEDKEY = 1, KEYEVENTF_KEYUP = 2;
    static readonly Dictionary<string, ushort> Mods = new Dictionary<string, ushort> {
        {"ctrl", 0x11}, {"control", 0x11}, {"cmd", 0x11}, {"command", 0x11}, {"shift", 0x10}, {"alt", 0x12}, {"option", 0x12},
        {"opt", 0x12}, {"win", 0x5B}, {"windows", 0x5B}, {"super", 0x5B}, {"meta", 0x5B} };
    static readonly Dictionary<string, ushort> Named = new Dictionary<string, ushort> {
        {"return", 0x0D}, {"enter", 0x0D}, {"tab", 0x09}, {"space", 0x20}, {"escape", 0x1B}, {"esc", 0x1B}, {"delete", 0x08},
        {"backspace", 0x08}, {"forwarddelete", 0x2E}, {"del", 0x2E}, {"insert", 0x2D}, {"home", 0x24}, {"end", 0x23},
        {"pageup", 0x21}, {"pagedown", 0x22}, {"left", 0x25}, {"up", 0x26}, {"right", 0x27}, {"down", 0x28},
        {"printscreen", 0x2C}, {";", 0xBA}, {"=", 0xBB}, {",", 0xBC}, {"-", 0xBD}, {".", 0xBE}, {"/", 0xBF}, {"`", 0xC0},
        {"[", 0xDB}, {"\\", 0xDC}, {"]", 0xDD}, {"'", 0xDE} };
    static readonly HashSet<ushort> Extended = new HashSet<ushort> { 0x2D, 0x2E, 0x24, 0x23, 0x21, 0x22, 0x25, 0x26, 0x27, 0x28, 0x5B, 0x2C,
        0xAD, 0xAE, 0xAF, 0xB0, 0xB1, 0xB3 };
    static readonly Dictionary<string, ushort> Media = new Dictionary<string, ushort> {
        {"playpause", 0xB3}, {"next", 0xB0}, {"previous", 0xB1}, {"volup", 0xAF}, {"voldown", 0xAE}, {"mute", 0xAD} };

    static INPUT Key(ushort vk, bool up) {
        INPUT i = new INPUT(); i.type = 1;
        i.u.ki.wVk = vk;
        i.u.ki.dwFlags = (up ? KEYEVENTF_KEYUP : 0) | (Extended.Contains(vk) ? KEYEVENTF_EXTENDEDKEY : 0);
        return i;
    }
    static string Send(List<INPUT> l) {
        uint n = SendInput((uint)l.Count, l.ToArray(), Marshal.SizeOf(typeof(INPUT)));
        return n == l.Count ? null : "the keystroke was blocked (an elevated window in front?)";
    }

    public static string Keys(string spec) {
        List<ushort> mods = new List<ushort>(); ushort key = 0;
        foreach (string raw in spec.ToLowerInvariant().Split('+')) {
            string p = raw.Trim(); ushort v;
            if (p.Length == 0) continue;
            if (Mods.TryGetValue(p, out v)) { if (!mods.Contains(v)) mods.Add(v); }
            else if (Named.TryGetValue(p, out v)) key = v;
            else if (p.Length == 1 && ((p[0] >= 'a' && p[0] <= 'z') || (p[0] >= '0' && p[0] <= '9'))) key = (ushort)char.ToUpperInvariant(p[0]);
            else if (p.Length >= 2 && p[0] == 'f') { int f; if (int.TryParse(p.Substring(1), out f) && f >= 1 && f <= 24) key = (ushort)(0x6F + f); else return "unknown key " + p; }
            else return "unknown key " + p;
        }
        if (key == 0) return "no key in " + spec;
        List<INPUT> l = new List<INPUT>();
        foreach (ushort m in mods) l.Add(Key(m, false));
        l.Add(Key(key, false)); l.Add(Key(key, true));
        for (int i = mods.Count - 1; i >= 0; i--) l.Add(Key(mods[i], true));
        return Send(l);
    }

    public static string MediaKey(string name) {
        ushort v;
        if (!Media.TryGetValue(name, out v)) return "unknown media key " + name;
        return Send(new List<INPUT> { Key(v, false), Key(v, true) });
    }

    public static bool Locked() { return Process.GetProcessesByName("LogonUI").Length > 0; }

    public static string Front() {
        IntPtr w = GetForegroundWindow();
        if (w == IntPtr.Zero) return " ";
        uint pid; GetWindowThreadProcessId(w, out pid);
        try {
            Process p = Process.GetProcessById((int)pid);
            string id = p.ProcessName.ToLowerInvariant(), name = p.ProcessName;
            try { string d = p.MainModule.FileVersionInfo.FileDescription; if (!string.IsNullOrEmpty(d)) name = d; } catch { }
            return id + " " + name;
        } catch { return " "; }
    }

    // the default output's volume: Core Audio's IAudioEndpointVolume. The interfaces are declared slot for slot as
    // mmdeviceapi.h and endpointvolume.h have them, every method [PreserveSig] (its int is the HRESULT, not turned into
    // an exception and an extra out parameter); the volume setters take the event context as a GUID pointer (ref Guid).
    [ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] class MMDeviceEnumerator { }
    [StructLayout(LayoutKind.Sequential)] public struct PROPERTYKEY { public Guid fmtid; public int pid; }
    [ComImport, Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IMMDeviceEnumerator {
        [PreserveSig] int EnumAudioEndpoints(int dataFlow, int stateMask, out IntPtr devices);
        [PreserveSig] int GetDefaultAudioEndpoint(int dataFlow, int role, out IMMDevice dev);
        [PreserveSig] int GetDevice([MarshalAs(UnmanagedType.LPWStr)] string id, out IMMDevice dev);
        [PreserveSig] int RegisterEndpointNotificationCallback(IMMNotificationClient client);
        [PreserveSig] int UnregisterEndpointNotificationCallback(IMMNotificationClient client);
    }
    [ComImport, Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IMMDevice {
        [PreserveSig] int Activate(ref Guid iid, int clsCtx, IntPtr activationParams, [MarshalAs(UnmanagedType.IUnknown)] out object o);
    }
    [ComImport, Guid("5CDF2C82-841E-4546-9722-0CF74078229A"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IAudioEndpointVolume {
        [PreserveSig] int RegisterControlChangeNotify(IntPtr callback);
        [PreserveSig] int UnregisterControlChangeNotify(IntPtr callback);
        [PreserveSig] int GetChannelCount(out int n);
        [PreserveSig] int SetMasterVolumeLevel(float db, ref Guid ctx);
        [PreserveSig] int SetMasterVolumeLevelScalar(float v, ref Guid ctx);
        [PreserveSig] int GetMasterVolumeLevel(out float db);
        [PreserveSig] int GetMasterVolumeLevelScalar(out float v);
    }
    [ComImport, Guid("7991EEC9-7E89-4D85-8390-6C703CEC60C0"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    public interface IMMNotificationClient {
        [PreserveSig] int OnDeviceStateChanged([MarshalAs(UnmanagedType.LPWStr)] string id, int state);
        [PreserveSig] int OnDeviceAdded([MarshalAs(UnmanagedType.LPWStr)] string id);
        [PreserveSig] int OnDeviceRemoved([MarshalAs(UnmanagedType.LPWStr)] string id);
        [PreserveSig] int OnDefaultDeviceChanged(int dataFlow, int role, [MarshalAs(UnmanagedType.LPWStr)] string id);
        [PreserveSig] int OnPropertyValueChanged([MarshalAs(UnmanagedType.LPWStr)] string id, PROPERTYKEY key);
    }
    // The default output changing (headphones plugged in, another output picked) or a device going away: a new
    // generation, and both endpoints below (the reader's and the worker's) are made again before their next use.
    static int generation;
    public class DeviceWatch : IMMNotificationClient {
        public int OnDeviceStateChanged(string id, int state) { System.Threading.Interlocked.Increment(ref generation); return 0; }
        public int OnDeviceAdded(string id) { return 0; }
        public int OnDeviceRemoved(string id) { System.Threading.Interlocked.Increment(ref generation); return 0; }
        public int OnDefaultDeviceChanged(int dataFlow, int role, string id) {
            if (dataFlow == 0) System.Threading.Interlocked.Increment(ref generation);   // eRender
            return 0;
        }
        public int OnPropertyValueChanged(string id, PROPERTYKEY key) { return 0; }
    }
    static IMMDeviceEnumerator watchEnum;                 // (kept alive: the registration lasts as long as they do)
    static DeviceWatch watch;
    static readonly object watchGate = new object();
    static void WatchDevices() {
        lock (watchGate) {
            if (watch != null) return;
            IMMDeviceEnumerator e = (IMMDeviceEnumerator)new MMDeviceEnumerator();
            DeviceWatch w = new DeviceWatch();
            Marshal.ThrowExceptionForHR(e.RegisterEndpointNotificationCallback(w));
            watchEnum = e; watch = w;
        }
    }
    static int Generation() { return System.Threading.Interlocked.CompareExchange(ref generation, 0, 0); }
    static IAudioEndpointVolume DefaultEndpoint() {
        WatchDevices();
        IMMDeviceEnumerator e = (IMMDeviceEnumerator)new MMDeviceEnumerator();
        IMMDevice d; Marshal.ThrowExceptionForHR(e.GetDefaultAudioEndpoint(0, 1, out d));   // eRender, eMultimedia
        Guid iid = typeof(IAudioEndpointVolume).GUID; object o;
        Marshal.ThrowExceptionForHR(d.Activate(ref iid, 23, IntPtr.Zero, out o));         // CLSCTX_ALL
        return (IAudioEndpointVolume)o;
    }
    // kept between calls: making the enumerator and activating the endpoint each time cost up to ~0.7 s, which a slider
    // dragged from the device felt as lag; made again when the default output changes (DeviceWatch) or a call fails
    static IAudioEndpointVolume endpoint;
    static int endpointGen;
    static IAudioEndpointVolume Endpoint() {
        int g = Generation();
        if (endpoint != null && endpointGen == g) return endpoint;
        endpoint = DefaultEndpoint(); endpointGen = g;
        return endpoint;
    }
    public static float GetVolume() {
        float v;
        int hr = Endpoint().GetMasterVolumeLevelScalar(out v);
        if (hr != 0) { endpoint = null; Marshal.ThrowExceptionForHR(Endpoint().GetMasterVolumeLevelScalar(out v)); }
        return v;
    }
    // Setting it: Windows' call now and then blocks for ~0.7 s, and a slider dragged on the device would stall behind it.
    // So a worker thread (its own endpoint, its own COM apartment) applies the newest value asked for, skipping any it
    // didn't get to, and SetVolume returns at once: the host answers the device without waiting for the audio stack.
    static readonly object gate = new object();
    static float wanted = -1f, applied = -1f;
    static System.Threading.Thread worker;
    public static void SetVolume(float v) {
        v = Math.Max(0f, Math.Min(1f, v));
        lock (gate) {
            wanted = v;
            if (worker == null) {
                worker = new System.Threading.Thread(Apply);
                worker.IsBackground = true;
                worker.SetApartmentState(System.Threading.ApartmentState.MTA);
                worker.Start();
            }
            System.Threading.Monitor.Pulse(gate);
        }
    }
    static void Apply() {
        IAudioEndpointVolume ep = null;
        int epGen = 0;
        while (true) {
            float v;
            lock (gate) { while (wanted < 0) System.Threading.Monitor.Wait(gate); v = wanted; wanted = -1f; }
            try {
                int g = Generation();
                if (ep == null || epGen != g) { ep = DefaultEndpoint(); epGen = g; }
                Guid ctx = Guid.Empty;
                if (ep.SetMasterVolumeLevelScalar(v, ref ctx) != 0) ep = null; else applied = v;
            } catch { ep = null; }
        }
    }
    /// The level last asked for while it's still being applied, else Windows' own.
    public static float CurrentVolume() { lock (gate) { if (wanted >= 0) return wanted; } return GetVolume(); }
}
'@

function Reply([string]$s) { [Console]::Out.WriteLine($s); [Console]::Out.Flush() }
$inv = [Globalization.CultureInfo]::InvariantCulture
# brightness: one WMI session and the methods object, kept (a new query each time cost 70-220 ms)
$script:cim = $null; $script:bm = $null
function Brightness-Session {
    if (-not $script:cim) { $script:cim = New-CimSession }
    $script:cim
}
function Brightness-Methods {
    if (-not $script:bm) {
        $script:bm = Get-CimInstance -CimSession (Brightness-Session) -Namespace root/wmi -ClassName WmiMonitorBrightnessMethods -ErrorAction SilentlyContinue | Select-Object -First 1
    }
    $script:bm
}

while ($null -ne ($line = [Console]::In.ReadLine())) {
    $words = $line.Trim() -split ' ', 2
    $cmd = $words[0]; $arg = if ($words.Count -gt 1) { $words[1] } else { '' }
    try {
        switch ($cmd) {
            'trusted' { Reply 'ok yes' }
            'locked' { Reply ($(if ([FigKeys]::Locked()) { 'ok yes' } else { 'ok no' })) }
            'front' { Reply ('ok ' + [FigKeys]::Front()) }
            'media' { $e = [FigKeys]::MediaKey($arg); Reply ($(if ($e) { "err $e" } else { 'ok' })) }
            'keys' { $e = [FigKeys]::Keys($arg); Reply ($(if ($e) { "err $e" } else { 'ok' })) }
            'volume' {
                if ($arg) { [FigKeys]::SetVolume([float]::Parse($arg, $inv)); Reply 'ok' }
                else { Reply ('ok ' + [FigKeys]::CurrentVolume().ToString('0.000', $inv)) }
            }
            'brightness' {
                $m = Brightness-Methods
                if (-not $m) { Reply 'err no built-in display brightness here'; break }
                if ($arg) {
                    $pct = [int][Math]::Round([double]::Parse($arg, $inv) * 100)
                    try { Invoke-CimMethod -InputObject $m -MethodName WmiSetBrightness -Arguments @{ Timeout = 0; Brightness = [byte]$pct } | Out-Null }
                    catch { $script:bm = $null; $script:cim = $null; throw }        # (made again on the next call)
                    Reply 'ok'
                } else {
                    $b = Get-CimInstance -CimSession (Brightness-Session) -Namespace root/wmi -ClassName WmiMonitorBrightness | Select-Object -First 1
                    Reply ('ok ' + ($b.CurrentBrightness / 100).ToString('0.000', $inv))
                }
            }
            '' { }
            default { Reply "err unknown command $cmd" }
        }
    } catch { Reply ("err " + ($_.Exception.Message -replace "`r?`n", ' ')) }
}
