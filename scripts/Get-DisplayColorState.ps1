# Read-only snapshot of the desktop this process belongs to. Run in the
# console session to observe local displays. No test windows or media playback.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
if (-not ('FrameRai.DisplayColor' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.ComponentModel;
using System.Runtime.InteropServices;

namespace FrameRai {
public static class DisplayColor {
    // Windows SDK 10.0.26100.0 wingdi.h. LUID is a pair of DWORDs, aligned to 4.
    [StructLayout(LayoutKind.Explicit, Size=72)]
    struct DisplayPath {
        [FieldOffset(0)] public long sourceAdapter;
        [FieldOffset(8)] public uint sourceId;
        [FieldOffset(12)] public uint sourceMode;
        [FieldOffset(20)] public long targetAdapter;
        [FieldOffset(28)] public uint targetId;
    }
    [StructLayout(LayoutKind.Explicit, Size=64)]
    struct Mode {
        [FieldOffset(0)] public uint type;
        [FieldOffset(16)] public uint width;
        [FieldOffset(20)] public uint height;
    }
    [StructLayout(LayoutKind.Sequential, Pack=4)]
    struct Header {
        public uint type, size;
        public long adapter;
        public uint id;
        public Header(uint t, uint bytes, long luid, uint index) {
            type=t; size=bytes; adapter=luid; id=index;
        }
    }
    [StructLayout(LayoutKind.Sequential, Pack=4, CharSet=CharSet.Unicode)]
    struct SourceName {
        public Header header;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string name;
    }
    [StructLayout(LayoutKind.Sequential, Pack=4, CharSet=CharSet.Unicode)]
    struct TargetName {
        public Header header;
        public uint flags, output, edidIds, connector;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=64)] public string name;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=128)] public string path;
    }
    [StructLayout(LayoutKind.Sequential, Pack=4)]
    struct ColorInfo {
        public Header header;
        public uint flags, encoding, bits, mode;
    }
    [StructLayout(LayoutKind.Sequential, Pack=4)]
    struct WhiteLevel {
        public Header header;
        public uint value;
    }
    [DllImport("kernel32.dll")] public static extern uint WTSGetActiveConsoleSessionId();
    [DllImport("user32.dll")] static extern int GetDisplayConfigBufferSizes(uint flags, out uint paths, out uint modes);
    [DllImport("user32.dll")] static extern int QueryDisplayConfig(uint flags, ref uint count, [Out] DisplayPath[] paths,
        ref uint modeCount, [Out] Mode[] modes, IntPtr topology);
    [DllImport("user32.dll")] static extern int DisplayConfigGetDeviceInfo(ref SourceName info);
    [DllImport("user32.dll")] static extern int DisplayConfigGetDeviceInfo(ref TargetName info);
    [DllImport("user32.dll")] static extern int DisplayConfigGetDeviceInfo(ref ColorInfo info);
    [DllImport("user32.dll")] static extern int DisplayConfigGetDeviceInfo(ref WhiteLevel info);
    [DllImport("mscms.dll")] static extern int ColorProfileGetDisplayUserScope(long target, uint source, out uint scope);
    [DllImport("mscms.dll")] static extern int ColorProfileGetDisplayDefault(uint scope, long target,
        uint source, uint type, uint subtype, out IntPtr file);
    [DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr data);

    // Ask for both ICC associations in the selected scope. Do not infer an
    // installed monitor profile from GDI's compatibility view.
    // https://learn.microsoft.com/windows/win32/wcs/advanced-color-icc-profiles
    static object Profile(DisplayPath p, uint scope, uint subtype) {
        IntPtr file = IntPtr.Zero;
        int hr = ColorProfileGetDisplayDefault(scope,p.targetAdapter,p.sourceId,0,subtype,out file);
        try {
            string name = hr == 0 && file != IntPtr.Zero ? Path.GetFileName(Marshal.PtrToStringUni(file)) : null;
            return new { name, hresult="0x"+hr.ToString("X8") };
        } finally {
            if (file!=IntPtr.Zero) LocalFree(file);
        }
    }
    static object Profiles(DisplayPath p) {
        try {
            uint scope;
            int hr = ColorProfileGetDisplayUserScope(p.targetAdapter,p.sourceId,out scope);
            if (hr!=0 || scope>1) return new { scope="unknown", hresult="0x"+hr.ToString("X8") };
            // Icm.h CPST_STANDARD_DISPLAY_COLOR_MODE / CPST_EXTENDED_DISPLAY_COLOR_MODE
            return new { scope=scope==0 ? "system" : "user",
                standard=Profile(p,scope,7), extended=Profile(p,scope,8) };
        } catch (EntryPointNotFoundException) { return new { scope="unavailable" }; }
    }
    static object Inspect(DisplayPath p, Mode[] modes) {
        SourceName source = new SourceName { header=new Header(1,84,p.sourceAdapter,p.sourceId) };
        TargetName target = new TargetName { header=new Header(2,420,p.targetAdapter,p.targetId) };
        int sr = DisplayConfigGetDeviceInfo(ref source), tr = DisplayConfigGetDeviceInfo(ref target);
        WhiteLevel level = new WhiteLevel { header=new Header(11,24,p.targetAdapter,p.targetId) };
        int wr = DisplayConfigGetDeviceInfo(ref level);
        // GET_ADVANCED_COLOR_INFO_2 separates active mode from user preference.
        // Its predecessor reports one advanced-color bit for both WCG and HDR.
        ColorInfo c = new ColorInfo { header=new Header(15,36,p.targetAdapter,p.targetId) };
        int v2 = DisplayConfigGetDeviceInfo(ref c);
        int cr = v2;
        if (v2!=0) {
            c.header = new Header(9,32,p.targetAdapter,p.targetId);
            cr = DisplayConfigGetDeviceInfo(ref c);
        }
        string[] encoding = {"RGB","YCbCr444","YCbCr422","YCbCr420","intensity"};
        string[] mode = {"SDR","WCG","HDR"};
        bool resolution = p.sourceMode<modes.Length && modes[p.sourceMode].type==1;
        return new {
            sourceId=p.sourceId, targetId=p.targetId,
            display=sr==0 ? source.name : null,
            monitor=tr==0 ? target.name : null,
            sourcePixels=resolution ? modes[p.sourceMode].width+"x"+modes[p.sourceMode].height : null,
            activeColorMode=v2==0 && c.mode<mode.Length ? mode[c.mode] : "unknown",
            advancedColorActive=cr==0 ? (bool?)((c.flags & 2)!=0) : null,
            hdrSupported=v2==0 ? (bool?)((c.flags & 16)!=0) : null,
            hdrUserEnabled=v2==0 ? (bool?)((c.flags & 32)!=0) : null,
            wideColorUserEnabled=v2==0 ? (bool?)((c.flags & 128)!=0) : null,
            encoding=cr==0 && c.encoding<encoding.Length ? encoding[c.encoding] : null,
            bitsPerChannel=cr==0 ? (uint?)c.bits : null,
            sdrWhiteLevel=wr==0 ? (uint?)level.value : null,
            // Windows reference white setting, not measured panel luminance.
            sdrWhiteNits=wr==0 ? (double?)(level.value*80.0/1000) : null,
            icc=Profiles(p),
            status=new { sourceName=sr, targetName=tr, advancedColorV2=v2, advancedColor=cr, sdrWhiteLevel=wr }
        };
    }
    public static object[] Read() {
        const uint active = 2; // QDC_ONLY_ACTIVE_PATHS
        int error;
        for (int i=0; i<4; ++i) {
            uint count, n;
            error=GetDisplayConfigBufferSizes(active,out count,out n);
            if (error!=0) throw new Win32Exception(error);
            var paths=new DisplayPath[count];
            var modes=new Mode[n];
            error=QueryDisplayConfig(active,ref count,paths,ref n,modes,IntPtr.Zero);
            if (error==122) continue; // topology changed between calls
            if (error!=0) throw new Win32Exception(error);
            var result=new object[count];
            for (int j=0; j<count; ++j) result[j]=Inspect(paths[j],modes);
            return result;
        }
        throw new Win32Exception(122);
    }
}
}
'@
}

$session = [Diagnostics.Process]::GetCurrentProcess().SessionId
[ordered]@{
    recordedUtc = [DateTime]::UtcNow.ToString('o')
    session = $session
    isConsole = $session -eq [FrameRai.DisplayColor]::WTSGetActiveConsoleSessionId()
    targets = [FrameRai.DisplayColor]::Read()
} | ConvertTo-Json -Depth 6
