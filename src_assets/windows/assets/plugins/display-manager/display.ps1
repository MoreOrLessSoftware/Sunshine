# Shared helpers for arranging the physical displays. Dot-source this file.
#
# Displays are turned on and off, and made primary, with the Windows display configuration functions
# (QueryDisplayConfig and SetDisplayConfig). Resolutions and refresh rates are listed and set with
# EnumDisplaySettingsEx and ChangeDisplaySettingsEx, which name refresh rates in whole hertz: 59 is 59.94 Hz, and 100 can
# be 99.98 Hz. Get-DisplayRates finds the exact rates behind those names. The display layout from before the stream is saved in the data folder,
# so the undo script can put it back.

$displaySource = @'
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class DisplayManager {
    const uint AllPaths = 1;
    const uint OnlyActivePaths = 2;
    const int ErrorInsufficientBuffer = 122;
    const int PathSize = 72;
    const int ModeSize = 64;
    const uint PathActive = 1;
    const uint ModeIdxInvalid = 0xFFFFFFFF;
    const uint ModeInfoSource = 1;
    const int GetSourceName = 1;
    const int GetTargetName = 2;
    const uint SdcTopologySupplied = 0x10;
    const uint SdcUseDatabaseCurrent = 0xF;
    const uint SdcUseSuppliedDisplayConfig = 0x20;
    const uint SdcApply = 0x80;
    const uint SdcSaveToDatabase = 0x200;
    const uint SdcAllowChanges = 0x400;
    const uint SdcAllowPathOrderChanges = 0x2000;
    const uint CdsUpdateRegistry = 0x1;
    const uint CdsNoReset = 0x10000000;
    const int EnumCurrentSettings = -1;
    const uint DmPosition = 0x20;
    const uint DmPelsWidth = 0x80000;
    const uint DmPelsHeight = 0x100000;
    const uint DmDisplayFrequency = 0x400000;

    [StructLayout(LayoutKind.Sequential)]
    struct Luid {
        public uint Low;
        public int High;
    }

    [StructLayout(LayoutKind.Sequential)]
    struct Header {
        public int Type;
        public int Size;
        public Luid Adapter;
        public uint Id;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct TargetName {
        public Header Header;
        public uint Flags;
        public int OutputTechnology;
        public ushort ManufactureId;
        public ushort ProductCodeId;
        public uint ConnectorInstance;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)] public string FriendlyName;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DevicePath;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct SourceName {
        public Header Header;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string GdiName;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct DevMode {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string DeviceName;
        public ushort SpecVersion;
        public ushort DriverVersion;
        public ushort Size;
        public ushort DriverExtra;
        public uint Fields;
        public int PositionX;
        public int PositionY;
        public uint DisplayOrientation;
        public uint DisplayFixedOutput;
        public short Color;
        public short Duplex;
        public short YResolution;
        public short TTOption;
        public short Collate;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string FormName;
        public ushort LogPixels;
        public uint BitsPerPel;
        public uint PelsWidth;
        public uint PelsHeight;
        public uint DisplayFlags;
        public uint DisplayFrequency;
        public uint IcmMethod;
        public uint IcmIntent;
        public uint MediaType;
        public uint DitherType;
        public uint Reserved1;
        public uint Reserved2;
        public uint PanningWidth;
        public uint PanningHeight;
    }

    [DllImport("user32.dll")]
    static extern int GetDisplayConfigBufferSizes(uint flags, out uint paths, out uint modes);

    [DllImport("user32.dll")]
    static extern int QueryDisplayConfig(uint flags, ref uint pathCount, [Out] byte[] paths, ref uint modeCount, [Out] byte[] modes, IntPtr topology);

    [DllImport("user32.dll")]
    static extern int SetDisplayConfig(uint pathCount, byte[] paths, uint modeCount, byte[] modes, uint flags);

    [DllImport("user32.dll", EntryPoint = "DisplayConfigGetDeviceInfo")]
    static extern int GetInfo(ref TargetName info);

    [DllImport("user32.dll", EntryPoint = "DisplayConfigGetDeviceInfo")]
    static extern int GetInfo(ref SourceName info);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern bool EnumDisplaySettingsEx(string device, int mode, ref DevMode devMode, uint flags);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern int ChangeDisplaySettingsEx(string device, ref DevMode devMode, IntPtr window, uint flags, IntPtr parameter);

    // Applies the changes earlier calls stored with CdsNoReset.
    [DllImport("user32.dll", CharSet = CharSet.Unicode, EntryPoint = "ChangeDisplaySettingsExW")]
    static extern int ApplyDisplaySettings(string device, IntPtr devMode, IntPtr window, uint flags, IntPtr parameter);

    // A display layout as Windows reports it: the paths from sources to displays, and their modes.
    public class Config {
        public byte[] Paths;
        public uint PathCount;
        public byte[] Modes;
        public uint ModeCount;
    }

    // A connected display. The adapter and target ID identify it until the next restart; the device path identifies
    // it across restarts.
    public class Target {
        public uint AdapterLow;
        public int AdapterHigh;
        public uint TargetId;
        public string FriendlyName;
        public string DevicePath;
        public int OutputTechnology;
        public bool Active;
        public bool Primary;
        public uint SourceId;
        public int X;
        public int Y;

        public bool Is(Target other) {
            return AdapterLow == other.AdapterLow && AdapterHigh == other.AdapterHigh && TargetId == other.TargetId;
        }
    }

    // A resolution and refresh rate the display supports.
    public class Mode {
        public uint Width;
        public uint Height;
        public uint Frequency;
    }

    static void Check(int result, string what) {
        if (result != 0) {
            throw new Exception(string.Format("{0} failed: {1} ({2})", what, new Win32Exception(result).Message, result));
        }
    }

    static uint U32(byte[] data, int offset) {
        return BitConverter.ToUInt32(data, offset);
    }

    static int I32(byte[] data, int offset) {
        return BitConverter.ToInt32(data, offset);
    }

    static void Put(byte[] data, int offset, uint value) {
        BitConverter.GetBytes(value).CopyTo(data, offset);
    }

    static void Put(byte[] data, int offset, int value) {
        BitConverter.GetBytes(value).CopyTo(data, offset);
    }

    static Header MakeHeader<T>(int type, uint adapterLow, int adapterHigh, uint id) {
        Header header = new Header();
        header.Type = type;
        header.Size = Marshal.SizeOf(typeof(T));
        header.Adapter.Low = adapterLow;
        header.Adapter.High = adapterHigh;
        header.Id = id;
        return header;
    }

    static Config Query(uint flags) {
        while (true) {
            uint pathCount;
            uint modeCount;
            Check(GetDisplayConfigBufferSizes(flags, out pathCount, out modeCount), "GetDisplayConfigBufferSizes");
            Config config = new Config();
            config.Paths = new byte[pathCount * PathSize];
            config.Modes = new byte[modeCount * ModeSize];
            int result = QueryDisplayConfig(flags, ref pathCount, config.Paths, ref modeCount, config.Modes, IntPtr.Zero);
            if (result == ErrorInsufficientBuffer) {
                continue;  // The display layout changed between the two calls.
            }
            Check(result, "QueryDisplayConfig");
            config.PathCount = pathCount;
            config.ModeCount = modeCount;
            return config;
        }
    }

    // Returns the layout of the active displays, to put back later with Restore.
    public static Config GetActiveConfig() {
        return Query(OnlyActivePaths);
    }

    // Puts back a layout from GetActiveConfig, and saves it as the layout Windows uses for these displays.
    // Falls back to the layout Windows last saved if the displays changed since.
    public static void Restore(Config config) {
        int result = SetDisplayConfig(config.PathCount, config.Paths, config.ModeCount, config.Modes, SdcApply | SdcUseSuppliedDisplayConfig | SdcAllowChanges | SdcSaveToDatabase);
        if (result != 0) {
            Check(SetDisplayConfig(0, null, 0, null, SdcApply | SdcUseDatabaseCurrent), "SetDisplayConfig");
            throw new Exception(string.Format("Couldn't put back the saved display layout ({0}), so Windows' own layout was used", new Win32Exception(result).Message));
        }
    }

    static Target ReadTarget(Config config, uint index) {
        int path = (int)index * PathSize;
        Target target = new Target();
        target.AdapterLow = U32(config.Paths, path + 20);
        target.AdapterHigh = I32(config.Paths, path + 24);
        target.TargetId = U32(config.Paths, path + 28);
        target.OutputTechnology = I32(config.Paths, path + 36);
        target.Active = (U32(config.Paths, path + 68) & PathActive) != 0;
        if (target.Active) {
            target.SourceId = U32(config.Paths, path + 8);
            uint modeIdx = U32(config.Paths, path + 12);
            if (modeIdx < config.ModeCount && U32(config.Modes, (int)modeIdx * ModeSize) == ModeInfoSource) {
                target.X = I32(config.Modes, (int)modeIdx * ModeSize + 28);
                target.Y = I32(config.Modes, (int)modeIdx * ModeSize + 32);
                target.Primary = target.X == 0 && target.Y == 0;
            }
        }
        TargetName name = new TargetName();
        name.Header = MakeHeader<TargetName>(GetTargetName, target.AdapterLow, target.AdapterHigh, target.TargetId);
        if (GetInfo(ref name) == 0) {
            target.FriendlyName = name.FriendlyName;
            target.DevicePath = name.DevicePath;
        }
        return target;
    }

    // Returns every connected display, whether it is on or off.
    public static List<Target> GetTargets() {
        Config config = Query(AllPaths);
        List<Target> targets = new List<Target>();
        for (uint i = 0; i < config.PathCount; i++) {
            bool available = U32(config.Paths, (int)i * PathSize + 60) != 0;
            bool active = (U32(config.Paths, (int)i * PathSize + 68) & PathActive) != 0;
            if (!available && !active) {
                continue;
            }
            Target target = ReadTarget(config, i);
            int known = targets.FindIndex(t => t.Is(target));
            if (known < 0) {
                targets.Add(target);
            }
            else if (target.Active && !targets[known].Active) {
                targets[known] = target;  // Each display is listed once for each source that could show it.
            }
        }
        return targets;
    }

    // Turns on exactly these displays, keeping each one that is already on on its source.
    public static void SetActiveTargets(List<Target> wanted) {
        Config config = Query(AllPaths);
        List<int> chosen = new List<int>();
        foreach (Target want in wanted) {
            int pick = -1;
            for (uint i = 0; i < config.PathCount && pick < 0; i++) {
                Target path = ReadTarget(config, i);
                if (path.Is(want) && path.Active) {
                    pick = (int)i;
                }
            }
            for (uint i = 0; i < config.PathCount && pick < 0; i++) {
                int offset = (int)i * PathSize;
                Target path = ReadTarget(config, i);
                if (!path.Is(want) || U32(config.Paths, offset + 60) == 0) {
                    continue;
                }
                // A source can only show one picture, so use one no other chosen display on this adapter uses.
                uint source = U32(config.Paths, offset + 8);
                bool used = chosen.Exists(c => U32(config.Paths, c * PathSize + 8) == source && U32(config.Paths, c * PathSize) == U32(config.Paths, offset) && I32(config.Paths, c * PathSize + 4) == I32(config.Paths, offset + 4));
                if (!used) {
                    pick = (int)i;
                }
            }
            if (pick < 0) {
                throw new Exception("No free output to turn on " + want.FriendlyName);
            }
            chosen.Add(pick);
        }

        byte[] paths = new byte[chosen.Count * PathSize];
        for (int i = 0; i < chosen.Count; i++) {
            Array.Copy(config.Paths, chosen[i] * PathSize, paths, i * PathSize, PathSize);
            Put(paths, i * PathSize + 12, ModeIdxInvalid);
            Put(paths, i * PathSize + 32, ModeIdxInvalid);
            Put(paths, i * PathSize + 68, PathActive);
        }
        Check(SetDisplayConfig((uint)chosen.Count, paths, 0, null, SdcApply | SdcTopologySupplied | SdcAllowPathOrderChanges), "SetDisplayConfig");
    }

    // Makes a display that is on the primary display, by moving the desktop so that it starts at (0,0).
    // Returns false when it already is.
    public static bool MakePrimary(Target target) {
        Config config = Query(OnlyActivePaths);
        int dx = 0;
        int dy = 0;
        bool found = false;
        for (uint i = 0; i < config.PathCount; i++) {
            Target path = ReadTarget(config, i);
            if (path.Is(target) && path.Active) {
                dx = path.X;
                dy = path.Y;
                found = true;
            }
        }
        if (!found) {
            throw new Exception(target.FriendlyName + " is not on");
        }
        if (dx == 0 && dy == 0) {
            return false;
        }
        for (uint i = 0; i < config.ModeCount; i++) {
            int mode = (int)i * ModeSize;
            if (U32(config.Modes, mode) == ModeInfoSource) {
                Put(config.Modes, mode + 28, I32(config.Modes, mode + 28) - dx);
                Put(config.Modes, mode + 32, I32(config.Modes, mode + 32) - dy);
            }
        }
        Check(SetDisplayConfig(config.PathCount, config.Paths, config.ModeCount, config.Modes, SdcApply | SdcUseSuppliedDisplayConfig | SdcAllowChanges), "SetDisplayConfig");
        return true;
    }

    // Turns off every display that is on but not wanted, and saves the layout so Windows uses it the next time the same
    // displays are connected. Returns false when only wanted displays are on.
    //
    // It applies the current layout without the unwanted displays, so unlike SetActiveTargets it doesn't need Windows
    // to have a saved layout for the displays that stay on. The displays left on are placed side by side from the
    // primary display, so no gap is left where a display was. When Windows refuses that layout, each unwanted display
    // is detached with ChangeDisplaySettingsEx instead, which lets Windows arrange the rest.
    public static bool KeepOnly(List<Target> wanted) {
        Config config = Query(OnlyActivePaths);
        List<int> keep = new List<int>();
        List<Target> unwanted = new List<Target>();
        for (uint i = 0; i < config.PathCount; i++) {
            Target path = ReadTarget(config, i);
            if (wanted.Exists(w => w.Is(path))) {
                keep.Add((int)i);
            }
            else {
                unwanted.Add(path);
            }
        }
        if (unwanted.Count == 0) {
            return false;
        }
        if (keep.Count == 0) {
            throw new Exception("No wanted display is on");
        }

        // Copy the kept paths and the source and target modes they use, numbering the modes again
        List<int> modes = new List<int>();
        List<int> sourceModes = new List<int>();
        byte[] paths = new byte[keep.Count * PathSize];
        for (int i = 0; i < keep.Count; i++) {
            Array.Copy(config.Paths, keep[i] * PathSize, paths, i * PathSize, PathSize);
            foreach (int field in new int[] {12, 32}) {
                uint index = U32(paths, i * PathSize + field);
                if (index == ModeIdxInvalid || index >= config.ModeCount) {
                    continue;
                }
                int renumbered = modes.IndexOf((int)index);
                if (renumbered < 0) {
                    modes.Add((int)index);
                    renumbered = modes.Count - 1;
                }
                Put(paths, i * PathSize + field, (uint)renumbered);
                if (field == 12 && !sourceModes.Contains(renumbered)) {
                    sourceModes.Add(renumbered);
                }
            }
        }
        byte[] modeData = new byte[modes.Count * ModeSize];
        for (int i = 0; i < modes.Count; i++) {
            Array.Copy(config.Modes, modes[i] * ModeSize, modeData, i * ModeSize, ModeSize);
        }

        // Side by side from the primary display at (0,0), in the order they were from left to right
        sourceModes.RemoveAll(m => U32(modeData, m * ModeSize) != ModeInfoSource);
        sourceModes.Sort((a, b) => {
            int ax = I32(modeData, a * ModeSize + 28);
            int bx = I32(modeData, b * ModeSize + 28);
            return ax != bx ? ax.CompareTo(bx) : I32(modeData, a * ModeSize + 32).CompareTo(I32(modeData, b * ModeSize + 32));
        });
        int primary = sourceModes.FindIndex(m => I32(modeData, m * ModeSize + 28) == 0 && I32(modeData, m * ModeSize + 32) == 0);
        if (primary > 0) {
            int first = sourceModes[primary];
            sourceModes.RemoveAt(primary);
            sourceModes.Insert(0, first);
        }
        int x = 0;
        foreach (int m in sourceModes) {
            Put(modeData, m * ModeSize + 28, x);
            Put(modeData, m * ModeSize + 32, 0);
            x += (int)U32(modeData, m * ModeSize + 16);
        }

        int result = SetDisplayConfig((uint)keep.Count, paths, (uint)modes.Count, modeData, SdcApply | SdcUseSuppliedDisplayConfig | SdcAllowChanges | SdcSaveToDatabase);
        if (result == 0) {
            return true;
        }

        // Detach each unwanted display, then apply the stored changes together
        foreach (Target target in unwanted) {
            DevMode mode = NewDevMode();
            mode.Fields = DmPosition | DmPelsWidth | DmPelsHeight;
            int detach = ChangeDisplaySettingsEx(GetDeviceName(target), ref mode, IntPtr.Zero, CdsUpdateRegistry | CdsNoReset, IntPtr.Zero);
            if (detach != 0) {
                throw new Exception(string.Format("SetDisplayConfig failed: {0} ({1}), and ChangeDisplaySettingsEx couldn't turn off {2}: result {3}", new Win32Exception(result).Message, result, target.FriendlyName, detach));
            }
        }
        int applied = ApplyDisplaySettings(null, IntPtr.Zero, IntPtr.Zero, 0, IntPtr.Zero);
        if (applied != 0) {
            throw new Exception(string.Format("SetDisplayConfig failed: {0} ({1}), and ChangeDisplaySettingsEx couldn't apply the change: result {2}", new Win32Exception(result).Message, result, applied));
        }
        return true;
    }

    // Returns the name, such as \\.\DISPLAY1, that the mode functions know a display that is on by.
    public static string GetDeviceName(Target target) {
        Config config = Query(OnlyActivePaths);
        for (uint i = 0; i < config.PathCount; i++) {
            Target path = ReadTarget(config, i);
            if (path.Is(target)) {
                SourceName name = new SourceName();
                name.Header = MakeHeader<SourceName>(GetSourceName, U32(config.Paths, (int)i * PathSize), I32(config.Paths, (int)i * PathSize + 4), U32(config.Paths, (int)i * PathSize + 8));
                Check(GetInfo(ref name), "DisplayConfigGetDeviceInfo");
                return name.GdiName;
            }
        }
        throw new Exception(target.FriendlyName + " is not on");
    }

    static DevMode NewDevMode() {
        DevMode mode = new DevMode();
        mode.Size = (ushort)Marshal.SizeOf(typeof(DevMode));
        return mode;
    }

    public static Mode GetCurrentMode(string device) {
        DevMode current = NewDevMode();
        if (!EnumDisplaySettingsEx(device, EnumCurrentSettings, ref current, 0)) {
            throw new Exception("Couldn't read the current mode of " + device);
        }
        Mode mode = new Mode();
        mode.Width = current.PelsWidth;
        mode.Height = current.PelsHeight;
        mode.Frequency = current.DisplayFrequency;
        return mode;
    }

    // Returns the resolutions and refresh rates the display supports at its current color depth.
    public static List<Mode> GetModes(string device) {
        DevMode current = NewDevMode();
        EnumDisplaySettingsEx(device, EnumCurrentSettings, ref current, 0);
        List<Mode> modes = new List<Mode>();
        DevMode entry = NewDevMode();
        for (int i = 0; EnumDisplaySettingsEx(device, i, ref entry, 0); i++) {
            if (current.BitsPerPel != 0 && entry.BitsPerPel != current.BitsPerPel) {
                continue;
            }
            Mode mode = new Mode();
            mode.Width = entry.PelsWidth;
            mode.Height = entry.PelsHeight;
            mode.Frequency = entry.DisplayFrequency;
            modes.Add(mode);
            entry = NewDevMode();
        }
        return modes;
    }

    [DllImport("dxgi.dll")]
    static extern int CreateDXGIFactory1(ref Guid id, out IntPtr factory);

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct OutputDesc {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string DeviceName;
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;
        public int Attached;
        public int Rotation;
        public IntPtr Monitor;
    }

    [StructLayout(LayoutKind.Sequential)]
    struct DxgiMode {
        public uint Width;
        public uint Height;
        public uint RateNumerator;
        public uint RateDenominator;
        public uint Format;
        public uint ScanlineOrdering;
        public uint Scaling;
    }

    delegate int EnumChildren(IntPtr self, uint index, out IntPtr child);
    delegate int GetOutputDesc(IntPtr self, out OutputDesc desc);
    delegate int GetDisplayModeList(IntPtr self, uint format, uint flags, ref uint count, IntPtr modes);

    // Returns a method of a COM object by its place in the object's method table.
    static T Method<T>(IntPtr self, int index) {
        IntPtr method = Marshal.ReadIntPtr(Marshal.ReadIntPtr(self), index * IntPtr.Size);
        return (T)(object)Marshal.GetDelegateForFunctionPointer(method, typeof(T));
    }

    // Returns the refresh rates DXGI lists for a display at a resolution. They have fractions, so 59.94 Hz isn't 59,
    // but a rate can still be a rounded one: DXGI can say 100 for 99.98 Hz.
    public static List<double> GetDxgiRates(string device, uint width, uint height) {
        const uint FormatB8G8R8A8 = 87;
        const uint IncludeScaledModes = 2;
        List<double> rates = new List<double>();
        Guid id = new Guid("770aae78-f26f-4dba-a829-253c83d1b387");  // IDXGIFactory1
        IntPtr factory;
        Check(CreateDXGIFactory1(ref id, out factory), "CreateDXGIFactory1");
        IntPtr adapter;
        for (uint a = 0; Method<EnumChildren>(factory, 7)(factory, a, out adapter) == 0; a++) {
            IntPtr output;
            for (uint o = 0; Method<EnumChildren>(adapter, 7)(adapter, o, out output) == 0; o++) {
                OutputDesc desc;
                uint count = 0;
                GetDisplayModeList list = Method<GetDisplayModeList>(output, 8);
                if (Method<GetOutputDesc>(output, 7)(output, out desc) == 0 && desc.DeviceName == device &&
                    list(output, FormatB8G8R8A8, IncludeScaledModes, ref count, IntPtr.Zero) == 0 && count > 0) {
                    int size = Marshal.SizeOf(typeof(DxgiMode));
                    IntPtr buffer = Marshal.AllocHGlobal((int)count * size);
                    try {
                        if (list(output, FormatB8G8R8A8, IncludeScaledModes, ref count, buffer) == 0) {
                            for (int i = 0; i < count; i++) {
                                DxgiMode mode = (DxgiMode)Marshal.PtrToStructure(new IntPtr(buffer.ToInt64() + i * size), typeof(DxgiMode));
                                if (mode.Width == width && mode.Height == height && mode.RateDenominator != 0) {
                                    rates.Add((double)mode.RateNumerator / mode.RateDenominator);
                                }
                            }
                        }
                    }
                    finally {
                        Marshal.FreeHGlobal(buffer);
                    }
                }
                Marshal.Release(output);
            }
            Marshal.Release(adapter);
        }
        Marshal.Release(factory);
        return rates;
    }

    // Returns the exact refresh rate a display that is on runs at, from its pixel clock, or 0 when it isn't known.
    // The rate Windows gives next to it can be rounded.
    public static double GetSignalRate(Target target) {
        const uint ModeInfoTarget = 2;
        Config config = Query(OnlyActivePaths);
        for (uint i = 0; i < config.PathCount; i++) {
            uint index = U32(config.Paths, (int)i * PathSize + 32);
            if (!ReadTarget(config, i).Is(target) || index >= config.ModeCount) {
                continue;
            }
            int mode = (int)index * ModeSize;
            double pixels = (double)U32(config.Modes, mode + 48) * U32(config.Modes, mode + 52);
            if (U32(config.Modes, mode) == ModeInfoTarget && pixels > 0) {
                return BitConverter.ToUInt64(config.Modes, mode + 16) / pixels;
            }
        }
        return 0;
    }

    // Sets the resolution and refresh rate of a display until it changes again.
    public static void SetMode(string device, uint width, uint height, uint frequency) {
        DevMode mode = NewDevMode();
        if (!EnumDisplaySettingsEx(device, EnumCurrentSettings, ref mode, 0)) {
            throw new Exception("Couldn't read the current mode of " + device);
        }
        mode.PelsWidth = width;
        mode.PelsHeight = height;
        mode.DisplayFrequency = frequency;
        mode.Fields = DmPelsWidth | DmPelsHeight | DmDisplayFrequency;
        int result = ChangeDisplaySettingsEx(device, ref mode, IntPtr.Zero, 0, IntPtr.Zero);
        if (result != 0) {
            throw new Exception(string.Format("ChangeDisplaySettingsEx failed with result {0}", result));
        }
    }
}
'@

. $env:SUNSHINE_PLUGIN_HELPERS
Import-CompiledType 'DisplayManager' $displaySource

$savedLayoutFile = Join-Path $env:SUNSHINE_PLUGIN_DATA_DIR 'saved-layout.json'

# Output technologies of displays that only exist in software, such as the Virtual Display plugin's.
$virtualOutputTechnologies = @(17)  # DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL

# Returns the connected physical displays, whether they are on or off.
function Get-PhysicalDisplays {
    return @([DisplayManager]::GetTargets() | Where-Object { $virtualOutputTechnologies -notcontains $_.OutputTechnology })
}

# Names a kind of display connection, or returns $null for one without a common name.
function Get-ConnectionName([int]$technology) {
    switch ($technology) {
        0 { 'VGA' }
        4 { 'DVI' }
        5 { 'HDMI' }
        10 { 'DisplayPort' }
        11 { 'built-in DisplayPort' }
        16 { 'USB or wireless' }
        -2147483648 { 'built-in' }
        default { $null }
    }
}

# Returns a display's EDID, the data it describes itself with, or $null when Windows has none for it.
function Get-DisplayEdid([string]$DevicePath) {
    # \\?\DISPLAY#BNQ7F5E#5&eb70393&e&UID265#{...} is DISPLAY\BNQ7F5E\5&eb70393&e&UID265 in the registry
    $parts = $DevicePath -split '#'
    if ($parts.Count -lt 3) {
        return $null
    }
    $key = "HKLM:\SYSTEM\CurrentControlSet\Enum\DISPLAY\$($parts[1])\$($parts[2])\Device Parameters"
    return (Get-ItemProperty -LiteralPath $key -Name EDID -ErrorAction SilentlyContinue).EDID
}

# Returns the resolutions and exact refresh rates of the detailed timings in an EDID, the display's own one first.
# Timings in DisplayID blocks aren't read.
function Get-EdidTimings([byte[]]$Edid) {
    if (-not $Edid -or $Edid.Length -lt 128) {
        return
    }
    $offsets = @(54, 72, 90, 108)
    for ($block = 128; $block + 128 -le $Edid.Length; $block += 128) {
        # A CTA extension, with the offset of its timings in its third byte
        if ($Edid[$block] -eq 2 -and $Edid[$block + 2] -ge 4) {
            for ($offset = $block + $Edid[$block + 2]; $offset + 18 -le $block + 127; $offset += 18) {
                $offsets += $offset
            }
        }
    }
    foreach ($at in $offsets) {
        $clock = ($Edid[$at] + 256 * $Edid[$at + 1]) * 10000
        $interlaced = $Edid[$at + 17] -band 0x80
        if ($clock -eq 0 -or $interlaced) {
            continue
        }
        $width = $Edid[$at + 2] + 16 * ($Edid[$at + 4] -band 0xF0)
        $height = $Edid[$at + 5] + 16 * ($Edid[$at + 7] -band 0xF0)
        $totalWidth = $width + $Edid[$at + 3] + 256 * ($Edid[$at + 4] -band 0x0F)
        $totalHeight = $height + $Edid[$at + 6] + 256 * ($Edid[$at + 7] -band 0x0F)
        if ($width -and $height) {
            [pscustomobject]@{ Width = $width; Height = $height; Rate = $clock / $totalWidth / $totalHeight }
        }
    }
}

# Returns the exact refresh rate (Rate) behind each whole one Windows lists (Listed), and the one it goes by (Nominal).
# DxgiRates has the fraction of a
# rate such as 59.94 Hz, but can give 100 for 99.98 Hz, which only the display's own timings tell. A resolution
# without timings of its own is usually scaled to the display's native one, so it gets the native one's.
function Get-ExactRates([int[]]$Listed, [double[]]$DxgiRates, $Timings, [int]$Width, [int]$Height) {
    $rates = @(foreach ($whole in $Listed) {
        # The highest one when two share a whole rate, so the rate isn't above what it's taken for
        $rate = $DxgiRates | Where-Object { [Math]::Floor($_ + 0.001) -eq $whole } | Sort-Object -Descending | Select-Object -First 1
        if (-not $rate) { $rate = $whole }
        [pscustomobject]@{ Listed = $whole; Nominal = [double]$rate; Rate = [double]$rate }
    })
    $native = $Timings | Select-Object -First 1
    $own = @($Timings | Where-Object { $_.Width -eq $Width -and $_.Height -eq $Height })
    if ($own.Count -eq 0 -and $native) {
        $own = @($Timings | Where-Object { $_.Width -eq $native.Width -and $_.Height -eq $native.Height })
    }
    foreach ($timing in ($own | Sort-Object Rate)) {
        $closest = $rates | Sort-Object { [Math]::Abs($_.Nominal - $timing.Rate) } | Select-Object -First 1
        if ($closest -and [Math]::Abs($closest.Nominal - $timing.Rate) -le $closest.Nominal * 0.0006) {
            $closest.Rate = $timing.Rate
        }
    }
    return $rates
}

# Returns the refresh rates a display supports at a resolution, as Get-ExactRates does.
function Get-DisplayRates($Display, [string]$Device, [int]$Width, [int]$Height) {
    $listed = @([DisplayManager]::GetModes($Device) | Where-Object { $_.Width -eq $Width -and $_.Height -eq $Height } |
        ForEach-Object { [int]$_.Frequency } | Sort-Object -Unique)
    if ($listed.Count -eq 0) {
        return
    }
    $dxgi = @()
    $timings = @()
    try {
        $dxgi = @([DisplayManager]::GetDxgiRates($Device, $Width, $Height))
        $timings = @(Get-EdidTimings (Get-DisplayEdid $Display.DevicePath))
    }
    catch {
        Write-Warning "Couldn't read the display's exact refresh rates: $_"
    }
    Get-ExactRates $listed $dxgi $timings $Width $Height
}

# How far apart two rates can be and still count as the same: a client's 59.94 fps is 59.9401 Hz.
$rateTolerance = 0.005

# Picks the refresh rate to use from the exact ones a display supports at the client's resolution. The one wanted is the
# client's frame rate, or the frame rate limit it asked for (0 for none) when that is lower. Without it, Fallback picks
# the next lower rate ("lower") or the next higher one ("higher"), or the closest on the other side when there is none.
# Lower is the default because, with Desktop Duplication, a display refreshing well above the frame rate can hold each
# frame back by several milliseconds before it is captured (seen at 119.88 Hz for a 97 fps stream), while games still run
# at their frame rate on a slower display when they don't wait for v-sync.
function Select-RefreshRate([double[]]$Available, [double]$ClientFps, [double]$FpsLimit = 0, [string]$Fallback = 'lower') {
    $wanted = $ClientFps
    if ($FpsLimit -gt 0 -and $FpsLimit -lt $wanted) {
        $wanted = $FpsLimit
    }
    $rates = @($Available | Sort-Object)
    if ($rates.Count -eq 0) {
        return $null
    }
    if ($Fallback -eq 'higher') {
        $above = @($rates | Where-Object { $_ -ge $wanted - $rateTolerance })
        if ($above.Count -gt 0) {
            return $above[0]
        }
        return $rates[-1]
    }
    $below = @($rates | Where-Object { $_ -le $wanted + $rateTolerance })
    if ($below.Count -gt 0) {
        return $below[-1]
    }
    return $rates[0]
}

# Returns a rate for the log, with up to three decimals.
function Format-Rate([double]$Rate) {
    return $Rate.ToString('0.###', [Globalization.CultureInfo]::InvariantCulture)
}

# Saves the current layout, unless a layout saved by a stream that didn't end cleanly is still there, since that one
# is the layout from before any stream.
function Save-DisplayLayout {
    if (Test-Path -LiteralPath $savedLayoutFile) {
        Write-Output 'Keeping the display layout saved by an earlier stream'
        return
    }
    $config = [DisplayManager]::GetActiveConfig()
    [ordered]@{
        paths      = [Convert]::ToBase64String($config.Paths)
        path_count = $config.PathCount
        modes      = [Convert]::ToBase64String($config.Modes)
        mode_count = $config.ModeCount
    } | ConvertTo-Json | Set-Content -LiteralPath $savedLayoutFile -Encoding UTF8
}

# Puts back the layout from before the stream, if one was saved.
function Restore-DisplayLayout {
    if (-not (Test-Path -LiteralPath $savedLayoutFile)) {
        return
    }
    $saved = Get-Content -LiteralPath $savedLayoutFile -Raw | ConvertFrom-Json
    $config = New-Object DisplayManager+Config
    $config.Paths = [Convert]::FromBase64String($saved.paths)
    $config.PathCount = [uint32]$saved.path_count
    $config.Modes = [Convert]::FromBase64String($saved.modes)
    $config.ModeCount = [uint32]$saved.mode_count
    try {
        [DisplayManager]::Restore($config)
        Write-Output 'Put back the display layout from before the stream'
    }
    finally {
        Remove-Item -LiteralPath $savedLayoutFile -Force
    }
}

# Returns a display's name, such as "BenQ EX3501R", or one made from its connection for a display without a name,
# such as a laptop's own screen.
function Get-DisplayLabel($display) {
    if ($display.FriendlyName) {
        return $display.FriendlyName
    }
    $connection = Get-ConnectionName $display.OutputTechnology
    if ($connection -like 'built-in*') {
        return 'Built-in display'
    }
    if ($connection) {
        return "$connection display"
    }
    return "Display $($display.TargetId)"
}

# Turns on the chosen display (or keeps the primary one), turns off the others when asked, makes it the primary
# display, and sets the client's resolution and the refresh rate Select-RefreshRate picks when the display supports
# that resolution.
function Set-StreamDisplay {
    $width = [uint32]$env:SUNSHINE_CLIENT_WIDTH
    $height = [uint32]$env:SUNSHINE_CLIENT_HEIGHT
    $fps = if ($env:SUNSHINE_CLIENT_FPS_X1000) { [double]$env:SUNSHINE_CLIENT_FPS_X1000 / 1000 }
    elseif ($env:SUNSHINE_CLIENT_FPS_X100) { [double]$env:SUNSHINE_CLIENT_FPS_X100 / 100 }
    else { [double]$env:SUNSHINE_CLIENT_FPS }
    # Only set when the client asked for a frame rate limit
    $fpsLimit = if ($env:SUNSHINE_CLIENT_FPS_LIMIT_X1000) { [double]$env:SUNSHINE_CLIENT_FPS_LIMIT_X1000 / 1000 } else { 0 }

    $displays = Get-PhysicalDisplays
    $active = @($displays | Where-Object Active)
    $chosen = $null
    if ($env:SUNSHINE_PLUGIN_OPT_DISPLAY) {
        $chosen = $displays | Where-Object { $_.DevicePath -eq $env:SUNSHINE_PLUGIN_OPT_DISPLAY } | Select-Object -First 1
        if (-not $chosen) {
            Write-Output 'Warning: the chosen display is not connected, using the primary display'
        }
    }
    if (-not $chosen) {
        $chosen = $active | Where-Object Primary | Select-Object -First 1
    }
    if (-not $chosen) {
        throw 'No physical display is on'
    }
    $name = Get-DisplayLabel $chosen

    Save-DisplayLayout

    $exclusive = $env:SUNSHINE_PLUGIN_OPT_EXCLUSIVE -eq 'true'
    if ($exclusive -and ($active.Count -ne 1 -or -not $chosen.Active)) {
        Write-Output "Turning on only $name"
        $wanted = New-Object 'System.Collections.Generic.List[DisplayManager+Target]'
        $wanted.Add($chosen)
        [DisplayManager]::SetActiveTargets($wanted)
    }
    elseif (-not $chosen.Active) {
        Write-Output "Turning on $name"
        $wanted = New-Object 'System.Collections.Generic.List[DisplayManager+Target]'
        foreach ($display in $active) { $wanted.Add($display) }
        $wanted.Add($chosen)
        [DisplayManager]::SetActiveTargets($wanted)
    }

    if ([DisplayManager]::MakePrimary($chosen)) {
        Write-Output "Made $name the primary display"
    }

    if (-not $width -or -not $height) {
        Write-Output 'The client did not send a resolution; leaving the resolution as it is'
        return
    }
    $device = [DisplayManager]::GetDeviceName($chosen)
    $rates = @(Get-DisplayRates $chosen $device $width $height)
    if ($rates.Count -eq 0) {
        Write-Output "$name does not support ${width}x${height}; leaving its resolution and refresh rate as they are"
        return
    }
    $fallback = if ($env:SUNSHINE_PLUGIN_OPT_REFRESH_FALLBACK -eq 'higher') { 'higher' } else { 'lower' }
    # A display's 60 Hz can really be 60.02 Hz, which is still the one for a 60 fps client, so the lower of the two counts.
    # When falling back to a higher rate the higher one does, so 99.98 Hz isn't passed over for a 100 fps client.
    foreach ($entry in $rates) {
        $value = if ($fallback -eq 'higher') { [Math]::Max($entry.Nominal, $entry.Rate) } else { [Math]::Min($entry.Nominal, $entry.Rate) }
        $entry | Add-Member -NotePropertyName Counted -NotePropertyValue $value
    }
    $counted = Select-RefreshRate $rates.Counted $fps $fpsLimit $fallback
    $picked = $rates | Where-Object { $_.Counted -eq $counted } | Select-Object -First 1
    $rate = $picked.Rate
    $listed = $picked.Listed
    $client = "$(Format-Rate $fps) fps client"
    if ($fpsLimit -gt 0) {
        $client += " with a $(Format-Rate $fpsLimit) fps limit"
    }
    $available = "available: $(($rates.Rate | Sort-Object | ForEach-Object { Format-Rate $_ }) -join ', ') Hz; fallback: next $fallback"
    $current = [DisplayManager]::GetCurrentMode($device)
    if ($current.Width -eq $width -and $current.Height -eq $height -and $current.Frequency -eq $listed) {
        Write-Output "$name is already at ${width}x${height} $(Format-Rate $rate) Hz, the rate picked for a $client ($available)"
    }
    else {
        Write-Output "Setting $name to ${width}x${height} $(Format-Rate $rate) Hz for a $client ($available)"
        [DisplayManager]::SetMode($device, $width, $height, [uint32]$listed)
    }

    # The exact rates are partly worked out, so say so if the display really runs at another one
    $signal = [DisplayManager]::GetSignalRate($chosen)
    if ($signal -gt 0 -and [Math]::Abs($signal - $rate) -gt $rateTolerance) {
        Write-Output "Warning: $name runs at $(Format-Rate $signal) Hz, not $(Format-Rate $rate) Hz"
    }
}
