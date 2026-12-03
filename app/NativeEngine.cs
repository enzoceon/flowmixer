using System;
using System.Runtime.InteropServices;

namespace FlowMixer;

public enum FmSourceKind : int
{
    Process = 0,
    AllDesktop = 1,
    DeviceLoopback = 2,
    Microphone = 3
}

[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
public struct FmDeviceInfo
{
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)]
    public string Id;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)]
    public string Name;
    public int IsDefault;
    public int IsVirtualCable;
    public int IsFlowMixer;
}

[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
public struct FmAudioSessionInfo
{
    public uint Pid;
    public uint RootPid;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)]
    public string ProcessName;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 520)]
    public string ExePath;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)]
    public string DisplayName;
    public float PeakLevel;
    public int State;
    public int IsDiscord;
}

[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
public struct FmSourceNode
{
    public int Kind;
    public uint TargetPid;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)]
    public string DeviceId;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)]
    public string ExcludeExe;
    public float Volume;
    public float Pan;
    public int Muted;
    public uint OutputMask;
}

[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
public struct FmOutputNode
{
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)]
    public string DeviceId;
    public float Volume;
    public int Muted;
    public int Enabled;
}

[StructLayout(LayoutKind.Sequential)]
public struct FmDspConfig
{
    public float BassDb;
    public float MicPresenceDb;
    public float TrebleDb;
    public float Loudness;
    public float MicNoiseGateDb;
    public int AutoDuckEnabled;
    public float AutoDuckAmount;
    public int LimiterEnabled;
    public float StereoWidth;
    public float MasterPan;
    public int EqBypass;
    public int VoiceHpfHz;
    public int SwapLR;
    public int MonoSum;
    public int VirtualSoloMode;
    public int MonitorListener;
    public float MidDb;
    public float MicWarmthDb;
    public float MicAirDb;
    public float MicCompAmount;
    public float MicDeEssAmount;
    public int MicBypass;
    public int MicMonitorSelf;
    public float ClarityDb;
    public float Ambience;
    public float Surround;
    public float ExtremeLoudness;
    public float MicClarityDb;
    public float MicNoiseSuppress;
    public float MicSaturation;
}

[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
public struct FmMatrixConfig
{
    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 8)]
    public FmSourceNode[] Sources;
    public int SourceCount;
    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 4)]
    public FmOutputNode[] Outputs;
    public int OutputCount;
    public FmDspConfig Dsp;
}

[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
public struct FmMatrixTelemetry
{
    public int Running;
    public int VirtualCableFound;
    public int OutputSampleRate;
    public float LatencyMs;

    public int RecordingActive;
    public double RecordingSeconds;
    public ulong RecordingBytes;

    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 8)]
    public float[] SourcePeaks;
    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 4)]
    public float[] OutputPeaks;
    public float RecorderPeak;
    public float LeftPeak;
    public float RightPeak;

    public float DuckGain;
    public int GateOpen;

    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 32)]
    public float[] Spectrum;

    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 176)]
    public float[] SourceWaves;

    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 88)]
    public float[] OutputWaves;

    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 22)]
    public float[] RecorderWave;

    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 32)]
    public float[] LeftWave;

    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 32)]
    public float[] RightWave;

    public int VideoRecordingActive;
    public double ActualVideoFps;
    public ulong DroppedFrames;

    public float HwLeftPeak;
    public float HwRightPeak;
    public float HwLeftVol;
    public float HwRightVol;
    public int HwChannels;
    public int HwMuted;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)]
    public string HwDeviceName;

    public float VcLeftPeak;
    public float VcRightPeak;
    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 32)]
    public float[] VcLeftWave;
    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 32)]
    public float[] VcRightWave;
    public float LimiterGrDb;

    public float MicRawPeak;
    public float MicProcessedPeak;
    public float MicCompGrDb;
    public float MicDeEssGrDb;
    public float MicNoiseGrDb;
    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 32)]
    public float[] MicWave;
    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 16)]
    public float[] MicSpectrum;

    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)]
    public string StatusMessage;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)]
    public string LastError;
}

[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
public struct FmCaptureTargetInfo
{
    public ulong Handle;
    public int IsMonitor;
    public int Width;
    public int Height;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)]
    public string Title;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)]
    public string ProcessName;
}

[StructLayout(LayoutKind.Sequential)]
public struct FmVideoRecConfig
{
    public int Mode;
    public ulong TargetHandle;
    public int TargetWidth;
    public int TargetHeight;
    public int Fps;
    public int VideoBitrateKbps;
    public int AudioBitrateKbps;
}

public static class NativeEngine
{
    private const string DllName = "FlowMixerEngine.dll";

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int FM_Init();

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern void FM_Shutdown();

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int FM_EnumDevices(int dataFlow, [Out] FmDeviceInfo[] outDevices, int maxCount);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int FM_EnumAudioSessions([Out] FmAudioSessionInfo[] outSessions, int maxCount);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int FM_StartMatrix(ref FmMatrixConfig config);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern void FM_Stop();

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int FM_UpdateMatrix(ref FmMatrixConfig config);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern void FM_GetMatrixTelemetry(out FmMatrixTelemetry outTelemetry);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode)]
    public static extern int FM_StartRecording(string filePath);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int FM_StopRecording();

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int FM_EnumCaptureTargets([Out] FmCaptureTargetInfo[] outTargets, int maxCount);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode)]
    public static extern int FM_StartVideoRecording(string filePath, ref FmVideoRecConfig cfg);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int FM_StopVideoRecording();

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int FM_GrabPreviewFrame(int mode, ulong targetHandle, int maxW, int maxH,
                                                   IntPtr outRgba, out int outW, out int outH);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode)]
    public static extern int FM_SetHardwareBalance(string? deviceId, float pan, int soloMode, int hwMuted);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode)]
    public static extern int FM_SetHardwareMonitorTarget(string? deviceId);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode)]
    public static extern int FM_PlayTestTone(string? deviceId, int channel);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode)]
    public static extern int FM_RenameVirtualCableEndpoints(string inputName, string outputName);
}
