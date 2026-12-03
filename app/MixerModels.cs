using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;

namespace FlowMixer;

public class PatchSourceDto
{
    public string Id { get; set; } = "";
    public int Kind { get; set; } // 0=Process, 1=AllDesktop, 2=DeviceLoopback, 3=Microphone
    public string Title { get; set; } = "";
    public string Subtitle { get; set; } = "";
    public string ProcessName { get; set; } = "";
    public string DeviceId { get; set; } = "";
    public string ExcludeExe { get; set; } = "Discord.exe";
    public float Volume { get; set; } = 0.85f;
    public float Pan { get; set; } = 0.0f;
    public bool Muted { get; set; }
    public string Accent { get; set; } = "#00f5d4";
    public string IconDataUrl { get; set; } = "";
    public double X { get; set; } = 40;
    public double Y { get; set; } = 40;
    public List<string> Connections { get; set; } = new();
}

public class PatchOutputDto
{
    public string Id { get; set; } = "";
    public bool IsRecorder { get; set; }
    public string Title { get; set; } = "";
    public string Subtitle { get; set; } = "";
    public string DeviceId { get; set; } = "";
    public float Volume { get; set; } = 1.0f;
    public bool Muted { get; set; }
    public bool Enabled { get; set; } = true;
    public string Accent { get; set; } = "#8b5cf6";
    public double X { get; set; } = 640;
    public double Y { get; set; } = 40;
}

public class DspSettingsDto
{
    public float BassDb { get; set; } = 0.0f;
    public float MicPresenceDb { get; set; } = 2.0f;
    public float TrebleDb { get; set; } = 0.0f;
    public float Loudness { get; set; } = 0.25f;
    public float MicNoiseGateDb { get; set; } = -54.0f;
    public bool AutoDuckEnabled { get; set; } = true;
    public float AutoDuckAmount { get; set; } = 0.50f;
    public bool LimiterEnabled { get; set; } = true;
    public float StereoWidth { get; set; } = 1.0f;
    public float MasterPan { get; set; } = 0.0f;
    public bool EqBypass { get; set; } = false;
    public int VoiceHpfHz { get; set; } = 0;
    public bool SwapLR { get; set; } = false;
    public bool MonoSum { get; set; } = false;
    public string HwMonitorDeviceId { get; set; } = "";
    public int HwSoloMode { get; set; } = 0; // 0 = Stereo, 1 = Solo L, 2 = Solo R
    public bool HwMuted { get; set; } = false;
    public int VirtualSoloMode { get; set; } = 0; // 0 = Stereo, 1 = Solo L, 2 = Solo R
    public bool MonitorListener { get; set; } = false; // Sidetone: hear Virtual Mic in Speakers
    public string MonitorView { get; set; } = "both"; // "both" | "listener" | "speakers"
    public float MidDb { get; set; } = 0.0f;
    public float MicWarmthDb { get; set; } = 1.5f;
    public float MicAirDb { get; set; } = 1.5f;
    public float MicCompAmount { get; set; } = 0.30f;
    public float MicDeEssAmount { get; set; } = 0.25f;
    public bool MicBypass { get; set; } = false;
    public bool MicMonitorSelf { get; set; } = false;
    public float ClarityDb { get; set; } = 0.0f;
    public float Ambience { get; set; } = 0.0f;
    public float Surround { get; set; } = 0.0f;
    public float ExtremeLoudness { get; set; } = 0.0f;
    public float MicClarityDb { get; set; } = 1.5f;
    public float MicNoiseSuppress { get; set; } = 0.35f;
    public float MicSaturation { get; set; } = 0.10f;
}

public class RecordSettingsDto
{
    public string Mode { get; set; } = "audio"; // "audio" | "screen" | "window"
    public string TargetHandle { get; set; } = "0";
    public string Resolution { get; set; } = "1080p"; // "native" | "720p" | "1080p" | "1440p"
    public int Fps { get; set; } = 60;
    public int VideoBitrateKbps { get; set; } = 15000;
    public int AudioBitrateKbps { get; set; } = 256;
}

public class PatchbayState
{
    public List<PatchSourceDto> Sources { get; set; } = new();
    public List<PatchOutputDto> Outputs { get; set; } = new();
    public DspSettingsDto Dsp { get; set; } = new();
    public RecordSettingsDto Record { get; set; } = new();
    public string RecordingFolder { get; set; } =
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments), "FlowMixer Recordings");
    public bool AutoStartEngine { get; set; } = true;
    public bool MinimizeToTray { get; set; } = true;
    public bool AlwaysOnTop { get; set; } = false;

    private static string ConfigPath =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "FlowMixer", "patchbay.json");

    public static PatchbayState Load()
    {
        try
        {
            if (File.Exists(ConfigPath))
            {
                var json = File.ReadAllText(ConfigPath);
                var loaded = JsonSerializer.Deserialize<PatchbayState>(json);
                if (loaded != null && loaded.Sources.Count > 0 && loaded.Outputs.Count > 0)
                    return loaded;
            }
        }
        catch { }
        return new PatchbayState();
    }

    public void Save()
    {
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(ConfigPath)!);
            File.WriteAllText(ConfigPath, JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
        }
        catch { }
    }
}

public class DeviceDto
{
    public string Id { get; set; } = "";
    public string Name { get; set; } = "";
    public bool IsDefault { get; set; }
    public bool IsVirtualCable { get; set; }
    public bool IsFlowMixer { get; set; }
}

public class AudioSessionDto
{
    public uint Pid { get; set; }
    public uint RootPid { get; set; }
    public string ProcessName { get; set; } = "";
    public string DisplayName { get; set; } = "";
    public float PeakLevel { get; set; }
    public int State { get; set; }
    public bool IsDiscord { get; set; }
    public string IconDataUrl { get; set; } = "";
}

public class CaptureTargetDto
{
    public string Handle { get; set; } = "0";
    public bool IsMonitor { get; set; }
    public int Width { get; set; }
    public int Height { get; set; }
    public string Title { get; set; } = "";
    public string ProcessName { get; set; } = "";
    public string IconDataUrl { get; set; } = "";
}

public class RecordingFileDto
{
    public string FileName { get; set; } = "";
    public string FullPath { get; set; } = "";
    public long SizeBytes { get; set; }
    public double DurationSeconds { get; set; }
    public bool IsVideo { get; set; }
    public string CreatedAt { get; set; } = "";
}
