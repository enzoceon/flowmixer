#pragma once
#include <stdint.h>

#ifdef FLOWMIXER_ENGINE_EXPORTS
#define FM_API __declspec(dllexport)
#else
#define FM_API __declspec(dllimport)
#endif

extern "C" {

constexpr int32_t FM_MAX_SOURCES = 8;
constexpr int32_t FM_MAX_OUTPUTS = 4;
constexpr uint32_t FM_RECORDER_BIT = (1u << 4);
constexpr int32_t FM_WAVE_BARS = 22;

enum FmSourceKind : int32_t {
    FM_SRC_PROCESS         = 0, // Specific app PID tree
    FM_SRC_ALL_DESKTOP     = 1, // All desktop audio (optionally excluding excludeExe)
    FM_SRC_DEVICE_LOOPBACK = 2, // Specific playback endpoint loopback
    FM_SRC_MICROPHONE      = 3  // Physical or virtual microphone input
};

struct FmDeviceInfo {
    wchar_t id[256];
    wchar_t name[256];
    int32_t isDefault;
    int32_t isVirtualCable;
    int32_t isFlowMixer;
};

struct FmAudioSessionInfo {
    uint32_t pid;
    uint32_t rootPid;
    wchar_t processName[128];
    wchar_t exePath[520];
    wchar_t displayName[256];
    float peakLevel;
    int32_t state;
    int32_t isDiscord;
};

struct FmSourceNode {
    int32_t kind;               // FmSourceKind
    uint32_t targetPid;         // Used when kind == FM_SRC_PROCESS
    wchar_t deviceId[256];      // Used when kind == DEVICE_LOOPBACK or MICROPHONE
    wchar_t excludeExe[128];    // Optional exclude exe for FM_SRC_ALL_DESKTOP
    float volume;               // 0.0 .. 2.0
    float pan;                  // -1.0 (Left) .. 0.0 (Center) .. +1.0 (Right)
    int32_t muted;              // 0 or 1
    uint32_t outputMask;        // Bits 0..3 -> output slots 0..3, bit 4 (FM_RECORDER_BIT) -> WAV recorder
};

struct FmOutputNode {
    wchar_t deviceId[256];      // Target WASAPI render endpoint ID
    float volume;               // 0.0 .. 1.5
    int32_t muted;              // 0 or 1
    int32_t enabled;            // 0 or 1
};

struct FmDspConfig {
    float bassDb;               // -12.0 .. +12.0 (105 Hz shelf for audio sources)
    float micPresenceDb;        // -12.0 .. +12.0 (2.6 kHz vocal clarity for mic)
    float trebleDb;             // -12.0 .. +12.0 (7.5 kHz shelf for audio sources)
    float loudness;             // 0.0 .. 1.0 (dynamic maximizer + harmonic warmth)
    float micNoiseGateDb;       // -80.0 .. -10.0 (-80 = off)
    int32_t autoDuckEnabled;    // 0 or 1
    float autoDuckAmount;       // 0.0 .. 0.9
    int32_t limiterEnabled;     // 0 or 1
    float stereoWidth;          // 0.0 (Mono) .. 1.0 (Stereo) .. 1.6 (Wide)
    float masterPan;            // -1.0 (Left) .. 0.0 (Center) .. +1.0 (Right)
    int32_t eqBypass;           // 0 or 1
    int32_t voiceHpfHz;         // 0, 80, 120, or 160
    int32_t swapLR;             // 0 or 1
    int32_t monoSum;            // 0 or 1
    int32_t virtualSoloMode;    // 0=Stereo, 1=Solo Left, 2=Solo Right (shapes Listener / Virtual Mic bus)
    int32_t monitorListener;    // 0 or 1: mirror Virtual Mic output into Speakers
    float midDb;                // -12.0 .. +12.0 (1.2 kHz peaking EQ for audio sources)
    float micWarmthDb;          // -12.0 .. +12.0 (160 Hz vocal body shelf for mic)
    float micAirDb;             // -12.0 .. +12.0 (8.5 kHz crisp air shelf for mic)
    float micCompAmount;        // 0.0 .. 1.0 (soft-knee vocal compressor + makeup)
    float micDeEssAmount;       // 0.0 .. 1.0 (dynamic 5+ kHz sibilance de-esser)
    int32_t micBypass;          // 0 or 1: bypass mic tone/comp/de-ess for A/B compare
    int32_t micMonitorSelf;     // 0 or 1: route processed mic live into physical speakers
    float clarityDb;            // -12.0 .. +12.0 (3.5 kHz clarity filter for audio sources)
    float ambience;             // 0.0 .. 1.0 (stereo early-reflection space/ambience)
    float surround;             // 0.0 .. 1.0 (3D binaural mid/side surround expansion)
    float extremeLoudness;      // 0.0 .. 1.0 (Ear-breaking overdrive maximizer + punch)
    float micClarityDb;         // -12.0 .. +12.0 (4.2 kHz vocal bite/consonant clarity)
    float micNoiseSuppress;     // 0.0 .. 1.0 (3-band adaptive noise floor reduction)
    float micSaturation;        // 0.0 .. 1.0 (warm vocal tube/tape harmonic saturation)
};

struct FmMatrixConfig {
    FmSourceNode sources[FM_MAX_SOURCES];
    int32_t sourceCount;
    FmOutputNode outputs[FM_MAX_OUTPUTS];
    int32_t outputCount;
    FmDspConfig dsp;
};

struct FmMatrixTelemetry {
    int32_t running;
    int32_t virtualCableFound;
    int32_t outputSampleRate;
    float latencyMs;

    int32_t recordingActive;
    double recordingSeconds;
    uint64_t recordingBytes;

    float sourcePeaks[FM_MAX_SOURCES];
    float outputPeaks[FM_MAX_OUTPUTS];
    float recorderPeak;
    float leftPeak;
    float rightPeak;

    float duckGain;
    int32_t gateOpen;
    float spectrum[32];

    float sourceWaves[FM_MAX_SOURCES * FM_WAVE_BARS];
    float outputWaves[FM_MAX_OUTPUTS * FM_WAVE_BARS];
    float recorderWave[FM_WAVE_BARS];
    float leftWave[32];
    float rightWave[32];

    int32_t videoRecordingActive;
    double actualVideoFps;
    uint64_t droppedFrames;

    // Hardware audio endpoint telemetry (physical speakers/headphones)
    float hwLeftPeak;
    float hwRightPeak;
    float hwLeftVol;
    float hwRightVol;
    int32_t hwChannels;
    int32_t hwMuted;
    wchar_t hwDeviceName[128];

    // Virtual Mic (what Discord / listeners hear) real-time stereo L/R & limiter telemetry
    float vcLeftPeak;
    float vcRightPeak;
    float vcLeftWave[32];
    float vcRightWave[32];
    float limiterGrDb;

    // Dedicated Mic Studio telemetry
    float micRawPeak;
    float micProcessedPeak;
    float micCompGrDb;
    float micDeEssGrDb;
    float micNoiseGrDb;
    float micWave[32];
    float micSpectrum[16];

    wchar_t statusMessage[256];
    wchar_t lastError[256];
};

struct FmCaptureTargetInfo {
    uint64_t handle;
    int32_t isMonitor;
    int32_t width;
    int32_t height;
    wchar_t title[256];
    wchar_t processName[128];
};

struct FmVideoRecConfig {
    int32_t mode;               // 1 = Monitor, 2 = Window
    uint64_t targetHandle;
    int32_t targetWidth;        // 0 = auto
    int32_t targetHeight;       // 0 = auto
    int32_t fps;                // 24, 30, 60
    int32_t videoBitrateKbps;   // 4000..40000
    int32_t audioBitrateKbps;   // 192..320
};

FM_API int32_t FM_Init();
FM_API void FM_Shutdown();

FM_API int32_t FM_EnumDevices(int32_t dataFlow /* 0=Render, 1=Capture */, FmDeviceInfo* outDevices, int32_t maxCount);
FM_API int32_t FM_EnumAudioSessions(FmAudioSessionInfo* outSessions, int32_t maxCount);

FM_API int32_t FM_StartMatrix(const FmMatrixConfig* config);
FM_API void FM_Stop();
FM_API int32_t FM_UpdateMatrix(const FmMatrixConfig* config);
FM_API void FM_GetMatrixTelemetry(FmMatrixTelemetry* outTelemetry);

FM_API int32_t FM_StartRecording(const wchar_t* filePath);
FM_API int32_t FM_StopRecording();

FM_API int32_t FM_EnumCaptureTargets(FmCaptureTargetInfo* outTargets, int32_t maxCount);
FM_API int32_t FM_StartVideoRecording(const wchar_t* filePath, const FmVideoRecConfig* cfg);
FM_API int32_t FM_StopVideoRecording();
FM_API int32_t FM_GrabPreviewFrame(int32_t mode, uint64_t targetHandle, int32_t maxW, int32_t maxH,
                                   uint8_t* outRgba, int32_t* outW, int32_t* outH);

FM_API int32_t FM_SetHardwareBalance(const wchar_t* deviceId, float pan, int32_t soloMode /* 0=none, 1=L, 2=R */, int32_t hwMuted);
FM_API int32_t FM_SetHardwareMonitorTarget(const wchar_t* deviceId);
FM_API int32_t FM_PlayTestTone(const wchar_t* deviceId, int32_t channel /* 0=L, 1=R, 2=Both */);

FM_API int32_t FM_RenameVirtualCableEndpoints(const wchar_t* inputName, const wchar_t* outputName);

}
