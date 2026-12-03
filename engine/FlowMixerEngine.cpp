#define FLOWMIXER_ENGINE_EXPORTS
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include "FlowMixerEngine.h"

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propvarutil.h>
#include <avrt.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <icodecapi.h>
#include <codecapi.h>
#include <uuids.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#include <dwmapi.h>
#include <wrl/client.h>

#include <atomic>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "mmdevapi.lib")
#pragma comment(lib, "avrt.lib")
#pragma comment(lib, "propsys.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dwmapi.lib")

using Microsoft::WRL::ComPtr;

namespace {

constexpr int32_t ENGINE_SAMPLE_RATE = 48000;
constexpr double PI = 3.14159265358979323846;

struct ScopedCom {
    bool initialized = false;
    explicit ScopedCom(DWORD coinit = COINIT_MULTITHREADED) {
        HRESULT hr = CoInitializeEx(nullptr, coinit);
        if (SUCCEEDED(hr)) initialized = true;
    }
    ~ScopedCom() {
        if (initialized) CoUninitialize();
    }
};

static std::wstring ToLower(std::wstring s) {
    for (auto& c : s) c = towlower(c);
    return s;
}

static void SafeCopyW(wchar_t* dst, size_t dstChars, const std::wstring& src) {
    if (!dst || dstChars == 0) return;
    wcsncpy_s(dst, dstChars, src.c_str(), _TRUNCATE);
}

static bool ContainsInsensitive(const std::wstring& haystack, const wchar_t* needle) {
    if (!needle || !*needle) return false;
    return ToLower(haystack).find(ToLower(needle)) != std::wstring::npos;
}

static uint32_t FindRootProcessId(const wchar_t* exeName) {
    if (!exeName || !*exeName) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    struct ProcEntry { uint32_t pid; uint32_t ppid; };
    std::vector<ProcEntry> matches;

    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) {
                matches.push_back({ pe.th32ProcessID, pe.th32ParentProcessID });
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    if (matches.empty()) return 0;
    for (const auto& m : matches) {
        bool parentIsMatch = false;
        for (const auto& other : matches) {
            if (other.pid == m.ppid) { parentIsMatch = true; break; }
        }
        if (!parentIsMatch) return m.pid;
    }
    return matches[0].pid;
}

static std::unordered_map<uint32_t, std::pair<uint32_t, std::wstring>> SnapshotProcesses() {
    std::unordered_map<uint32_t, std::pair<uint32_t, std::wstring>> map;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return map;

    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            map[pe.th32ProcessID] = { pe.th32ParentProcessID, pe.szExeFile };
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return map;
}

static uint32_t ResolveSameExeRoot(
    uint32_t pid,
    const std::unordered_map<uint32_t, std::pair<uint32_t, std::wstring>>& procs)
{
    auto it = procs.find(pid);
    if (it == procs.end()) return pid;
    const std::wstring& exe = it->second.second;
    uint32_t cur = pid;
    for (int depth = 0; depth < 12; ++depth) {
        auto cit = procs.find(cur);
        if (cit == procs.end()) break;
        uint32_t parent = cit->second.first;
        auto pit = procs.find(parent);
        if (pit == procs.end()) break;
        if (_wcsicmp(pit->second.second.c_str(), exe.c_str()) != 0) break;
        cur = parent;
    }
    return cur;
}

class StereoRingBuffer {
public:
    explicit StereoRingBuffer(size_t capacityFrames = 32768)
        : capacity_(capacityFrames), buffer_(capacityFrames * 2, 0.0f) {}

    void Clear() {
        readIdx_.store(0, std::memory_order_relaxed);
        writeIdx_.store(0, std::memory_order_relaxed);
    }

    size_t AvailableRead() const {
        size_t w = writeIdx_.load(std::memory_order_acquire);
        size_t r = readIdx_.load(std::memory_order_acquire);
        return (w >= r) ? (w - r) : (capacity_ - r + w);
    }

    size_t AvailableWrite() const {
        return capacity_ - 1 - AvailableRead();
    }

    size_t Write(const float* stereoInterleaved, size_t frames) {
        size_t avail = AvailableWrite();
        if (frames > avail) frames = avail;
        size_t w = writeIdx_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < frames; ++i) {
            size_t idx = ((w + i) % capacity_) * 2;
            buffer_[idx]     = stereoInterleaved[i * 2];
            buffer_[idx + 1] = stereoInterleaved[i * 2 + 1];
        }
        writeIdx_.store((w + frames) % capacity_, std::memory_order_release);
        return frames;
    }

    size_t Read(float* outStereoInterleaved, size_t frames) {
        size_t avail = AvailableRead();
        size_t toRead = std::min(frames, avail);
        size_t r = readIdx_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < toRead; ++i) {
            size_t idx = ((r + i) % capacity_) * 2;
            outStereoInterleaved[i * 2]     = buffer_[idx];
            outStereoInterleaved[i * 2 + 1] = buffer_[idx + 1];
        }
        if (toRead < frames) {
            std::memset(outStereoInterleaved + toRead * 2, 0, (frames - toRead) * 2 * sizeof(float));
        }
        readIdx_.store((r + toRead) % capacity_, std::memory_order_release);
        return toRead;
    }

    void Discard(size_t frames) {
        size_t avail = AvailableRead();
        size_t toDiscard = std::min(frames, avail);
        size_t r = readIdx_.load(std::memory_order_relaxed);
        readIdx_.store((r + toDiscard) % capacity_, std::memory_order_release);
    }

private:
    size_t capacity_;
    std::vector<float> buffer_;
    std::atomic<size_t> readIdx_{0};
    std::atomic<size_t> writeIdx_{0};
};

// Audio format parser + 4-point Catmull-Rom cubic Hermite resampler to 48kHz stereo float
struct AudioFormatConverter {
    enum SampleType { FLOAT32, PCM16, PCM24, PCM32 };
    SampleType sampleType = FLOAT32;
    uint32_t srcRate = 48000;
    uint16_t srcChannels = 2;
    uint16_t blockAlign = 8;

    double phase = 0.0;
    float histL[3]{};
    float histR[3]{};
    bool hasHist = false;

    static inline float CubicHermite(float xm1, float x0, float x1, float x2, double t) {
        double c0 = x0;
        double c1 = 0.5 * (x1 - xm1);
        double c2 = xm1 - 2.5 * x0 + 2.0 * x1 - 0.5 * x2;
        double c3 = 0.5 * (x2 - xm1) + 1.5 * (x0 - x1);
        return static_cast<float>(((c3 * t + c2) * t + c1) * t + c0);
    }

    void Configure(const WAVEFORMATEX* wfx) {
        srcRate = wfx->nSamplesPerSec;
        srcChannels = wfx->nChannels;
        blockAlign = wfx->nBlockAlign;
        phase = 0.0;
        hasHist = false;
        std::memset(histL, 0, sizeof(histL));
        std::memset(histR, 0, sizeof(histR));

        if (wfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
            sampleType = FLOAT32;
        } else if (wfx->wFormatTag == WAVE_FORMAT_PCM) {
            sampleType = (wfx->wBitsPerSample == 16) ? PCM16 : (wfx->wBitsPerSample == 24) ? PCM24 : PCM32;
        } else if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
            const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wfx);
            if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) {
                sampleType = FLOAT32;
            } else {
                sampleType = (wfx->wBitsPerSample == 16) ? PCM16 : (wfx->wBitsPerSample == 24) ? PCM24 : PCM32;
            }
        }
    }

    float ReadSample(const uint8_t* ptr, uint16_t ch) const {
        switch (sampleType) {
            case FLOAT32: {
                float v = 0.0f;
                std::memcpy(&v, ptr + ch * 4, 4);
                return std::isfinite(v) ? v : 0.0f;
            }
            case PCM16: {
                int16_t v = 0;
                std::memcpy(&v, ptr + ch * 2, 2);
                return static_cast<float>(v) / 32768.0f;
            }
            case PCM24: {
                const uint8_t* p = ptr + ch * 3;
                int32_t v = (static_cast<int32_t>(p[0]) << 8) |
                            (static_cast<int32_t>(p[1]) << 16) |
                            (static_cast<int32_t>(p[2]) << 24);
                return static_cast<float>(v) / 2147483648.0f;
            }
            case PCM32: {
                int32_t v = 0;
                std::memcpy(&v, ptr + ch * 4, 4);
                return static_cast<float>(v) / 2147483648.0f;
            }
        }
        return 0.0f;
    }

    void FrameToStereo(const uint8_t* framePtr, float& outL, float& outR) const {
        if (srcChannels == 1) {
            float m = ReadSample(framePtr, 0);
            outL = m; outR = m;
        } else if (srcChannels == 2) {
            outL = ReadSample(framePtr, 0);
            outR = ReadSample(framePtr, 1);
        } else if (srcChannels >= 6) {
            float fl = ReadSample(framePtr, 0);
            float fr = ReadSample(framePtr, 1);
            float fc = ReadSample(framePtr, 2) * 0.7071f;
            float rl = ReadSample(framePtr, 4) * 0.5f;
            float rr = ReadSample(framePtr, 5) * 0.5f;
            outL = fl + fc + rl;
            outR = fr + fc + rr;
        } else {
            outL = ReadSample(framePtr, 0);
            outR = ReadSample(framePtr, 1);
        }
    }

    void ConvertToStereo48k(const uint8_t* data, uint32_t frames, bool silent, std::vector<float>& outStereo) {
        outStereo.clear();
        if (frames == 0) return;

        if (silent) {
            uint32_t outFrames = (srcRate == ENGINE_SAMPLE_RATE)
                ? frames
                : static_cast<uint32_t>(std::ceil(static_cast<double>(frames) * ENGINE_SAMPLE_RATE / srcRate));
            outStereo.assign(outFrames * 2, 0.0f);
            std::memset(histL, 0, sizeof(histL));
            std::memset(histR, 0, sizeof(histR));
            return;
        }

        if (srcRate == ENGINE_SAMPLE_RATE) {
            outStereo.resize(frames * 2);
            for (uint32_t i = 0; i < frames; ++i) {
                FrameToStereo(data + i * blockAlign, outStereo[i * 2], outStereo[i * 2 + 1]);
            }
            return;
        }

        std::vector<float> temp((frames + 3) * 2);
        if (!hasHist) {
            float l0 = 0.0f, r0 = 0.0f;
            FrameToStereo(data, l0, r0);
            histL[0] = histL[1] = histL[2] = l0;
            histR[0] = histR[1] = histR[2] = r0;
            hasHist = true;
        }
        for (int h = 0; h < 3; ++h) {
            temp[h * 2] = histL[h];
            temp[h * 2 + 1] = histR[h];
        }
        for (uint32_t i = 0; i < frames; ++i) {
            FrameToStereo(data + i * blockAlign, temp[(i + 3) * 2], temp[(i + 3) * 2 + 1]);
        }

        const double step = static_cast<double>(srcRate) / static_cast<double>(ENGINE_SAMPLE_RATE);
        const int maxIdx = static_cast<int>(frames) + 2;
        while (phase < static_cast<double>(frames)) {
            int i0 = static_cast<int>(std::floor(phase)) + 2;
            double frac = phase - std::floor(phase);
            int im1 = std::clamp(i0 - 1, 0, maxIdx);
            int ip0 = std::clamp(i0,     0, maxIdx);
            int ip1 = std::clamp(i0 + 1, 0, maxIdx);
            int ip2 = std::clamp(i0 + 2, 0, maxIdx);

            outStereo.push_back(CubicHermite(temp[im1 * 2], temp[ip0 * 2], temp[ip1 * 2], temp[ip2 * 2], frac));
            outStereo.push_back(CubicHermite(temp[im1 * 2 + 1], temp[ip0 * 2 + 1], temp[ip1 * 2 + 1], temp[ip2 * 2 + 1], frac));
            phase += step;
        }
        phase -= static_cast<double>(frames);

        for (int h = 0; h < 3; ++h) {
            int srcIdx = static_cast<int>(frames) + h;
            histL[h] = temp[srcIdx * 2];
            histR[h] = temp[srcIdx * 2 + 1];
        }
    }
};

struct StereoBiquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double x1L = 0, x2L = 0, y1L = 0, y2L = 0;
    double x1R = 0, x2R = 0, y1R = 0, y2R = 0;

    void Reset() {
        x1L = x2L = y1L = y2L = 0.0;
        x1R = x2R = y1R = y2R = 0.0;
    }

    void SetLowShelf(double freq, double sampleRate, double gainDb) {
        if (std::abs(gainDb) < 0.05) { b0 = 1; b1 = 0; b2 = 0; a1 = 0; a2 = 0; return; }
        double A = std::pow(10.0, gainDb / 40.0);
        double w0 = 2.0 * PI * freq / sampleRate;
        double cosw = std::cos(w0);
        double alpha = std::sin(w0) / 2.0 * std::sqrt(2.0);
        double sqA = 2.0 * std::sqrt(A) * alpha;
        double a0 = (A + 1) + (A - 1) * cosw + sqA;
        b0 = (A * ((A + 1) - (A - 1) * cosw + sqA)) / a0;
        b1 = (2 * A * ((A - 1) - (A + 1) * cosw)) / a0;
        b2 = (A * ((A + 1) - (A - 1) * cosw - sqA)) / a0;
        a1 = (-2 * ((A - 1) + (A + 1) * cosw)) / a0;
        a2 = ((A + 1) + (A - 1) * cosw - sqA) / a0;
    }

    void SetHighShelf(double freq, double sampleRate, double gainDb) {
        if (std::abs(gainDb) < 0.05) { b0 = 1; b1 = 0; b2 = 0; a1 = 0; a2 = 0; return; }
        double A = std::pow(10.0, gainDb / 40.0);
        double w0 = 2.0 * PI * freq / sampleRate;
        double cosw = std::cos(w0);
        double alpha = std::sin(w0) / 2.0 * std::sqrt(2.0);
        double sqA = 2.0 * std::sqrt(A) * alpha;
        double a0 = (A + 1) - (A - 1) * cosw + sqA;
        b0 = (A * ((A + 1) + (A - 1) * cosw + sqA)) / a0;
        b1 = (-2 * A * ((A - 1) + (A + 1) * cosw)) / a0;
        b2 = (A * ((A + 1) + (A - 1) * cosw - sqA)) / a0;
        a1 = (2 * ((A - 1) - (A + 1) * cosw)) / a0;
        a2 = ((A + 1) - (A - 1) * cosw - sqA) / a0;
    }

    void SetPeaking(double freq, double sampleRate, double q, double gainDb) {
        if (std::abs(gainDb) < 0.05) { b0 = 1; b1 = 0; b2 = 0; a1 = 0; a2 = 0; return; }
        double A = std::pow(10.0, gainDb / 40.0);
        double w0 = 2.0 * PI * freq / sampleRate;
        double cosw = std::cos(w0);
        double alpha = std::sin(w0) / (2.0 * q);
        double a0 = 1.0 + alpha / A;
        b0 = (1.0 + alpha * A) / a0;
        b1 = (-2.0 * cosw) / a0;
        b2 = (1.0 - alpha * A) / a0;
        a1 = (-2.0 * cosw) / a0;
        a2 = (1.0 - alpha / A) / a0;
    }

    void SetHighPass(double freq, double sampleRate) {
        if (freq <= 1.0) { b0 = 1; b1 = 0; b2 = 0; a1 = 0; a2 = 0; return; }
        double w0 = 2.0 * PI * freq / sampleRate;
        double cosw = std::cos(w0);
        double alpha = std::sin(w0) / std::sqrt(2.0);
        double a0 = 1.0 + alpha;
        b0 = ((1.0 + cosw) * 0.5) / a0;
        b1 = -(1.0 + cosw) / a0;
        b2 = ((1.0 + cosw) * 0.5) / a0;
        a1 = (-2.0 * cosw) / a0;
        a2 = (1.0 - alpha) / a0;
    }

    inline void Process(float& l, float& r) {
        double xl = l;
        double yl = b0 * xl + b1 * x1L + b2 * x2L - a1 * y1L - a2 * y2L;
        x2L = x1L; x1L = xl; y2L = y1L; y1L = yl;
        l = static_cast<float>(yl);

        double xr = r;
        double yr = b0 * xr + b1 * x1R + b2 * x2R - a1 * y1R - a2 * y2R;
        x2R = x1R; x1R = xr; y2R = y1R; y1R = yr;
        r = static_cast<float>(yr);
    }

    inline void ProcessMono(float& m) {
        double x = m;
        double y = b0 * x + b1 * x1L + b2 * x2L - a1 * y1L - a2 * y2L;
        x2L = x1L; x1L = x; y2L = y1L; y1L = y;
        m = static_cast<float>(y);
    }
};

template <int NFFT, int BANDS>
class FftAnalyzer {
public:
    static_assert((NFFT & (NFFT - 1)) == 0, "NFFT must be a power of two");

    FftAnalyzer(double minFreq = 55.0, double maxFreq = 14500.0, int hopSize = 240)
        : hop_(hopSize) {
        buf_.assign(NFFT, 0.0f);
        win_.resize(NFFT);
        re_.resize(NFFT);
        im_.resize(NFFT);
        bitRev_.resize(NFFT);
        mags_.assign(NFFT / 2 + 1, 0.0f);

        int bits = 0;
        while ((1 << bits) < NFFT) ++bits;
        for (int i = 0; i < NFFT; ++i) {
            win_[i] = 0.5f * (1.0f - std::cos(static_cast<float>(2.0 * PI * i / (NFFT - 1))));
            int rev = 0;
            for (int b = 0; b < bits; ++b) {
                if (i & (1 << b)) rev |= (1 << (bits - 1 - b));
            }
            bitRev_[i] = rev;
        }

        twCos_.resize(NFFT / 2);
        twSin_.resize(NFFT / 2);
        for (int k = 0; k < NFFT / 2; ++k) {
            double ang = -2.0 * PI * k / NFFT;
            twCos_[k] = static_cast<float>(std::cos(ang));
            twSin_[k] = static_cast<float>(std::sin(ang));
        }

        for (int b = 0; b < BANDS; ++b) {
            double t0 = static_cast<double>(b) / BANDS;
            double t1 = static_cast<double>(b + 1) / BANDS;
            double f0 = minFreq * std::pow(maxFreq / minFreq, t0);
            double f1 = minFreq * std::pow(maxFreq / minFreq, t1);
            bandBinLo_[b] = static_cast<float>(f0 * NFFT / ENGINE_SAMPLE_RATE);
            bandBinHi_[b] = static_cast<float>(f1 * NFFT / ENGINE_SAMPLE_RATE);
            bandCenter_[b] = static_cast<float>(std::sqrt(f0 * f1) * NFFT / ENGINE_SAMPLE_RATE);
            smoothed_[b] = 0.0f;
        }
    }

    void Reset() {
        std::fill(buf_.begin(), buf_.end(), 0.0f);
        std::fill(smoothed_, smoothed_ + BANDS, 0.0f);
        writePos_ = 0;
        hopCounter_ = 0;
        silenceHold_ = 20;
    }

    void PushStereo(const float* stereo, size_t frames, float blockPeak, float* outBands) {
        if (blockPeak <= 0.0003f && silenceHold_ > 10) {
            DecayToZero(outBands);
            return;
        }
        silenceHold_ = (blockPeak <= 0.0003f) ? (silenceHold_ + 1) : 0;

        for (size_t i = 0; i < frames; ++i) {
            buf_[writePos_] = 0.5f * (stereo[i * 2] + stereo[i * 2 + 1]);
            writePos_ = (writePos_ + 1) & (NFFT - 1);
            if (++hopCounter_ >= hop_) {
                hopCounter_ = 0;
                Compute();
            }
        }
        for (int b = 0; b < BANDS; ++b) outBands[b] = smoothed_[b];
    }

    void PushMono(const float* mono, size_t frames, float blockPeak, float* outBands) {
        if (blockPeak <= 0.0003f && silenceHold_ > 10) {
            DecayToZero(outBands);
            return;
        }
        silenceHold_ = (blockPeak <= 0.0003f) ? (silenceHold_ + 1) : 0;

        for (size_t i = 0; i < frames; ++i) {
            buf_[writePos_] = mono[i];
            writePos_ = (writePos_ + 1) & (NFFT - 1);
            if (++hopCounter_ >= hop_) {
                hopCounter_ = 0;
                Compute();
            }
        }
        for (int b = 0; b < BANDS; ++b) outBands[b] = smoothed_[b];
    }

private:
    void DecayToZero(float* outBands) {
        for (int b = 0; b < BANDS; ++b) {
            smoothed_[b] *= 0.72f;
            if (smoothed_[b] < 0.002f) smoothed_[b] = 0.0f;
            outBands[b] = smoothed_[b];
        }
    }

    void Compute() {
        for (int n = 0; n < NFFT; ++n) {
            int srcIdx = (writePos_ + n) & (NFFT - 1);
            int dstIdx = bitRev_[n];
            re_[dstIdx] = buf_[srcIdx] * win_[n];
            im_[dstIdx] = 0.0f;
        }

        for (int len = 2; len <= NFFT; len <<= 1) {
            int half = len >> 1;
            int step = NFFT / len;
            for (int i = 0; i < NFFT; i += len) {
                for (int j = 0; j < half; ++j) {
                    int twIdx = j * step;
                    float wr = twCos_[twIdx];
                    float wi = twSin_[twIdx];
                    float rx = re_[i + j + half];
                    float ix = im_[i + j + half];
                    float tr = wr * rx - wi * ix;
                    float ti = wr * ix + wi * rx;
                    float ur = re_[i + j];
                    float ui = im_[i + j];
                    re_[i + j] = ur + tr;
                    im_[i + j] = ui + ti;
                    re_[i + j + half] = ur - tr;
                    im_[i + j + half] = ui - ti;
                }
            }
        }

        constexpr float normScale = 1.0f / (NFFT * 0.25f);
        for (int k = 1; k <= NFFT / 2; ++k) {
            mags_[k] = std::sqrt(re_[k] * re_[k] + im_[k] * im_[k]) * normScale;
        }
        mags_[0] = mags_[1] * 0.5f;

        for (int b = 0; b < BANDS; ++b) {
            int kLo = std::max(1, static_cast<int>(std::ceil(bandBinLo_[b])));
            int kHi = std::min(NFFT / 2 - 1, static_cast<int>(std::floor(bandBinHi_[b])));
            float mag = 0.0f;
            if (kLo <= kHi) {
                float peak = 0.0f;
                float sumSq = 0.0f;
                int cnt = kHi - kLo + 1;
                for (int k = kLo; k <= kHi; ++k) {
                    float m = mags_[k];
                    if (m > peak) peak = m;
                    sumSq += m * m;
                }
                float rms = std::sqrt(sumSq / cnt);
                mag = 0.65f * peak + 0.35f * rms;
            } else {
                float fc = std::clamp(bandCenter_[b], 0.5f, static_cast<float>(NFFT / 2 - 1));
                int k0 = std::clamp(static_cast<int>(std::floor(fc)), 0, NFFT / 2 - 1);
                float frac = fc - k0;
                mag = mags_[k0] * (1.0f - frac) + mags_[k0 + 1] * frac;
            }

            float tiltDb = 3.5f * (static_cast<float>(b) / std::max(1, BANDS - 1));
            float db = 20.0f * std::log10(mag + 1e-6f) + tiltDb;
            float norm = std::clamp((db + 58.0f) / 52.0f, 0.0f, 1.0f);
            if (norm > smoothed_[b]) {
                smoothed_[b] = smoothed_[b] * 0.25f + norm * 0.75f;
            } else {
                smoothed_[b] = smoothed_[b] * 0.66f + norm * 0.34f;
            }
        }
    }

    int hop_;
    int writePos_ = 0;
    int hopCounter_ = 0;
    int silenceHold_ = 20;
    float bandBinLo_[BANDS]{};
    float bandBinHi_[BANDS]{};
    float bandCenter_[BANDS]{};
    float smoothed_[BANDS]{};
    std::vector<float> buf_;
    std::vector<float> win_;
    std::vector<float> re_;
    std::vector<float> im_;
    std::vector<float> twCos_;
    std::vector<float> twSin_;
    std::vector<float> mags_;
    std::vector<int> bitRev_;
};

class ActivationHandler final : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
public:
    ActivationHandler() { event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~ActivationHandler() { if (event_) CloseHandle(event_); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) return E_POINTER;
        if (riid == __uuidof(IUnknown) ||
            riid == __uuidof(IActivateAudioInterfaceCompletionHandler) ||
            riid == __uuidof(IAgileObject)) {
            *ppvObject = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refCount_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG c = --refCount_;
        if (c == 0) delete this;
        return c;
    }

    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) override {
        if (operation) {
            HRESULT hrAct = S_OK;
            ComPtr<IUnknown> unk;
            HRESULT hr = operation->GetActivateResult(&hrAct, &unk);
            if (SUCCEEDED(hr) && SUCCEEDED(hrAct) && unk) {
                unk.As(&client_);
                resultHr_ = S_OK;
            } else {
                resultHr_ = FAILED(hr) ? hr : hrAct;
            }
        }
        SetEvent(event_);
        return S_OK;
    }

    bool Wait(DWORD timeoutMs, ComPtr<IAudioClient>& outClient, HRESULT& outHr) {
        if (WaitForSingleObject(event_, timeoutMs) != WAIT_OBJECT_0) {
            outHr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            return false;
        }
        outHr = resultHr_;
        outClient = client_;
        return SUCCEEDED(resultHr_) && client_ != nullptr;
    }

private:
    std::atomic<ULONG> refCount_{1};
    HANDLE event_ = nullptr;
    HRESULT resultHr_ = E_FAIL;
    ComPtr<IAudioClient> client_;
};

struct CaptureSource {
    enum Kind { PROCESS_LOOPBACK, DEVICE_LOOPBACK, MIC_CAPTURE };
    Kind kind = PROCESS_LOOPBACK;
    uint32_t targetPid = 0;
    PROCESS_LOOPBACK_MODE loopbackMode = PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;
    std::wstring deviceId;

    std::shared_ptr<StereoRingBuffer> ring = std::make_shared<StereoRingBuffer>(32768);
    std::atomic<bool> stopFlag{false};
    std::atomic<bool> active{false};
    std::atomic<HRESULT> lastHr{S_OK};
    std::thread thread;

    void Start() {
        stopFlag = false;
        thread = std::thread([this]() { Run(); });
    }
    void Stop() {
        stopFlag = true;
        if (thread.joinable()) thread.join();
    }

    void Run() {
        ScopedCom com(COINIT_MULTITHREADED);
        DWORD taskIndex = 0;
        HANDLE hTask = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);

        ComPtr<IAudioClient> client;
        WAVEFORMATEX* mixFmt = nullptr;
        WAVEFORMATEXTENSIBLE procWfx = {};
        bool freeMixFmt = false;
        HRESULT hr = S_OK;

        if (kind == PROCESS_LOOPBACK) {
            AUDIOCLIENT_ACTIVATION_PARAMS params = {};
            params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
            params.ProcessLoopbackParams.TargetProcessId = targetPid;
            params.ProcessLoopbackParams.ProcessLoopbackMode = loopbackMode;

            PROPVARIANT prop = {};
            prop.vt = VT_BLOB;
            prop.blob.cbSize = sizeof(params);
            prop.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

            auto* handler = new ActivationHandler();
            ComPtr<IActivateAudioInterfaceAsyncOperation> op;
            hr = ActivateAudioInterfaceAsync(
                VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
                __uuidof(IAudioClient),
                &prop,
                handler,
                &op);
            if (SUCCEEDED(hr)) handler->Wait(4000, client, hr);
            handler->Release();

            if (SUCCEEDED(hr) && client) {
                procWfx.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
                procWfx.Format.nChannels = 2;
                procWfx.Format.nSamplesPerSec = ENGINE_SAMPLE_RATE;
                procWfx.Format.wBitsPerSample = 32;
                procWfx.Format.nBlockAlign = 8;
                procWfx.Format.nAvgBytesPerSec = ENGINE_SAMPLE_RATE * 8;
                procWfx.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
                procWfx.Samples.wValidBitsPerSample = 32;
                procWfx.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
                procWfx.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
                mixFmt = reinterpret_cast<WAVEFORMATEX*>(&procWfx);
            }
        } else {
            ComPtr<IMMDeviceEnumerator> enumerator;
            hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
            ComPtr<IMMDevice> device;
            if (SUCCEEDED(hr)) {
                if (!deviceId.empty()) hr = enumerator->GetDevice(deviceId.c_str(), &device);
                if (deviceId.empty() || FAILED(hr) || !device) {
                    hr = enumerator->GetDefaultAudioEndpoint((kind == DEVICE_LOOPBACK) ? eRender : eCapture, eConsole, &device);
                }
            }
            if (SUCCEEDED(hr) && device) hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client);
            if (SUCCEEDED(hr) && client) {
                hr = client->GetMixFormat(&mixFmt);
                if (SUCCEEDED(hr)) freeMixFmt = true;
            }
        }

        if (FAILED(hr) || !client || !mixFmt) {
            lastHr = FAILED(hr) ? hr : E_FAIL;
            if (freeMixFmt && mixFmt) CoTaskMemFree(mixFmt);
            if (hTask) AvRevertMmThreadCharacteristics(hTask);
            return;
        }

        DWORD flags = (kind == MIC_CAPTURE) ? 0 : AUDCLNT_STREAMFLAGS_LOOPBACK;
        HANDLE hEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        bool useEvent = true;

        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 200000, 0, mixFmt, nullptr);
        if (SUCCEEDED(hr)) {
            if (FAILED(client->SetEventHandle(hEvent))) useEvent = false;
        } else {
            useEvent = false;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 250000, 0, mixFmt, nullptr);
        }

        ComPtr<IAudioCaptureClient> capClient;
        if (SUCCEEDED(hr)) hr = client->GetService(IID_PPV_ARGS(&capClient));

        if (FAILED(hr) || !capClient) {
            lastHr = hr;
            CloseHandle(hEvent);
            if (freeMixFmt && mixFmt) CoTaskMemFree(mixFmt);
            if (hTask) AvRevertMmThreadCharacteristics(hTask);
            return;
        }

        AudioFormatConverter conv;
        conv.Configure(mixFmt);
        if (FAILED(client->Start())) {
            CloseHandle(hEvent);
            if (freeMixFmt && mixFmt) CoTaskMemFree(mixFmt);
            if (hTask) AvRevertMmThreadCharacteristics(hTask);
            return;
        }

        active = true;
        std::vector<float> converted;
        converted.reserve(4096);

        while (!stopFlag.load(std::memory_order_relaxed)) {
            if (useEvent) WaitForSingleObject(hEvent, 15);
            else Sleep(5);

            UINT32 packetLen = 0;
            while (SUCCEEDED(capClient->GetNextPacketSize(&packetLen)) && packetLen > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD bufFlags = 0;
                if (FAILED(capClient->GetBuffer(&data, &frames, &bufFlags, nullptr, nullptr))) break;
                bool silent = (bufFlags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || (data == nullptr);
                conv.ConvertToStereo48k(data, frames, silent, converted);
                if (!converted.empty()) ring->Write(converted.data(), converted.size() / 2);
                capClient->ReleaseBuffer(frames);
            }
        }

        client->Stop();
        active = false;
        CloseHandle(hEvent);
        if (freeMixFmt && mixFmt) CoTaskMemFree(mixFmt);
        if (hTask) AvRevertMmThreadCharacteristics(hTask);
    }
};

struct RenderSink {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> renderClient;
    WAVEFORMATEX* mixFmt = nullptr;
    UINT32 bufferFrameCount = 0;
    HANDLE hEvent = nullptr;
    bool useEvent = false;
    AudioFormatConverter::SampleType dstType = AudioFormatConverter::FLOAT32;
    uint16_t dstChannels = 2;
    uint32_t dstRate = ENGINE_SAMPLE_RATE;
    double resamplePhase = 0.0;
    float outHistL[3]{};
    float outHistR[3]{};
    bool ownsMixFmt = false;

    ~RenderSink() { Close(); }

    bool Open(const std::wstring& deviceId, HRESULT& outHr) {
        Close();
        ComPtr<IMMDeviceEnumerator> enumerator;
        outHr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
        if (FAILED(outHr)) return false;

        ComPtr<IMMDevice> device;
        if (!deviceId.empty()) outHr = enumerator->GetDevice(deviceId.c_str(), &device);
        else outHr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        if (FAILED(outHr) || !device) return false;

        outHr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client);
        if (FAILED(outHr)) return false;

        outHr = client->GetMixFormat(&mixFmt);
        if (FAILED(outHr) || !mixFmt) return false;
        ownsMixFmt = true;

        WAVEFORMATEXTENSIBLE targetWfx{};
        targetWfx.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        targetWfx.Format.nChannels = 2;
        targetWfx.Format.nSamplesPerSec = ENGINE_SAMPLE_RATE;
        targetWfx.Format.wBitsPerSample = 32;
        targetWfx.Format.nBlockAlign = 8;
        targetWfx.Format.nAvgBytesPerSec = ENGINE_SAMPLE_RATE * 8;
        targetWfx.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        targetWfx.Samples.wValidBitsPerSample = 32;
        targetWfx.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
        targetWfx.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

        const WAVEFORMATEX* useFmt = mixFmt;
        DWORD autoFlags = 0;
        if (mixFmt->nSamplesPerSec != ENGINE_SAMPLE_RATE || mixFmt->wBitsPerSample != 32 || mixFmt->nChannels != 2) {
            autoFlags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            useFmt = reinterpret_cast<const WAVEFORMATEX*>(&targetWfx);
        }

        hEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        outHr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | autoFlags, 200000, 0, useFmt, nullptr);
        if (FAILED(outHr) && autoFlags != 0) {
            // Driver rejected auto-convert; retry native mixFmt cleanly
            useFmt = mixFmt;
            autoFlags = 0;
            outHr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 200000, 0, useFmt, nullptr);
        }
        if (SUCCEEDED(outHr)) {
            if (SUCCEEDED(client->SetEventHandle(hEvent))) useEvent = true;
        } else {
            useEvent = false;
            outHr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, autoFlags, 250000, 0, useFmt, nullptr);
        }
        if (FAILED(outHr)) return false;

        dstRate = useFmt->nSamplesPerSec;
        dstChannels = useFmt->nChannels;
        resamplePhase = 0.0;
        std::memset(outHistL, 0, sizeof(outHistL));
        std::memset(outHistR, 0, sizeof(outHistR));

        if (useFmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) dstType = AudioFormatConverter::FLOAT32;
        else if (useFmt->wFormatTag == WAVE_FORMAT_PCM) {
            dstType = (useFmt->wBitsPerSample == 16) ? AudioFormatConverter::PCM16
                    : (useFmt->wBitsPerSample == 24) ? AudioFormatConverter::PCM24
                    : AudioFormatConverter::PCM32;
        } else if (useFmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
            const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(useFmt);
            if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) dstType = AudioFormatConverter::FLOAT32;
            else dstType = (useFmt->wBitsPerSample == 16) ? AudioFormatConverter::PCM16
                         : (useFmt->wBitsPerSample == 24) ? AudioFormatConverter::PCM24
                         : AudioFormatConverter::PCM32;
        }

        if (FAILED(client->GetBufferSize(&bufferFrameCount))) return false;
        if (FAILED(client->GetService(IID_PPV_ARGS(&renderClient)))) return false;

        BYTE* pData = nullptr;
        if (SUCCEEDED(renderClient->GetBuffer(bufferFrameCount, &pData))) {
            renderClient->ReleaseBuffer(bufferFrameCount, AUDCLNT_BUFFERFLAGS_SILENT);
        }
        outHr = client->Start();
        return SUCCEEDED(outHr);
    }

    void Close() {
        if (client) client->Stop();
        renderClient.Reset();
        client.Reset();
        if (ownsMixFmt && mixFmt) { CoTaskMemFree(mixFmt); mixFmt = nullptr; }
        ownsMixFmt = false;
        if (hEvent) { CloseHandle(hEvent); hEvent = nullptr; }
        useEvent = false;
    }

    void WriteSample(BYTE* framePtr, uint16_t ch, float val) const {
        val = std::clamp(val, -1.0f, 1.0f);
        switch (dstType) {
            case AudioFormatConverter::FLOAT32: std::memcpy(framePtr + ch * 4, &val, 4); break;
            case AudioFormatConverter::PCM16: {
                int16_t v = static_cast<int16_t>(val * 32767.0f);
                std::memcpy(framePtr + ch * 2, &v, 2);
                break;
            }
            case AudioFormatConverter::PCM24: {
                int32_t v = static_cast<int32_t>(val * 8388607.0f);
                BYTE* p = framePtr + ch * 3;
                p[0] = static_cast<BYTE>(v & 0xFF);
                p[1] = static_cast<BYTE>((v >> 8) & 0xFF);
                p[2] = static_cast<BYTE>((v >> 16) & 0xFF);
                break;
            }
            case AudioFormatConverter::PCM32: {
                int32_t v = static_cast<int32_t>(val * 2147483647.0f);
                std::memcpy(framePtr + ch * 4, &v, 4);
                break;
            }
        }
    }

    void WriteStereo48k(const float* srcStereo, UINT32 srcFrames) {
        if (!client || !renderClient || srcFrames == 0) return;

        UINT32 padding = 0;
        if (FAILED(client->GetCurrentPadding(&padding))) return;
        UINT32 avail = bufferFrameCount - padding;
        if (avail == 0) return;

        UINT32 dstFrames = (dstRate == ENGINE_SAMPLE_RATE)
            ? std::min(avail, srcFrames)
            : std::min(avail, static_cast<UINT32>(std::floor(static_cast<double>(srcFrames) * dstRate / ENGINE_SAMPLE_RATE)));
        if (dstFrames == 0) return;

        BYTE* pData = nullptr;
        if (FAILED(renderClient->GetBuffer(dstFrames, &pData)) || !pData) return;

        uint16_t align = (dstChannels * (dstType == AudioFormatConverter::PCM16 ? 2 : dstType == AudioFormatConverter::PCM24 ? 3 : 4));
        if (dstRate == ENGINE_SAMPLE_RATE) {
            for (UINT32 i = 0; i < dstFrames; ++i) {
                float l = srcStereo[i * 2], r = srcStereo[i * 2 + 1];
                BYTE* fp = pData + i * align;
                if (dstChannels == 1) WriteSample(fp, 0, 0.5f * (l + r));
                else {
                    WriteSample(fp, 0, l);
                    WriteSample(fp, 1, r);
                    for (uint16_t c = 2; c < dstChannels; ++c) WriteSample(fp, c, 0.0f);
                }
            }
        } else {
            double step = static_cast<double>(ENGINE_SAMPLE_RATE) / static_cast<double>(dstRate);
            double p = resamplePhase;
            auto getSample = [&](int idx, float& l, float& r) {
                if (idx < 0) {
                    int hi = std::clamp(3 + idx, 0, 2);
                    l = outHistL[hi]; r = outHistR[hi];
                } else {
                    int ci = std::min(idx, static_cast<int>(srcFrames) - 1);
                    l = srcStereo[ci * 2]; r = srcStereo[ci * 2 + 1];
                }
            };
            UINT32 writtenOut = 0;
            while (writtenOut < avail && p < static_cast<double>(srcFrames)) {
                int i0 = static_cast<int>(std::floor(p));
                double frac = p - i0;
                float lm1, rm1, l0, r0, l1, r1, l2, r2;
                getSample(i0 - 1, lm1, rm1);
                getSample(i0, l0, r0);
                getSample(i0 + 1, l1, r1);
                getSample(i0 + 2, l2, r2);
                float l = AudioFormatConverter::CubicHermite(lm1, l0, l1, l2, frac);
                float r = AudioFormatConverter::CubicHermite(rm1, r0, r1, r2, frac);
                BYTE* fp = pData + writtenOut * align;
                if (dstChannels == 1) WriteSample(fp, 0, 0.5f * (l + r));
                else {
                    WriteSample(fp, 0, l);
                    WriteSample(fp, 1, r);
                    for (uint16_t c = 2; c < dstChannels; ++c) WriteSample(fp, c, 0.0f);
                }
                p += step;
                ++writtenOut;
            }
            resamplePhase = p - static_cast<double>(srcFrames);
            for (int h = 0; h < 3; ++h) {
                int si = std::max(0, static_cast<int>(srcFrames) - 3 + h);
                outHistL[h] = srcStereo[si * 2];
                outHistR[h] = srcStereo[si * 2 + 1];
            }
            dstFrames = writtenOut;
        }
        renderClient->ReleaseBuffer(dstFrames, 0);
    }
};

// Real-time lossless 48kHz 24-bit PCM WAV Recorder with lock-free ring buffer
class WavRecorder {
public:
    bool Start(const std::wstring& path) {
        Stop();
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return false;

        // Write placeholder 44-byte RIFF/WAVE header (24-bit PCM, 48kHz, 2ch)
        uint8_t hdr[44] = {};
        std::memcpy(hdr + 0, "RIFF", 4);
        std::memcpy(hdr + 8, "WAVE", 4);
        std::memcpy(hdr + 12, "fmt ", 4);
        uint32_t fmtSz = 16; uint16_t fmtTag = 1; uint16_t ch = 2;
        uint32_t sr = ENGINE_SAMPLE_RATE; uint16_t bits = 24;
        uint16_t blockAlign = ch * (bits / 8); // 6 bytes
        uint32_t byteRate = sr * blockAlign;
        std::memcpy(hdr + 16, &fmtSz, 4);
        std::memcpy(hdr + 20, &fmtTag, 2);
        std::memcpy(hdr + 22, &ch, 2);
        std::memcpy(hdr + 24, &sr, 4);
        std::memcpy(hdr + 28, &byteRate, 4);
        std::memcpy(hdr + 32, &blockAlign, 2);
        std::memcpy(hdr + 34, &bits, 2);
        std::memcpy(hdr + 36, "data", 4);
        fwrite(hdr, 1, 44, f);

        file_ = f;
        ring_.Clear();
        dataBytes_.store(0);
        stopFlag_ = false;
        active_ = true;
        writerThread_ = std::thread([this]() { WriterLoop(); });
        return true;
    }

    void Stop() {
        if (!active_.load() && !writerThread_.joinable()) return;
        stopFlag_ = true;
        if (writerThread_.joinable()) writerThread_.join();
        if (file_) {
            uint64_t bytes = dataBytes_.load();
            uint32_t dataSz = static_cast<uint32_t>(std::min<uint64_t>(bytes, 0xFFFFFF00ULL));
            uint32_t riffSz = dataSz + 36;
            fseek(file_, 4, SEEK_SET);
            fwrite(&riffSz, 4, 1, file_);
            fseek(file_, 40, SEEK_SET);
            fwrite(&dataSz, 4, 1, file_);
            fflush(file_);
            fclose(file_);
            file_ = nullptr;
        }
        active_ = false;
    }

    void PushStereo(const float* stereoFrames, size_t frames) {
        if (!active_.load(std::memory_order_relaxed) || frames == 0) return;
        ring_.Write(stereoFrames, frames);
    }

    bool IsActive() const { return active_.load(std::memory_order_relaxed); }
    uint64_t BytesWritten() const { return dataBytes_.load(std::memory_order_relaxed); }
    double SecondsWritten() const {
        return static_cast<double>(BytesWritten()) / (ENGINE_SAMPLE_RATE * 6.0);
    }

private:
    void WriterLoop() {
        constexpr size_t CHUNK = 960;
        std::vector<float> buf(CHUNK * 2);
        std::vector<uint8_t> pcm(CHUNK * 6);
        while (!stopFlag_.load(std::memory_order_relaxed) || ring_.AvailableRead() > 0) {
            size_t avail = ring_.AvailableRead();
            if (avail == 0) {
                Sleep(8);
                continue;
            }
            size_t toRead = std::min(avail, CHUNK);
            ring_.Read(buf.data(), toRead);
            for (size_t i = 0; i < toRead; ++i) {
                for (int c = 0; c < 2; ++c) {
                    float s = std::clamp(buf[i * 2 + c], -1.0f, 1.0f);
                    int32_t v = static_cast<int32_t>(s * 8388607.0f);
                    size_t off = i * 6 + c * 3;
                    pcm[off]     = static_cast<uint8_t>(v & 0xFF);
                    pcm[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
                    pcm[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
                }
            }
            if (file_) {
                fwrite(pcm.data(), 6, toRead, file_);
                dataBytes_.fetch_add(toRead * 6, std::memory_order_relaxed);
            }
        }
    }

    FILE* file_ = nullptr;
    StereoRingBuffer ring_{65536};
    std::atomic<bool> active_{false};
    std::atomic<bool> stopFlag_{false};
    std::atomic<uint64_t> dataBytes_{0};
    std::thread writerThread_;
};

class FrameCapturer {
public:
    ~FrameCapturer() { Reset(); }

    void Reset() {
        dupl_.Reset();
        duplMon_ = nullptr;
        cachedTex_.Reset();
        uploadTex_.Reset();
        uploadW_ = uploadH_ = 0;
        prevRt_.Reset(); prevRtv_.Reset(); prevStaging_.Reset();
        prevW_ = prevH_ = 0; prevFmt_ = DXGI_FORMAT_UNKNOWN;
        encRt_.Reset(); encRtv_.Reset(); encStaging_.Reset();
        encW_ = encH_ = 0; encFmt_ = DXGI_FORMAT_UNKNOWN;
        vs_.Reset(); ps_.Reset(); sampler_.Reset(); cb_.Reset();
        ctx_.Reset(); dev_.Reset();
        d3dInitTried_ = false;

        if (winDib_) { DeleteObject(winDib_); winDib_ = nullptr; winBits_ = nullptr; }
        if (winDc_) { DeleteDC(winDc_); winDc_ = nullptr; }
        winW_ = winH_ = 0;
        if (bgBrush_) { DeleteObject(bgBrush_); bgBrush_ = nullptr; }
        cachedSrc_.clear();
    }

    static bool ResolveSourceRect(int32_t mode, uint64_t targetHandle, RECT& outRect) {
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        if (mode == 2 && targetHandle != 0) {
            HWND hwnd = reinterpret_cast<HWND>(targetHandle);
            if (IsWindow(hwnd)) {
                if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &outRect, sizeof(outRect))) ||
                    GetWindowRect(hwnd, &outRect)) {
                    if (outRect.right > outRect.left && outRect.bottom > outRect.top) return true;
                }
            }
        }
        HMONITOR hMon = (mode == 1 && targetHandle != 0)
            ? reinterpret_cast<HMONITOR>(targetHandle)
            : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(hMon, &mi)) {
            outRect = mi.rcMonitor;
            return true;
        }
        outRect = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        return (outRect.right > 0 && outRect.bottom > 0);
    }

    // Fast GPU DXGI Desktop Duplication + D3D11 Bilinear Scaler (with GDI fallback for occluded windows).
    // When wantRgba == true, outputs R8G8B8A8 directly on GPU for zero-copy WebView2 canvas preview.
    bool Capture(int32_t mode, uint64_t targetHandle, int dstW, int dstH, bool wantRgba,
                 const uint8_t*& outPtr, int& outStride) {
        if (dstW <= 0 || dstH <= 0) return false;
        outPtr = nullptr;
        outStride = dstW * 4;

        HMONITOR targetMon = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
        RECT cropMonRect{};
        bool useWindowGdi = false;
        HWND hwnd = nullptr;

        if (mode == 2 && targetHandle != 0) {
            hwnd = reinterpret_cast<HWND>(targetHandle);
            if (!IsWindow(hwnd) || IsIconic(hwnd)) return false;
            targetMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            if (!IsWindowUnoccludedOnDesktop(hwnd)) {
                useWindowGdi = true;
            }
        } else if (mode == 1 && targetHandle != 0) {
            targetMon = reinterpret_cast<HMONITOR>(targetHandle);
        }

        if (EnsureD3D(targetMon)) {
            ComPtr<ID3D11ShaderResourceView> srcSrv;
            float u0 = 0.0f, v0 = 0.0f, uSpan = 1.0f, vSpan = 1.0f;
            int monW = 1, monH = 1;
            RECT monRect{};
            GetMonitorRect(targetMon, monRect);
            monW = std::max(1, static_cast<int>(monRect.right - monRect.left));
            monH = std::max(1, static_cast<int>(monRect.bottom - monRect.top));

            if (!useWindowGdi && AcquireDesktopSrv(targetMon, srcSrv)) {
                if (hwnd) {
                    RECT wr{};
                    if (ResolveSourceRect(2, targetHandle, wr)) {
                        int cl = std::max(monRect.left, wr.left);
                        int ct = std::max(monRect.top, wr.top);
                        int cr = std::min(monRect.right, wr.right);
                        int cb = std::min(monRect.bottom, wr.bottom);
                        if (cr > cl + 8 && cb > ct + 8) {
                            u0 = static_cast<float>(cl - monRect.left) / monW;
                            v0 = static_cast<float>(ct - monRect.top) / monH;
                            uSpan = static_cast<float>(cr - cl) / monW;
                            vSpan = static_cast<float>(cb - ct) / monH;
                        } else {
                            useWindowGdi = true;
                        }
                    }
                }
            } else {
                useWindowGdi = true;
            }

            if (useWindowGdi && hwnd) {
                int gw = 0, gh = 0;
                if (CaptureWindowToD3DSrv(hwnd, gw, gh, srcSrv)) {
                    u0 = 0.0f; v0 = 0.0f; uSpan = 1.0f; vSpan = 1.0f;
                } else {
                    srcSrv.Reset();
                }
            }

            if (srcSrv) {
                if (RenderScaledAndReadback(srcSrv.Get(), u0, v0, uSpan, vSpan, dstW, dstH, wantRgba, outPtr, outStride)) {
                    return true;
                }
            }
        }

        // Fallback pure GDI path (should rarely trigger)
        return CaptureGdiFallback(mode, targetHandle, dstW, dstH, wantRgba, outPtr, outStride);
    }

private:
    struct alignas(16) VsConst {
        float u0, v0, uSpan, vSpan;
        float texelX, texelY, sharpAmt, pad;
    };

    static void GetMonitorRect(HMONITOR hMon, RECT& outR) {
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(hMon, &mi)) outR = mi.rcMonitor;
        else outR = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    }

    static bool IsWindowUnoccludedOnDesktop(HWND hwnd) {
        if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
        if (GetForegroundWindow() == hwnd) return true;
        RECT r{};
        if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) &&
            !GetWindowRect(hwnd, &r)) return false;
        int w = r.right - r.left, h = r.bottom - r.top;
        if (w < 20 || h < 20) return false;
        POINT pts[5] = {
            {r.left + w / 2, r.top + h / 2},
            {r.left + 12, r.top + 12},
            {r.right - 12, r.top + 12},
            {r.left + 12, r.bottom - 12},
            {r.right - 12, r.bottom - 12}
        };
        for (const auto& pt : pts) {
            HWND hit = WindowFromPoint(pt);
            if (!hit) return false;
            if (GetAncestor(hit, GA_ROOT) != hwnd) return false;
        }
        return true;
    }

    bool EnsureD3D(HMONITOR hMon) {
        if (dev_ && duplMon_ == hMon && dupl_) return true;
        if (dupl_ && duplMon_ != hMon) {
            dupl_.Reset();
            cachedTex_.Reset();
        }
        if (!dev_) {
            if (d3dInitTried_) return false;
            d3dInitTried_ = true;

            ComPtr<IDXGIFactory1> fac;
            if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(fac.GetAddressOf())))) return false;

            ComPtr<IDXGIAdapter1> chosenAdapter;
            UINT ai = 0;
            ComPtr<IDXGIAdapter1> ad;
            while (fac->EnumAdapters1(ai++, &ad) != DXGI_ERROR_NOT_FOUND) {
                UINT oi = 0;
                ComPtr<IDXGIOutput> out;
                while (ad->EnumOutputs(oi++, &out) != DXGI_ERROR_NOT_FOUND) {
                    DXGI_OUTPUT_DESC od{};
                    if (SUCCEEDED(out->GetDesc(&od)) && od.Monitor == hMon) {
                        chosenAdapter = ad;
                        break;
                    }
                    out.Reset();
                }
                if (chosenAdapter) break;
                ad.Reset();
            }

            D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
            HRESULT hr = D3D11CreateDevice(
                chosenAdapter.Get(),
                chosenAdapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                &dev_, &fl, &ctx_);
            if (FAILED(hr) || !dev_ || !ctx_) return false;

            if (!CompileShaders()) { dev_.Reset(); ctx_.Reset(); return false; }
        }

        // Create duplication for target monitor
        ComPtr<IDXGIDevice> dxgiDev;
        ComPtr<IDXGIAdapter> ad;
        if (SUCCEEDED(dev_.As(&dxgiDev)) && SUCCEEDED(dxgiDev->GetAdapter(&ad))) {
            UINT oi = 0;
            ComPtr<IDXGIOutput> out;
            while (ad->EnumOutputs(oi++, &out) != DXGI_ERROR_NOT_FOUND) {
                DXGI_OUTPUT_DESC od{};
                if (SUCCEEDED(out->GetDesc(&od)) && od.Monitor == hMon) {
                    ComPtr<IDXGIOutput1> out1;
                    if (SUCCEEDED(out.As(&out1)) && out1) {
                        if (SUCCEEDED(out1->DuplicateOutput(dev_.Get(), &dupl_))) {
                            duplMon_ = hMon;
                        }
                    }
                    break;
                }
                out.Reset();
            }
        }
        return true;
    }

    bool CompileShaders() {
        static const char* kVsSrc = R"(
            cbuffer UvCb : register(b0) { float4 uvRect; };
            struct VsOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
            VsOut main(uint id : SV_VertexID) {
                VsOut o;
                float2 p = float2((id << 1) & 2, id & 2);
                o.pos = float4(p * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
                o.uv = uvRect.xy + p * uvRect.zw;
                return o;
            }
        )";
        static const char* kPsSrc = R"(
            cbuffer UvCb : register(b0) { float4 uvRect; float4 sharpParams; };
            Texture2D srcTex : register(t0);
            SamplerState linSamp : register(s0);
            float4 CatmullRomW(float x) {
                float x2 = x * x, x3 = x2 * x;
                return float4(
                    -0.5 * x3 + x2 - 0.5 * x,
                     1.5 * x3 - 2.5 * x2 + 1.0,
                    -1.5 * x3 + 2.0 * x2 + 0.5 * x,
                     0.5 * x3 - 0.5 * x2
                );
            }
            float4 main(float4 pos : SV_POSITION, float2 uv : TEXCOORD0) : SV_Target {
                float2 tx = sharpParams.xy;
                float sharp = sharpParams.z;
                if (sharp <= 0.001) {
                    return float4(srcTex.Sample(linSamp, uv).rgb, 1.0);
                }
                float2 texSize = 1.0 / max(tx, float2(1e-5, 1e-5));
                float2 tc = uv * texSize - 0.5;
                float2 f = frac(tc);
                float2 base = (floor(tc) + 0.5) * tx;
                float4 wx = CatmullRomW(f.x);
                float4 wy = CatmullRomW(f.y);
                float3 acc = float3(0.0, 0.0, 0.0);
                [unroll] for (int j = -1; j <= 2; ++j) {
                    float3 rowCol = float3(0.0, 0.0, 0.0);
                    float yOff = (float)j * tx.y;
                    [unroll] for (int i = -1; i <= 2; ++i) {
                        float3 sCol = srcTex.SampleLevel(linSamp, base + float2((float)i * tx.x, yOff), 0).rgb;
                        rowCol += sCol * wx[i + 1];
                    }
                    acc += rowCol * wy[j + 1];
                }
                float3 n  = srcTex.SampleLevel(linSamp, uv + float2(0.0, -tx.y), 0).rgb;
                float3 so = srcTex.SampleLevel(linSamp, uv + float2(0.0,  tx.y), 0).rgb;
                float3 w  = srcTex.SampleLevel(linSamp, uv + float2(-tx.x, 0.0), 0).rgb;
                float3 e  = srcTex.SampleLevel(linSamp, uv + float2( tx.x, 0.0), 0).rgb;
                float3 c  = clamp(acc, 0.0, 1.0);
                float3 blur = 0.25 * (n + so + w + e);
                c = clamp(c + (c - blur) * (sharp * 0.45), 0.0, 1.0);
                return float4(c, 1.0);
            }
        )";

        ComPtr<ID3DBlob> vsBlob, psBlob;
        if (FAILED(D3DCompile(kVsSrc, std::strlen(kVsSrc), nullptr, nullptr, nullptr, "main", "vs_4_0", 0, 0, &vsBlob, nullptr))) return false;
        if (FAILED(D3DCompile(kPsSrc, std::strlen(kPsSrc), nullptr, nullptr, nullptr, "main", "ps_4_0", 0, 0, &psBlob, nullptr))) return false;
        if (FAILED(dev_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs_))) return false;
        if (FAILED(dev_->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps_))) return false;

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_ANISOTROPIC;
        sd.MaxAnisotropy = 16;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(dev_->CreateSamplerState(&sd, &sampler_))) return false;

        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(VsConst);
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        return SUCCEEDED(dev_->CreateBuffer(&bd, nullptr, &cb_));
    }

    bool AcquireDesktopSrv(HMONITOR targetMon, ComPtr<ID3D11ShaderResourceView>& outSrv) {
        if (!dupl_) return false;
        DXGI_OUTDUPL_FRAME_INFO fi{};
        ComPtr<IDXGIResource> res;
        UINT timeoutMs = cachedTex_ ? 0u : 50u;
        HRESULT hr = dupl_->AcquireNextFrame(timeoutMs, &fi, &res);
        if (hr == DXGI_ERROR_ACCESS_LOST) {
            dupl_.Reset();
            cachedTex_.Reset();
            EnsureD3D(targetMon);
            if (!dupl_) return false;
            hr = dupl_->AcquireNextFrame(50u, &fi, &res);
        }
        if (SUCCEEDED(hr) && res) {
            ComPtr<ID3D11Texture2D> deskTex;
            if (SUCCEEDED(res.As(&deskTex)) && deskTex) {
                D3D11_TEXTURE2D_DESC td{};
                deskTex->GetDesc(&td);
                if (!cachedTex_ || cachedW_ != static_cast<int>(td.Width) || cachedH_ != static_cast<int>(td.Height)) {
                    td.Usage = D3D11_USAGE_DEFAULT;
                    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                    td.CPUAccessFlags = 0;
                    td.MiscFlags = 0;
                    cachedTex_.Reset();
                    if (SUCCEEDED(dev_->CreateTexture2D(&td, nullptr, &cachedTex_))) {
                        cachedW_ = static_cast<int>(td.Width);
                        cachedH_ = static_cast<int>(td.Height);
                    }
                }
                if (cachedTex_) ctx_->CopyResource(cachedTex_.Get(), deskTex.Get());
            }
            dupl_->ReleaseFrame();
        } else if (hr != DXGI_ERROR_WAIT_TIMEOUT) {
            return false;
        }

        if (!cachedTex_) return false;
        return SUCCEEDED(dev_->CreateShaderResourceView(cachedTex_.Get(), nullptr, &outSrv));
    }

    bool CaptureWindowToD3DSrv(HWND hwnd, int& outW, int& outH, ComPtr<ID3D11ShaderResourceView>& outSrv) {
        RECT wr{};
        if (!GetWindowRect(hwnd, &wr)) return false;
        int sw = wr.right - wr.left, sh = wr.bottom - wr.top;
        if (sw < 16 || sh < 16) return false;

        HDC scrDc = GetDC(nullptr);
        if (!scrDc) return false;
        bool okDc = EnsureWinDib(scrDc, sw, sh);
        ReleaseDC(nullptr, scrDc);
        if (!okDc) return false;

        BOOL ok = PrintWindow(hwnd, winDc_, PW_RENDERFULLCONTENT);
        if (!ok) return false;

        if (!uploadTex_ || uploadW_ != sw || uploadH_ != sh) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = static_cast<UINT>(sw);
            td.Height = static_cast<UINT>(sh);
            td.MipLevels = 1; td.ArraySize = 1;
            td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            uploadTex_.Reset();
            if (FAILED(dev_->CreateTexture2D(&td, nullptr, &uploadTex_))) return false;
            uploadW_ = sw; uploadH_ = sh;
        }

        ctx_->UpdateSubresource(uploadTex_.Get(), 0, nullptr, winBits_, static_cast<UINT>(sw * 4), 0);
        outW = sw; outH = sh;
        return SUCCEEDED(dev_->CreateShaderResourceView(uploadTex_.Get(), nullptr, &outSrv));
    }

    bool EnsureRenderSlot(bool isPrev, int w, int h, DXGI_FORMAT fmt) {
        auto& rt = isPrev ? prevRt_ : encRt_;
        auto& rtv = isPrev ? prevRtv_ : encRtv_;
        auto& stg = isPrev ? prevStaging_ : encStaging_;
        int& rw = isPrev ? prevW_ : encW_;
        int& rh = isPrev ? prevH_ : encH_;
        DXGI_FORMAT& rf = isPrev ? prevFmt_ : encFmt_;

        if (rt && rw == w && rh == h && rf == fmt) return true;
        rt.Reset(); rtv.Reset(); stg.Reset();

        D3D11_TEXTURE2D_DESC td{};
        td.Width = static_cast<UINT>(w);
        td.Height = static_cast<UINT>(h);
        td.MipLevels = 1; td.ArraySize = 1;
        td.Format = fmt;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &rt))) return false;
        if (FAILED(dev_->CreateRenderTargetView(rt.Get(), nullptr, &rtv))) return false;

        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &stg))) return false;

        rw = w; rh = h; rf = fmt;
        return true;
    }

    bool RenderScaledAndReadback(ID3D11ShaderResourceView* srcSrv, float u0, float v0, float uSpan, float vSpan,
                                 int dstW, int dstH, bool wantRgba, const uint8_t*& outPtr, int& outStride) {
        bool isPrev = wantRgba || (dstW <= 680 && dstH <= 400);
        DXGI_FORMAT fmt = wantRgba ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
        if (!EnsureRenderSlot(isPrev, dstW, dstH, fmt)) return false;

        auto& rt = isPrev ? prevRt_ : encRt_;
        auto& rtv = isPrev ? prevRtv_ : encRtv_;
        auto& stg = isPrev ? prevStaging_ : encStaging_;

        float texelX = 1.0f / std::max(1, dstW), texelY = 1.0f / std::max(1, dstH), sharpAmt = 0.22f;
        ComPtr<ID3D11Resource> res;
        srcSrv->GetResource(&res);
        ComPtr<ID3D11Texture2D> tex2d;
        if (res && SUCCEEDED(res.As(&tex2d)) && tex2d) {
            D3D11_TEXTURE2D_DESC td{};
            tex2d->GetDesc(&td);
            if (td.Width > 0 && td.Height > 0) {
                texelX = 1.0f / static_cast<float>(td.Width);
                texelY = 1.0f / static_cast<float>(td.Height);
                float cropW = td.Width * uSpan;
                float cropH = td.Height * vSpan;
                bool exact1to1 = (std::abs(dstW - cropW) < 1.5f && std::abs(dstH - cropH) < 1.5f);
                sharpAmt = exact1to1 ? 0.0f : ((dstW > cropW * 1.02f || dstH > cropH * 1.02f) ? 0.72f : 0.35f);
            }
        }

        VsConst cb{u0, v0, uSpan, vSpan, texelX, texelY, sharpAmt, 0.0f};
        ctx_->UpdateSubresource(cb_.Get(), 0, nullptr, &cb, 0, 0);

        D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(dstW), static_cast<float>(dstH), 0.0f, 1.0f};
        ctx_->RSSetViewports(1, &vp);
        ID3D11RenderTargetView* rtvs[1] = {rtv.Get()};
        ctx_->OMSetRenderTargets(1, rtvs, nullptr);
        ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx_->IASetInputLayout(nullptr);
        ctx_->VSSetShader(vs_.Get(), nullptr, 0);
        ctx_->VSSetConstantBuffers(0, 1, cb_.GetAddressOf());
        ctx_->PSSetShader(ps_.Get(), nullptr, 0);
        ctx_->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
        ctx_->PSSetShaderResources(0, 1, &srcSrv);
        ctx_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
        ctx_->Draw(3, 0);

        ID3D11ShaderResourceView* nullSrv[1] = {nullptr};
        ctx_->PSSetShaderResources(0, 1, nullSrv);

        ctx_->CopyResource(stg.Get(), rt.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx_->Map(stg.Get(), 0, D3D11_MAP_READ, 0, &mapped)) || !mapped.pData) return false;

        const size_t rowBytes = static_cast<size_t>(dstW) * 4;
        cachedSrc_.resize(rowBytes * dstH);
        const uint8_t* srcRow = static_cast<const uint8_t*>(mapped.pData);
        if (mapped.RowPitch == rowBytes) {
            std::memcpy(cachedSrc_.data(), srcRow, rowBytes * dstH);
        } else {
            for (int y = 0; y < dstH; ++y) {
                std::memcpy(cachedSrc_.data() + static_cast<size_t>(y) * rowBytes, srcRow + static_cast<size_t>(y) * mapped.RowPitch, rowBytes);
            }
        }
        ctx_->Unmap(stg.Get(), 0);

        outPtr = cachedSrc_.data();
        outStride = dstW * 4;
        return true;
    }

    bool EnsureWinDib(HDC refDc, int w, int h) {
        if (winDib_ && winW_ == w && winH_ == h) return true;
        if (winDib_) { DeleteObject(winDib_); winDib_ = nullptr; winBits_ = nullptr; }
        if (!winDc_) winDc_ = CreateCompatibleDC(refDc);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        winDib_ = CreateDIBSection(winDc_, &bmi, DIB_RGB_COLORS, &winBits_, nullptr, 0);
        if (!winDib_ || !winBits_) return false;
        SelectObject(winDc_, winDib_);
        winW_ = w; winH_ = h;
        return true;
    }

    bool CaptureGdiFallback(int32_t mode, uint64_t targetHandle, int dstW, int dstH, bool wantRgba,
                            const uint8_t*& outPtr, int& outStride) {
        HDC scrDc = GetDC(nullptr);
        if (!scrDc) return false;
        if (!EnsureWinDib(scrDc, dstW, dstH)) { ReleaseDC(nullptr, scrDc); return false; }

        if (!bgBrush_) bgBrush_ = CreateSolidBrush(RGB(7, 9, 16));
        RECT dstR{0, 0, dstW, dstH};
        FillRect(winDc_, &dstR, bgBrush_);

        RECT mr{};
        ResolveSourceRect(mode, targetHandle, mr);
        int sw = std::max(2, static_cast<int>(mr.right - mr.left));
        int sh = std::max(2, static_cast<int>(mr.bottom - mr.top));
        SetStretchBltMode(winDc_, HALFTONE);
        SetBrushOrgEx(winDc_, 0, 0, nullptr);
        BOOL ok = StretchBlt(winDc_, 0, 0, dstW, dstH, scrDc, mr.left, mr.top, sw, sh, SRCCOPY | CAPTUREBLT);
        ReleaseDC(nullptr, scrDc);
        if (!ok || !winBits_) return false;

        const size_t pxCount = static_cast<size_t>(dstW) * dstH;
        cachedSrc_.resize(pxCount * 4);
        const uint8_t* s = static_cast<const uint8_t*>(winBits_);
        uint8_t* d = cachedSrc_.data();
        if (wantRgba) {
            for (size_t i = 0; i < pxCount; ++i) {
                d[i * 4 + 0] = s[i * 4 + 2];
                d[i * 4 + 1] = s[i * 4 + 1];
                d[i * 4 + 2] = s[i * 4 + 0];
                d[i * 4 + 3] = 255;
            }
        } else {
            std::memcpy(d, s, pxCount * 4);
        }
        outPtr = cachedSrc_.data();
        outStride = dstW * 4;
        return true;
    }

    bool d3dInitTried_ = false;
    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<IDXGIOutputDuplication> dupl_;
    HMONITOR duplMon_ = nullptr;
    ComPtr<ID3D11Texture2D> cachedTex_;
    int cachedW_ = 0, cachedH_ = 0;
    ComPtr<ID3D11Texture2D> uploadTex_;
    int uploadW_ = 0, uploadH_ = 0;

    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11Buffer> cb_;

    ComPtr<ID3D11Texture2D> prevRt_, prevStaging_;
    ComPtr<ID3D11RenderTargetView> prevRtv_;
    int prevW_ = 0, prevH_ = 0;
    DXGI_FORMAT prevFmt_ = DXGI_FORMAT_UNKNOWN;

    ComPtr<ID3D11Texture2D> encRt_, encStaging_;
    ComPtr<ID3D11RenderTargetView> encRtv_;
    int encW_ = 0, encH_ = 0;
    DXGI_FORMAT encFmt_ = DXGI_FORMAT_UNKNOWN;

    HDC winDc_ = nullptr;
    HBITMAP winDib_ = nullptr;
    void* winBits_ = nullptr;
    int winW_ = 0, winH_ = 0;
    HBRUSH bgBrush_ = nullptr;
    std::vector<uint8_t> cachedSrc_;
};

class Mp4Recorder {
public:
    bool Start(const wchar_t* filePath, const FmVideoRecConfig& cfg) {
        Stop();
        if (!filePath || !*filePath) return false;

        RECT srcRect{};
        FrameCapturer::ResolveSourceRect(cfg.mode, cfg.targetHandle, srcRect);
        int rawW = std::max(64, static_cast<int>(srcRect.right - srcRect.left));
        int rawH = std::max(64, static_cast<int>(srcRect.bottom - srcRect.top));

        int w = (cfg.targetWidth > 0) ? cfg.targetWidth : rawW;
        int h = (cfg.targetHeight > 0) ? cfg.targetHeight : rawH;
        encW_ = std::max(64, (w + 1) & ~1);
        encH_ = std::max(64, (h + 1) & ~1);
        fps_ = std::clamp(cfg.fps, 15, 60);
        vBitrateBps_ = static_cast<uint64_t>(std::clamp(cfg.videoBitrateKbps, 1000, 250000)) * 1000ULL;
        aBitrateBps_ = std::clamp(cfg.audioBitrateKbps, 96, 320) * 1000;
        cfg_ = cfg;
        path_ = filePath;

        audioRing_.Clear();
        secondsWritten_.store(0.0);
        bytesWritten_.store(0);
        actualFps_.store(0.0);
        droppedFrames_.store(0);
        stopFlag_.store(false);
        startReady_.store(false);
        startSuccess_.store(false);

        active_.store(true);
        thread_ = std::thread([this]() { RunEncoder(); });
        while (!startReady_.load()) Sleep(5);
        if (!startSuccess_.load()) {
            Stop();
            return false;
        }
        return true;
    }

    void Stop() {
        if (!active_.load() && !thread_.joinable()) return;
        stopFlag_.store(true);
        if (thread_.joinable()) thread_.join();
        active_.store(false);
    }

    void PushStereo(const float* stereoFrames, size_t frames) {
        if (!active_.load(std::memory_order_relaxed) || frames == 0) return;
        audioRing_.Write(stereoFrames, frames);
    }

    bool CopyLatestPreview(int maxW, int maxH, uint8_t* dstBgra, int& outW, int& outH) {
        std::lock_guard<std::mutex> lk(previewMutex_);
        if (previewBgra_.empty() || previewW_ <= 0 || previewH_ <= 0) return false;
        outW = previewW_;
        outH = previewH_;
        std::memcpy(dstBgra, previewBgra_.data(), static_cast<size_t>(previewW_) * previewH_ * 4);
        return true;
    }

    bool IsActive() const { return active_.load(std::memory_order_relaxed); }
    double SecondsWritten() const { return secondsWritten_.load(std::memory_order_relaxed); }
    uint64_t BytesWritten() const { return bytesWritten_.load(std::memory_order_relaxed); }
    double ActualFps() const { return actualFps_.load(std::memory_order_relaxed); }
    uint64_t DroppedFrames() const { return droppedFrames_.load(std::memory_order_relaxed); }

private:
    void RunEncoder() {
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        ScopedCom com(COINIT_MULTITHREADED);
        bool mfOk = SUCCEEDED(MFStartup(MF_VERSION));
        if (!mfOk) {
            startReady_.store(true);
            return;
        }

        ComPtr<IMFAttributes> attrs;
        MFCreateAttributes(&attrs, 2);
        if (attrs) {
            attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
            attrs->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
        }

        ComPtr<IMFSinkWriter> writer;
        DWORD videoStream = 0, audioStream = 0;
        HRESULT hr = MFCreateSinkWriterFromURL(path_.c_str(), nullptr, attrs.Get(), &writer);

        if (SUCCEEDED(hr) && writer) {
            ComPtr<IMFMediaType> vOut;
            hr = MFCreateMediaType(&vOut);
            if (SUCCEEDED(hr)) {
                vOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                vOut->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
                vOut->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
                vOut->SetUINT32(MF_MT_MPEG2_LEVEL, eAVEncH264VLevel5_2);
                vOut->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>(std::min<uint64_t>(250000000ULL, vBitrateBps_)));
                vOut->SetUINT32(MF_MT_MAX_KEYFRAME_SPACING, static_cast<UINT32>(std::max(15, fps_ / 2)));
                vOut->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
                vOut->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
                vOut->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
                vOut->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
                vOut->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_0_255);
                MFSetAttributeSize(vOut.Get(), MF_MT_FRAME_SIZE, encW_, encH_);
                MFSetAttributeRatio(vOut.Get(), MF_MT_FRAME_RATE, fps_, 1);
                MFSetAttributeRatio(vOut.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
                hr = writer->AddStream(vOut.Get(), &videoStream);
            }
            if (SUCCEEDED(hr)) {
                ComPtr<IMFMediaType> vIn;
                hr = MFCreateMediaType(&vIn);
                if (SUCCEEDED(hr)) {
                    vIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                    vIn->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
                    vIn->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
                    vIn->SetUINT32(MF_MT_DEFAULT_STRIDE, static_cast<UINT32>(encW_));
                    vIn->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
                    vIn->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
                    vIn->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
                    vIn->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_0_255);
                    MFSetAttributeSize(vIn.Get(), MF_MT_FRAME_SIZE, encW_, encH_);
                    MFSetAttributeRatio(vIn.Get(), MF_MT_FRAME_RATE, fps_, 1);
                    MFSetAttributeRatio(vIn.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
                    hr = writer->SetInputMediaType(videoStream, vIn.Get(), nullptr);
                }
            }
            auto applyCodecProps = [&]() {
                ComPtr<ICodecAPI> codecApi;
                if (SUCCEEDED(writer->GetServiceForStream(videoStream, GUID_NULL, IID_PPV_ARGS(&codecApi))) && codecApi) {
                    VARIANT v{};
                    v.vt = VT_UI4; v.ulVal = eAVEncCommonRateControlMode_PeakConstrainedVBR;
                    codecApi->SetValue(&CODECAPI_AVEncCommonRateControlMode, &v);

                    v.vt = VT_UI4; v.ulVal = static_cast<ULONG>(std::min<uint64_t>(250000000ULL, vBitrateBps_));
                    codecApi->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);

                    v.vt = VT_UI4; v.ulVal = static_cast<ULONG>(std::min<uint64_t>(300000000ULL, vBitrateBps_ * 3 / 2));
                    codecApi->SetValue(&CODECAPI_AVEncCommonMaxBitRate, &v);

                    v.vt = VT_UI4; v.ulVal = 100;
                    codecApi->SetValue(&CODECAPI_AVEncCommonQuality, &v);

                    v.vt = VT_UI4; v.ulVal = 100;
                    codecApi->SetValue(&CODECAPI_AVEncCommonQualityVsSpeed, &v);

                    v.vt = VT_UI4; v.ulVal = static_cast<ULONG>(std::max(15, fps_ / 2));
                    codecApi->SetValue(&CODECAPI_AVEncMPVGOPSize, &v);

                    ULONG maxQp = (vBitrateBps_ >= 160000000ULL) ? 12 :
                                  (vBitrateBps_ >= 120000000ULL) ? 14 :
                                  (vBitrateBps_ >= 80000000ULL)  ? 16 :
                                  (vBitrateBps_ >= 40000000ULL)  ? 19 :
                                  (vBitrateBps_ >= 25000000ULL)  ? 22 : 26;
                    v.vt = VT_UI4; v.ulVal = 4;
                    codecApi->SetValue(&CODECAPI_AVEncVideoMinQP, &v);
                    v.vt = VT_UI4; v.ulVal = maxQp;
                    codecApi->SetValue(&CODECAPI_AVEncVideoMaxQP, &v);

                    v.vt = VT_BOOL; v.boolVal = VARIANT_TRUE;
                    codecApi->SetValue(&CODECAPI_AVEncH264CABACEnable, &v);
                }
            };
            if (SUCCEEDED(hr)) {
                applyCodecProps();
            }
            if (SUCCEEDED(hr)) {
                ComPtr<IMFMediaType> aOut;
                hr = MFCreateMediaType(&aOut);
                if (SUCCEEDED(hr)) {
                    aOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                    aOut->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
                    aOut->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                    aOut->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, ENGINE_SAMPLE_RATE);
                    aOut->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
                    aOut->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, static_cast<UINT32>(aBitrateBps_ / 8));
                    hr = writer->AddStream(aOut.Get(), &audioStream);
                }
            }
            if (SUCCEEDED(hr)) {
                ComPtr<IMFMediaType> aIn;
                hr = MFCreateMediaType(&aIn);
                if (SUCCEEDED(hr)) {
                    aIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                    aIn->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
                    aIn->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                    aIn->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, ENGINE_SAMPLE_RATE);
                    aIn->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
                    aIn->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
                    aIn->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, ENGINE_SAMPLE_RATE * 4);
                    hr = writer->SetInputMediaType(audioStream, aIn.Get(), nullptr);
                }
            }
            if (SUCCEEDED(hr)) {
                hr = writer->BeginWriting();
                if (SUCCEEDED(hr)) applyCodecProps();
            }
        }

        if (FAILED(hr) || !writer) {
            startSuccess_.store(false);
            startReady_.store(true);
            MFShutdown();
            return;
        }

        startSuccess_.store(true);
        startReady_.store(true);

        FrameCapturer capturer;
        LARGE_INTEGER freq{}, tStart{}, tNow{};
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&tStart);

        const LONGLONG frameDurHns = 10000000LL / fps_;
        LONGLONG nextFrameHns = 0;
        uint64_t videoFramesSent = 0;
        uint64_t audioSamplesSent = 0;

        constexpr size_t ACHUNK = 960;
        std::vector<float> fAudio(ACHUNK * 2);
        std::vector<int16_t> iAudio(ACHUNK * 2);

        const size_t nv12Bytes = static_cast<size_t>(encW_) * encH_ * 3 / 2;
        uint32_t sizeCheckCounter = 0;

        // Reusable 3-worker stripe pool (eliminates 180 thread spawns/sec while keeping 1440p60 NV12 conversion ~2.5ms)
        struct ConvJob {
            const uint8_t* raw = nullptr;
            int stride = 0;
            uint8_t* yPlane = nullptr;
            uint8_t* uvPlane = nullptr;
            int encW = 0, encH = 0;
            std::mutex mtx;
            std::condition_variable cvStart;
            std::condition_variable cvDone;
            uint64_t gen = 0;
            int doneCount = 0;
            bool exit = false;
        } cjob;
        cjob.encW = encW_;
        cjob.encH = encH_;

        auto convBandFn = [](const uint8_t* raw, int stride, uint8_t* yPlane, uint8_t* uvPlane, int w, int yStart, int yEnd) {
            auto clampByte = [](int v) -> uint8_t {
                return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
            };
            for (int y = yStart; y < yEnd; y += 2) {
                const uint8_t* s0 = raw + static_cast<size_t>(y) * stride;
                const uint8_t* s1 = raw + static_cast<size_t>(y + 1) * stride;
                uint8_t* yd0 = yPlane + static_cast<size_t>(y) * w;
                uint8_t* yd1 = yPlane + static_cast<size_t>(y + 1) * w;
                uint8_t* uvd = uvPlane + static_cast<size_t>(y / 2) * w;
                for (int x = 0; x < w; x += 2) {
                    const uint8_t* p00 = s0 + x * 4;
                    const uint8_t* p01 = p00 + 4;
                    const uint8_t* p10 = s1 + x * 4;
                    const uint8_t* p11 = p10 + 4;
                    int r00 = p00[2], g00 = p00[1], b00 = p00[0];
                    int r01 = p01[2], g01 = p01[1], b01 = p01[0];
                    int r10 = p10[2], g10 = p10[1], b10 = p10[0];
                    int r11 = p11[2], g11 = p11[1], b11 = p11[0];

                    // Full-range BT.709 (0..255) for deep blacks & exact desktop contrast
                    yd0[x]     = clampByte((54 * r00 + 183 * g00 + 19 * b00 + 128) >> 8);
                    yd0[x + 1] = clampByte((54 * r01 + 183 * g01 + 19 * b01 + 128) >> 8);
                    yd1[x]     = clampByte((54 * r10 + 183 * g10 + 19 * b10 + 128) >> 8);
                    yd1[x + 1] = clampByte((54 * r11 + 183 * g11 + 19 * b11 + 128) >> 8);

                    int rAvg = (r00 + r01 + r10 + r11 + 2) >> 2;
                    int gAvg = (g00 + g01 + g10 + g11 + 2) >> 2;
                    int bAvg = (b00 + b01 + b10 + b11 + 2) >> 2;
                    uvd[x]     = clampByte(((-29 * rAvg - 99 * gAvg + 128 * bAvg + 128) >> 8) + 128);
                    uvd[x + 1] = clampByte(((128 * rAvg - 116 * gAvg - 12 * bAvg + 128) >> 8) + 128);
                }
            }
        };

        int halfY = (encH_ / 2) & ~1;
        int q1 = (halfY / 2) & ~1;
        int q3 = ((halfY + encH_) / 2) & ~1;
        int yRanges[4][2] = { {0, q1}, {q1, halfY}, {halfY, q3}, {q3, encH_} };
        std::thread workers[3];
        for (int wi = 0; wi < 3; ++wi) {
            workers[wi] = std::thread([&, wi]() {
                uint64_t seen = 0;
                for (;;) {
                    std::unique_lock<std::mutex> lk(cjob.mtx);
                    cjob.cvStart.wait(lk, [&]() { return cjob.exit || cjob.gen != seen; });
                    if (cjob.exit) return;
                    seen = cjob.gen;
                    const uint8_t* r = cjob.raw;
                    int st = cjob.stride;
                    uint8_t* yp = cjob.yPlane;
                    uint8_t* uvp = cjob.uvPlane;
                    lk.unlock();
                    convBandFn(r, st, yp, uvp, cjob.encW, yRanges[wi][0], yRanges[wi][1]);
                    lk.lock();
                    if (++cjob.doneCount == 3) cjob.cvDone.notify_one();
                }
            });
        }

        auto flushAudio = [&](bool drainAll) {
            while (audioRing_.AvailableRead() >= ACHUNK || (drainAll && audioRing_.AvailableRead() > 0)) {
                size_t n = std::min(audioRing_.AvailableRead(), ACHUNK);
                audioRing_.Read(fAudio.data(), n);
                for (size_t i = 0; i < n * 2; ++i) {
                    float v = std::clamp(fAudio[i], -1.0f, 1.0f);
                    iAudio[i] = static_cast<int16_t>(v * 32767.0f);
                }
                DWORD byteLen = static_cast<DWORD>(n * 4);
                ComPtr<IMFMediaBuffer> mbuf;
                if (SUCCEEDED(MFCreateMemoryBuffer(byteLen, &mbuf)) && mbuf) {
                    BYTE* pDst = nullptr;
                    if (SUCCEEDED(mbuf->Lock(&pDst, nullptr, nullptr)) && pDst) {
                        std::memcpy(pDst, iAudio.data(), byteLen);
                        mbuf->Unlock();
                        mbuf->SetCurrentLength(byteLen);
                        ComPtr<IMFSample> samp;
                        if (SUCCEEDED(MFCreateSample(&samp)) && samp) {
                            samp->AddBuffer(mbuf.Get());
                            LONGLONG pts = static_cast<LONGLONG>(audioSamplesSent * 10000000ULL / ENGINE_SAMPLE_RATE);
                            LONGLONG dur = static_cast<LONGLONG>(n * 10000000ULL / ENGINE_SAMPLE_RATE);
                            samp->SetSampleTime(pts);
                            samp->SetSampleDuration(dur);
                            writer->WriteSample(audioStream, samp.Get());
                        }
                    }
                }
                audioSamplesSent += n;
            }
        };

        while (!stopFlag_.load(std::memory_order_relaxed)) {
            flushAudio(false);

            QueryPerformanceCounter(&tNow);
            LONGLONG elapsedHns = (tNow.QuadPart - tStart.QuadPart) * 10000000LL / freq.QuadPart;

            if (elapsedHns >= nextFrameHns) {
                if (elapsedHns - nextFrameHns > frameDurHns * 2) {
                    uint64_t skipped = static_cast<uint64_t>((elapsedHns - nextFrameHns) / frameDurHns) - 1;
                    droppedFrames_.fetch_add(skipped, std::memory_order_relaxed);
                    nextFrameHns = elapsedHns;
                }

                const uint8_t* raw = nullptr;
                int stride = 0;
                if (capturer.Capture(cfg_.mode, cfg_.targetHandle, encW_, encH_, false, raw, stride)) {
                    ComPtr<IMFMediaBuffer> mbuf;
                    if (SUCCEEDED(MFCreateMemoryBuffer(static_cast<DWORD>(nv12Bytes), &mbuf)) && mbuf) {
                        BYTE* pDst = nullptr;
                        if (SUCCEEDED(mbuf->Lock(&pDst, nullptr, nullptr)) && pDst) {
                            {
                                std::lock_guard<std::mutex> lk(cjob.mtx);
                                cjob.raw = raw;
                                cjob.stride = stride;
                                cjob.yPlane = pDst;
                                cjob.uvPlane = pDst + static_cast<size_t>(encW_) * encH_;
                                cjob.doneCount = 0;
                                ++cjob.gen;
                            }
                            cjob.cvStart.notify_all();
                            convBandFn(raw, stride, pDst, pDst + static_cast<size_t>(encW_) * encH_, encW_, yRanges[3][0], yRanges[3][1]);
                            {
                                std::unique_lock<std::mutex> lk(cjob.mtx);
                                cjob.cvDone.wait(lk, [&]() { return cjob.doneCount == 3; });
                            }
                            mbuf->Unlock();
                            mbuf->SetCurrentLength(static_cast<DWORD>(nv12Bytes));
                            ComPtr<IMFSample> samp;
                            if (SUCCEEDED(MFCreateSample(&samp)) && samp) {
                                samp->AddBuffer(mbuf.Get());
                                samp->SetSampleTime(nextFrameHns);
                                samp->SetSampleDuration(frameDurHns);
                                writer->WriteSample(videoStream, samp.Get());
                            }
                        }
                    }

                    // Update crisp 640x360 RGBA preview buffer (~30 fps) for zero-copy WebView2 canvas
                    if ((videoFramesSent & 1) == 0) {
                        int pw = 640;
                        int ph = std::max(64, (encH_ * pw / encW_) & ~1);
                        if (ph > 360) { ph = 360; pw = std::max(64, (encW_ * ph / encH_) & ~1); }
                        std::lock_guard<std::mutex> lk(previewMutex_);
                        previewW_ = pw; previewH_ = ph;
                        previewBgra_.resize(static_cast<size_t>(pw) * ph * 4);
                        for (int y = 0; y < ph; ++y) {
                            int sy = (y * encH_) / ph;
                            const uint32_t* srow = reinterpret_cast<const uint32_t*>(raw + static_cast<size_t>(sy) * stride);
                            uint32_t* drow = reinterpret_cast<uint32_t*>(previewBgra_.data() + static_cast<size_t>(y) * pw * 4);
                            for (int x = 0; x < pw; ++x) {
                                uint32_t bgra = srow[(x * encW_) / pw];
                                drow[x] = (bgra & 0x0000FF00u) | ((bgra & 0x00FF0000u) >> 16) | ((bgra & 0x000000FFu) << 16) | 0xFF000000u;
                            }
                        }
                    }
                    ++videoFramesSent;
                }

                nextFrameHns += frameDurHns;
                double sec = static_cast<double>(elapsedHns) / 10000000.0;
                secondsWritten_.store(sec, std::memory_order_relaxed);
                if (sec > 0.25) actualFps_.store(static_cast<double>(videoFramesSent) / sec, std::memory_order_relaxed);

                if ((++sizeCheckCounter % 15) == 0) {
                    WIN32_FILE_ATTRIBUTE_DATA fad{};
                    if (GetFileAttributesExW(path_.c_str(), GetFileExInfoStandard, &fad)) {
                        uint64_t sz = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
                        bytesWritten_.store(sz, std::memory_order_relaxed);
                    }
                }
            } else {
                Sleep(2);
            }
        }

        {
            std::lock_guard<std::mutex> lk(cjob.mtx);
            cjob.exit = true;
        }
        cjob.cvStart.notify_all();
        for (auto& w : workers) if (w.joinable()) w.join();

        flushAudio(true);
        writer->Finalize();
        writer.Reset();
        MFShutdown();
    }

    FmVideoRecConfig cfg_{};
    std::wstring path_;
    int encW_ = 1920, encH_ = 1080, fps_ = 30;
    uint64_t vBitrateBps_ = 15000000ULL;
    int aBitrateBps_ = 256000;
    StereoRingBuffer audioRing_{65536};

    std::atomic<bool> active_{false};
    std::atomic<bool> stopFlag_{false};
    std::atomic<bool> startReady_{false};
    std::atomic<bool> startSuccess_{false};
    std::atomic<double> secondsWritten_{0.0};
    std::atomic<uint64_t> bytesWritten_{0};
    std::atomic<double> actualFps_{0.0};
    std::atomic<uint64_t> droppedFrames_{0};
    std::thread thread_;

    std::mutex previewMutex_;
    std::vector<uint8_t> previewBgra_;
    int previewW_ = 0, previewH_ = 0;
};

static FrameCapturer g_idlePreviewCapturer;
static std::mutex g_previewCapMutex;

static bool IsVirtualCableName(const std::wstring& name) {
    return ContainsInsensitive(name, L"VB-Audio") ||
           ContainsInsensitive(name, L"CABLE Input") ||
           ContainsInsensitive(name, L"CABLE Output") ||
           ContainsInsensitive(name, L"FlowMixer");
}

static bool IsFlowMixerName(const std::wstring& name) {
    return ContainsInsensitive(name, L"FlowMixer");
}

static std::wstring FindVirtualCableRenderId() {
    ScopedCom com(COINIT_APARTMENTTHREADED);
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) || !enumerator) return L"";
    ComPtr<IMMDeviceCollection> coll;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &coll)) || !coll) return L"";
    std::wstring fallbackId;
    UINT count = 0;
    coll->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> dev;
        if (FAILED(coll->Item(i, &dev)) || !dev) continue;
        ComPtr<IPropertyStore> props;
        if (FAILED(dev->OpenPropertyStore(STGM_READ, &props)) || !props) continue;
        PROPVARIANT pv; PropVariantInit(&pv);
        std::wstring name;
        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) name = pv.pwszVal;
        PropVariantClear(&pv);
        if (IsVirtualCableName(name)) {
            LPWSTR pId = nullptr;
            if (SUCCEEDED(dev->GetId(&pId)) && pId) {
                std::wstring id = pId; CoTaskMemFree(pId);
                if (!ContainsInsensitive(name, L"16ch")) return id;
                if (fallbackId.empty()) fallbackId = id;
            }
        }
    }
    return fallbackId;
}

class HwAudioMonitor {
public:
    struct Snapshot {
        float hwLeftPeak = 0.0f;
        float hwRightPeak = 0.0f;
        float hwLeftVol = 1.0f;
        float hwRightVol = 1.0f;
        int32_t hwChannels = 2;
        int32_t hwMuted = 0;
        wchar_t hwDeviceName[128]{};
        float leftWave[32]{};
        float rightWave[32]{};
    };

    void Start() {
        if (running_.exchange(true)) return;
        stopFlag_.store(false);
        thread_ = std::thread([this]() { Loop(); });
    }

    void Stop() {
        if (!running_.exchange(false)) return;
        stopFlag_.store(true);
        if (thread_.joinable()) thread_.join();
    }

    void SetTargetDevice(const wchar_t* devId) {
        std::lock_guard<std::mutex> lk(ctrlMutex_);
        std::wstring next = devId ? devId : L"";
        if (next != requestedId_) {
            requestedId_ = next;
            dirty_.store(true);
        }
    }

    std::wstring GetActiveDeviceId() {
        std::lock_guard<std::mutex> lk(snapMutex_);
        return activeId_;
    }

    int32_t SetBalance(const wchar_t* devId, float pan, int32_t soloMode, int32_t mutedFlag) {
        if (devId && *devId) SetTargetDevice(devId);
        ScopedCom com(COINIT_APARTMENTTHREADED);
        ComPtr<IMMDeviceEnumerator> enumerator;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) || !enumerator)
            return -1;
        ComPtr<IMMDevice> dev;
        std::wstring id, name;
        std::wstring req;
        {
            std::lock_guard<std::mutex> lk(ctrlMutex_);
            req = requestedId_;
        }
        if (!ResolvePhysicalRenderDevice(enumerator.Get(), req, dev, id, name) || !dev) return -2;

        ComPtr<IAudioEndpointVolume> epVol;
        if (FAILED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(epVol.GetAddressOf()))) || !epVol)
            return -3;

        float curL = 1.0f, curR = 1.0f, curM = 1.0f;
        UINT ch = 2;
        epVol->GetChannelCount(&ch);
        epVol->GetMasterVolumeLevelScalar(&curM);
        if (ch >= 2) {
            epVol->GetChannelVolumeLevelScalar(0, &curL);
            epVol->GetChannelVolumeLevelScalar(1, &curR);
        } else {
            curL = curR = curM;
        }
        float baseVol = std::max(curL, curR);
        if (baseVol < 0.02f) baseVol = curM;
        if (baseVol < 0.02f) baseVol = 0.5f;

        float p = std::clamp(pan, -1.0f, 1.0f);
        float lBal = (p <= 0.0f) ? 1.0f : std::pow(1.0f - p, 1.35f);
        float rBal = (p >= 0.0f) ? 1.0f : std::pow(1.0f + p, 1.35f);
        if (soloMode == 1) rBal = 0.0f;
        else if (soloMode == 2) lBal = 0.0f;

        {
            std::lock_guard<std::mutex> lk(ctrlMutex_);
            desiredPan_ = p;
            desiredSolo_ = soloMode;
            desiredLBal_ = lBal;
            desiredRBal_ = rBal;
        }

        if (mutedFlag >= 0) epVol->SetMute(mutedFlag ? TRUE : FALSE, nullptr);
        if (ch >= 2) {
            epVol->SetChannelVolumeLevelScalar(0, std::clamp(baseVol * lBal, 0.0f, 1.0f), nullptr);
            epVol->SetChannelVolumeLevelScalar(1, std::clamp(baseVol * rBal, 0.0f, 1.0f), nullptr);
        } else {
            epVol->SetMasterVolumeLevelScalar(std::clamp(baseVol * std::max(lBal, rBal), 0.0f, 1.0f), nullptr);
        }

        ApplySessionsBalance(dev.Get(), lBal, rBal);
        return 0;
    }

    static void ApplySessionsBalance(IMMDevice* dev, float lBal, float rBal) {
        if (!dev) return;
        ComPtr<IAudioSessionManager2> mgr;
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(mgr.GetAddressOf()))) && mgr) {
            ComPtr<IAudioSessionEnumerator> enumSess;
            if (SUCCEEDED(mgr->GetSessionEnumerator(&enumSess)) && enumSess) {
                int count = 0;
                enumSess->GetCount(&count);
                for (int i = 0; i < count; ++i) {
                    ComPtr<IAudioSessionControl> ctrl;
                    if (FAILED(enumSess->GetSession(i, &ctrl)) || !ctrl) continue;
                    ComPtr<IChannelAudioVolume> chVol;
                    if (SUCCEEDED(ctrl.As(&chVol)) && chVol) {
                        UINT32 sch = 0;
                        if (SUCCEEDED(chVol->GetChannelCount(&sch)) && sch >= 2) {
                            chVol->SetChannelVolume(0, std::clamp(lBal, 0.0f, 1.0f), nullptr);
                            chVol->SetChannelVolume(1, std::clamp(rBal, 0.0f, 1.0f), nullptr);
                        }
                    }
                }
            }
        }
    }

    int32_t PlayTestTone(const wchar_t* devId, int32_t channel) {
        std::wstring req = devId ? devId : L"";
        if (req.empty()) {
            std::lock_guard<std::mutex> lk(ctrlMutex_);
            req = requestedId_;
        }
        std::thread([req, channel]() {
            ScopedCom com(COINIT_MULTITHREADED);
            ComPtr<IMMDeviceEnumerator> enumerator;
            if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) || !enumerator)
                return;
            ComPtr<IMMDevice> dev;
            std::wstring id, name;
            if (!ResolvePhysicalRenderDevice(enumerator.Get(), req, dev, id, name) || !dev) return;

            ComPtr<IAudioClient> client;
            if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf()))) || !client)
                return;
            WAVEFORMATEX* wfx = nullptr;
            if (FAILED(client->GetMixFormat(&wfx)) || !wfx) return;

            if (SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, wfx, nullptr))) {
                UINT32 bufFrames = 0;
                client->GetBufferSize(&bufFrames);
                ComPtr<IAudioRenderClient> rClient;
                if (SUCCEEDED(client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(rClient.GetAddressOf()))) && rClient) {
                    const uint32_t sr = wfx->nSamplesPerSec;
                    const uint32_t ch = wfx->nChannels;
                    const bool isFloat = (wfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) ||
                        (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                         IsEqualGUID(reinterpret_cast<WAVEFORMATEXTENSIBLE*>(wfx)->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT));
                    const uint32_t totalFrames = (sr * 1400) / 1000;
                    const double freqHz = (channel == 1) ? 587.33 : 440.0;
                    const uint32_t pulseFrames = (sr * 640) / 1000;
                    const uint32_t gapEndFrames = (sr * 740) / 1000;
                    client->Start();
                    uint32_t written = 0;
                    while (written < totalFrames) {
                        UINT32 pad = 0;
                        if (FAILED(client->GetCurrentPadding(&pad))) break;
                        UINT32 avail = bufFrames - pad;
                        if (avail == 0) { Sleep(5); continue; }
                        UINT32 todo = std::min<UINT32>(avail, totalFrames - written);
                        BYTE* dst = nullptr;
                        if (FAILED(rClient->GetBuffer(todo, &dst)) || !dst) break;
                        for (UINT32 f = 0; f < todo; ++f) {
                            uint32_t idx = written + f;
                            double env = 0.0;
                            if (idx < pulseFrames) {
                                uint32_t p = idx;
                                env = 1.0;
                                if (p < 960) env = static_cast<double>(p) / 960.0;
                                else if (p + 2400 > pulseFrames) env = static_cast<double>(pulseFrames - p) / 2400.0;
                            } else if (idx >= gapEndFrames) {
                                uint32_t p = idx - gapEndFrames;
                                uint32_t p2Len = totalFrames - gapEndFrames;
                                env = 1.0;
                                if (p < 960) env = static_cast<double>(p) / 960.0;
                                else if (p + 2800 > p2Len) env = static_cast<double>(p2Len - p) / 2800.0;
                            }
                            double tone = std::sin(2.0 * PI * freqHz * idx / sr) * 0.78 +
                                          std::sin(2.0 * PI * (freqHz * 1.5) * idx / sr) * 0.22;
                            float sig = static_cast<float>(0.36 * env * tone);
                            float sL = (channel == 0 || channel == 2) ? sig : 0.0f;
                            float sR = (channel == 1 || channel == 2) ? sig : 0.0f;
                            if (isFloat) {
                                float* fp = reinterpret_cast<float*>(dst + f * wfx->nBlockAlign);
                                if (ch >= 1) fp[0] = sL;
                                if (ch >= 2) fp[1] = sR;
                                for (UINT32 c = 2; c < ch; ++c) fp[c] = 0.0f;
                            } else if (wfx->wBitsPerSample == 16) {
                                int16_t* ip = reinterpret_cast<int16_t*>(dst + f * wfx->nBlockAlign);
                                if (ch >= 1) ip[0] = static_cast<int16_t>(sL * 32767.0f);
                                if (ch >= 2) ip[1] = static_cast<int16_t>(sR * 32767.0f);
                                for (UINT32 c = 2; c < ch; ++c) ip[c] = 0;
                            }
                        }
                        rClient->ReleaseBuffer(todo, 0);
                        written += todo;
                        Sleep(4);
                    }
                    for (int w = 0; w < 40; ++w) {
                        UINT32 pad = 0;
                        if (FAILED(client->GetCurrentPadding(&pad)) || pad == 0) break;
                        Sleep(10);
                    }
                    client->Stop();
                }
            }
            CoTaskMemFree(wfx);
        }).detach();
        return 0;
    }

    Snapshot GetSnapshot() {
        std::lock_guard<std::mutex> lk(snapMutex_);
        return snap_;
    }

    static bool ResolvePhysicalRenderDevice(IMMDeviceEnumerator* enumerator, const std::wstring& requestedId,
                                            ComPtr<IMMDevice>& outDev, std::wstring& outId, std::wstring& outName) {
        if (!requestedId.empty()) {
            ComPtr<IMMDevice> reqDev;
            if (SUCCEEDED(enumerator->GetDevice(requestedId.c_str(), &reqDev)) && reqDev) {
                DWORD st = 0;
                if (SUCCEEDED(reqDev->GetState(&st)) && (st & DEVICE_STATE_ACTIVE)) {
                    outDev = reqDev;
                    outId = requestedId;
                    outName = ReadFriendlyName(reqDev.Get());
                    return true;
                }
            }
        }
        ComPtr<IMMDevice> defDev;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &defDev)) && defDev) {
            std::wstring name = ReadFriendlyName(defDev.Get());
            if (!IsVirtualCableName(name)) {
                LPWSTR pId = nullptr;
                if (SUCCEEDED(defDev->GetId(&pId)) && pId) { outId = pId; CoTaskMemFree(pId); }
                outName = name;
                outDev = defDev;
                return true;
            }
        }
        ComPtr<IMMDeviceCollection> coll;
        if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &coll)) && coll) {
            UINT cnt = 0; coll->GetCount(&cnt);
            for (UINT i = 0; i < cnt; ++i) {
                ComPtr<IMMDevice> d;
                if (FAILED(coll->Item(i, &d)) || !d) continue;
                std::wstring name = ReadFriendlyName(d.Get());
                if (!IsVirtualCableName(name)) {
                    LPWSTR pId = nullptr;
                    if (SUCCEEDED(d->GetId(&pId)) && pId) { outId = pId; CoTaskMemFree(pId); }
                    outName = name;
                    outDev = d;
                    return true;
                }
            }
        }
        return false;
    }

private:
    static std::wstring ReadFriendlyName(IMMDevice* dev) {
        std::wstring name = L"Hardware Speaker";
        if (!dev) return name;
        ComPtr<IPropertyStore> props;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props) {
            PROPVARIANT pv; PropVariantInit(&pv);
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
                name = pv.pwszVal;
            PropVariantClear(&pv);
        }
        return name;
    }

    void Loop() {
        ScopedCom com(COINIT_MULTITHREADED);
        ComPtr<IMMDeviceEnumerator> enumerator;
        CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));

        ComPtr<IMMDevice> curDev;
        ComPtr<IAudioEndpointVolume> epVol;
        ComPtr<IAudioMeterInformation> epMeter;
        ComPtr<IAudioClient> loopClient;
        ComPtr<IAudioCaptureClient> capClient;
        WAVEFORMATEX* loopFmt = nullptr;
        std::wstring curId, curName;
        int tickCounter = 0;

        float waveRingL[512]{};
        float waveRingR[512]{};
        int ringPos = 0;
        float smoothL32[32]{};
        float smoothR32[32]{};

        auto closeLoop = [&]() {
            if (loopClient) loopClient->Stop();
            capClient.Reset();
            loopClient.Reset();
            if (loopFmt) { CoTaskMemFree(loopFmt); loopFmt = nullptr; }
            epMeter.Reset();
            epVol.Reset();
            curDev.Reset();
        };

        auto ensureAttached = [&]() {
            if (!enumerator) return;
            std::wstring req;
            {
                std::lock_guard<std::mutex> lk(ctrlMutex_);
                req = requestedId_;
            }
            ComPtr<IMMDevice> nextDev;
            std::wstring nextId, nextName;
            if (!ResolvePhysicalRenderDevice(enumerator.Get(), req, nextDev, nextId, nextName)) return;
            if (nextId == curId && epVol && epMeter) return;

            closeLoop();
            curDev = nextDev;
            curId = nextId;
            curName = nextName;
            {
                std::lock_guard<std::mutex> lk(snapMutex_);
                activeId_ = curId;
            }
            curDev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(epVol.GetAddressOf()));
            curDev->Activate(__uuidof(IAudioMeterInformation), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(epMeter.GetAddressOf()));
            if (SUCCEEDED(curDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(loopClient.GetAddressOf()))) && loopClient) {
                if (SUCCEEDED(loopClient->GetMixFormat(&loopFmt)) && loopFmt) {
                    if (SUCCEEDED(loopClient->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 400000, 0, loopFmt, nullptr))) {
                        if (SUCCEEDED(loopClient->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(capClient.GetAddressOf()))) && capClient) {
                            loopClient->Start();
                        }
                    }
                }
            }
        };

        while (!stopFlag_.load(std::memory_order_relaxed)) {
            if (dirty_.exchange(false) || !curDev || (tickCounter++ % 45) == 0) {
                ensureAttached();
            }
            if (curDev && (tickCounter % 65) == 0) {
                float dPan = 0.0f, dL = 1.0f, dR = 1.0f;
                int32_t dSolo = 0;
                {
                    std::lock_guard<std::mutex> lk(ctrlMutex_);
                    dPan = desiredPan_;
                    dSolo = desiredSolo_;
                    dL = desiredLBal_;
                    dR = desiredRBal_;
                }
                if (std::abs(dPan) > 0.02f || dSolo != 0) {
                    ApplySessionsBalance(curDev.Get(), dL, dR);
                }
            }

            float lVol = 1.0f, rVol = 1.0f, mVol = 1.0f;
            BOOL mute = FALSE;
            UINT chCount = 2;
            if (epVol) {
                epVol->GetMute(&mute);
                epVol->GetMasterVolumeLevelScalar(&mVol);
                epVol->GetChannelCount(&chCount);
                if (chCount >= 2) {
                    epVol->GetChannelVolumeLevelScalar(0, &lVol);
                    epVol->GetChannelVolumeLevelScalar(1, &rVol);
                } else {
                    lVol = rVol = mVol;
                }
            }

            float pkL = 0.0f, pkR = 0.0f;
            if (!mute && epMeter) {
                float chPeaks[8]{};
                UINT qCh = std::min<UINT>(std::max<UINT>(chCount, 1), 8);
                if (SUCCEEDED(epMeter->GetChannelsPeakValues(qCh, chPeaks))) {
                    pkL = std::min(1.0f, chPeaks[0]);
                    pkR = std::min(1.0f, (qCh >= 2) ? chPeaks[1] : chPeaks[0]);
                } else {
                    float mPk = 0.0f;
                    if (SUCCEEDED(epMeter->GetPeakValue(&mPk))) pkL = pkR = std::min(1.0f, mPk);
                }
            }

            float maxCh = std::max(lVol, rVol);
            float scaleL = mute ? 0.0f : (maxCh > 0.002f ? (lVol / maxCh) : 0.0f);
            float scaleR = mute ? 0.0f : (maxCh > 0.002f ? (rVol / maxCh) : 0.0f);

            // Capture live hardware PCM loopback into 512-sample stereo ring
            UINT32 pktLen = 0;
            float blockL = 0.0f, blockR = 0.0f;
            if (capClient && loopFmt) {
                const bool isFloat = (loopFmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) ||
                    (loopFmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                     IsEqualGUID(reinterpret_cast<WAVEFORMATEXTENSIBLE*>(loopFmt)->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT));
                const UINT ch = std::max<UINT>(1, loopFmt->nChannels);
                while (SUCCEEDED(capClient->GetNextPacketSize(&pktLen)) && pktLen > 0) {
                    BYTE* pData = nullptr;
                    UINT32 numFrames = 0;
                    DWORD flags = 0;
                    if (FAILED(capClient->GetBuffer(&pData, &numFrames, &flags, nullptr, nullptr))) break;
                    bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || mute;
                    int stride = std::max(1, static_cast<int>(numFrames / 64));
                    for (UINT32 f = 0; f < numFrames; f += stride) {
                        float sl = 0.0f, sr = 0.0f;
                        if (!silent && pData) {
                            if (isFloat) {
                                const float* fp = reinterpret_cast<const float*>(pData + f * loopFmt->nBlockAlign);
                                sl = fp[0];
                                sr = (ch >= 2) ? fp[1] : fp[0];
                            } else if (loopFmt->wBitsPerSample == 16) {
                                const int16_t* ip = reinterpret_cast<const int16_t*>(pData + f * loopFmt->nBlockAlign);
                                sl = ip[0] / 32768.0f;
                                sr = (ch >= 2) ? (ip[1] / 32768.0f) : sl;
                            }
                        }
                        sl *= scaleL;
                        sr *= scaleR;
                        float al = std::min(1.0f, std::abs(sl));
                        float ar = std::min(1.0f, std::abs(sr));
                        waveRingL[ringPos] = al;
                        waveRingR[ringPos] = ar;
                        ringPos = (ringPos + 1) & 511;
                        if (al > blockL) blockL = al;
                        if (ar > blockR) blockR = ar;
                    }
                    capClient->ReleaseBuffer(numFrames);
                }
            }

            // Combine endpoint hardware meter with loopback peak (ensures true post-balance L/R hardware accuracy)
            float effL = mute ? 0.0f : std::max(pkL * scaleL, blockL);
            float effR = mute ? 0.0f : std::max(pkR * scaleR, blockR);

            // Convert 512-sample hardware ring into crisp 32-band instantaneous oscilloscope slices
            for (int b = 0; b < 32; ++b) {
                float mxL = 0.0f, mxR = 0.0f;
                int base = (ringPos + b * 16) & 511;
                for (int k = 0; k < 16; ++k) {
                    int idx = (base + k) & 511;
                    if (waveRingL[idx] > mxL) mxL = waveRingL[idx];
                    if (waveRingR[idx] > mxR) mxR = waveRingR[idx];
                }
                if (effL > 0.002f && mxL < 0.001f) mxL = effL;
                if (effR > 0.002f && mxR < 0.001f) mxR = effR;
                if (mute || scaleL <= 0.001f) mxL = 0.0f;
                if (mute || scaleR <= 0.001f) mxR = 0.0f;

                smoothL32[b] = (mxL >= smoothL32[b]) ? mxL : (smoothL32[b] * 0.78f + mxL * 0.22f);
                smoothR32[b] = (mxR >= smoothR32[b]) ? mxR : (smoothR32[b] * 0.78f + mxR * 0.22f);
            }

            {
                std::lock_guard<std::mutex> lk(snapMutex_);
                snap_.hwLeftPeak = effL;
                snap_.hwRightPeak = effR;
                snap_.hwLeftVol = mute ? 0.0f : lVol;
                snap_.hwRightVol = mute ? 0.0f : rVol;
                snap_.hwChannels = static_cast<int32_t>(chCount);
                snap_.hwMuted = mute ? 1 : 0;
                SafeCopyW(snap_.hwDeviceName, 128, curName.empty() ? L"No Hardware Speaker" : curName);
                std::memcpy(snap_.leftWave, smoothL32, sizeof(smoothL32));
                std::memcpy(snap_.rightWave, smoothR32, sizeof(smoothR32));
            }
            Sleep(12);
        }
        closeLoop();
    }

    std::mutex ctrlMutex_;
    std::mutex snapMutex_;
    std::wstring requestedId_;
    std::wstring activeId_;
    float desiredPan_ = 0.0f;
    int32_t desiredSolo_ = 0;
    float desiredLBal_ = 1.0f;
    float desiredRBal_ = 1.0f;
    std::atomic<bool> dirty_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> stopFlag_{false};
    std::thread thread_;
    Snapshot snap_;
};

static HwAudioMonitor g_hwMonitor;

struct MatrixEngineState {
    std::mutex apiMutex;
    std::mutex configMutex;

    FmMatrixConfig config{};
    FmMatrixTelemetry telemetry{};

    std::atomic<bool> running{false};
    std::atomic<bool> stopMixer{false};
    std::thread mixerThread;

    std::unique_ptr<CaptureSource> captures[FM_MAX_SOURCES];
    WavRecorder recorder;
    Mp4Recorder mp4Recorder;

    // Per-slot DSP state
    StereoBiquad srcBass[FM_MAX_SOURCES];
    StereoBiquad srcMid[FM_MAX_SOURCES];
    StereoBiquad srcClarity[FM_MAX_SOURCES];
    StereoBiquad srcTreble[FM_MAX_SOURCES];
    StereoBiquad voiceHpf[FM_MAX_SOURCES];
    StereoBiquad micPresence;
    StereoBiquad micWarmth;
    StereoBiquad micClarity;
    StereoBiquad micAir;
    float micDcX1[FM_MAX_SOURCES]{};
    float micDcY1[FM_MAX_SOURCES]{};
    float gateEnv[FM_MAX_SOURCES]{};
    float micCompEnv[FM_MAX_SOURCES]{};
    float micDeEssLp[FM_MAX_SOURCES]{};
    float micDeEssEnv[FM_MAX_SOURCES]{};
    // 3-band adaptive noise floor state per mic source
    float micNsLpLow[FM_MAX_SOURCES]{};
    float micNsLpMid[FM_MAX_SOURCES]{};
    float micNsFloorL[FM_MAX_SOURCES]{};
    float micNsFloorM[FM_MAX_SOURCES]{};
    float micNsFloorH[FM_MAX_SOURCES]{};
    float micNsEnvL[FM_MAX_SOURCES]{};
    float micNsEnvM[FM_MAX_SOURCES]{};
    float micNsEnvH[FM_MAX_SOURCES]{};
    float micNsGainL[FM_MAX_SOURCES]{};
    float micNsGainM[FM_MAX_SOURCES]{};
    float micNsGainH[FM_MAX_SOURCES]{};
    float smoothSrcGain[FM_MAX_SOURCES]{};
    float smoothSrcPan[FM_MAX_SOURCES]{};

    float smoothOutGain[FM_MAX_OUTPUTS]{};
    float outLimEnv[FM_MAX_OUTPUTS]{};
    float outLoudnessEnv[FM_MAX_OUTPUTS]{};
    float outAmbBufL[FM_MAX_OUTPUTS][4096]{};
    float outAmbBufR[FM_MAX_OUTPUTS][4096]{};
    int outAmbPos[FM_MAX_OUTPUTS]{};
    float outAmbLpL[FM_MAX_OUTPUTS]{};
    float outAmbLpR[FM_MAX_OUTPUTS]{};
    float recLimEnv = 1.0f;
    float recLoudnessEnv = 1.0f;
    float duckEnv = 1.0f;
    float smoothWidth = 1.0f;
    float smoothMasterPan = 0.0f;
    float leftWaveHist[32]{};
    float rightWaveHist[32]{};

    FftAnalyzer<1024, 32> spectrum{45.0, 14500.0, 256};
    FftAnalyzer<512, 16> micSpectrumAnalyzer{80.0, 12000.0, 192};
    FftAnalyzer<512, FM_WAVE_BARS> srcWaves[FM_MAX_SOURCES];
    FftAnalyzer<512, FM_WAVE_BARS> outWaves[FM_MAX_OUTPUTS];
    FftAnalyzer<512, FM_WAVE_BARS> recWave{60.0, 14000.0, 240};

    void UpdateDspFilters(const FmDspConfig& dsp) {
        double hpf = (dsp.voiceHpfHz > 10) ? static_cast<double>(dsp.voiceHpfHz) : 0.0;
        for (int s = 0; s < FM_MAX_SOURCES; ++s) {
            srcBass[s].SetLowShelf(105.0, ENGINE_SAMPLE_RATE, dsp.bassDb);
            srcMid[s].SetPeaking(1200.0, ENGINE_SAMPLE_RATE, 0.85, dsp.midDb);
            srcClarity[s].SetPeaking(3500.0, ENGINE_SAMPLE_RATE, 1.0, dsp.clarityDb);
            srcTreble[s].SetHighShelf(7500.0, ENGINE_SAMPLE_RATE, dsp.trebleDb);
            voiceHpf[s].SetHighPass(hpf, ENGINE_SAMPLE_RATE);
        }
        micWarmth.SetLowShelf(160.0, ENGINE_SAMPLE_RATE, dsp.micWarmthDb);
        micPresence.SetPeaking(2600.0, ENGINE_SAMPLE_RATE, 0.9, dsp.micPresenceDb);
        micClarity.SetPeaking(4200.0, ENGINE_SAMPLE_RATE, 1.0, dsp.micClarityDb);
        micAir.SetHighShelf(8500.0, ENGINE_SAMPLE_RATE, dsp.micAirDb);
    }

    void StopCaptures() {
        for (int i = 0; i < FM_MAX_SOURCES; ++i) {
            if (captures[i]) {
                captures[i]->Stop();
                captures[i].reset();
            }
        }
    }

    void StartCaptures(const FmMatrixConfig& cfg) {
        StopCaptures();
        int count = std::clamp(cfg.sourceCount, 0, FM_MAX_SOURCES);
        for (int i = 0; i < count; ++i) {
            const auto& node = cfg.sources[i];
            auto cap = std::make_unique<CaptureSource>();
            if (node.kind == FM_SRC_PROCESS) {
                if (node.targetPid == 0) continue;
                cap->kind = CaptureSource::PROCESS_LOOPBACK;
                cap->targetPid = node.targetPid;
                cap->loopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
            } else if (node.kind == FM_SRC_ALL_DESKTOP) {
                uint32_t exclPid = (wcslen(node.excludeExe) > 0) ? FindRootProcessId(node.excludeExe) : 0;
                if (exclPid != 0) {
                    cap->kind = CaptureSource::PROCESS_LOOPBACK;
                    cap->targetPid = exclPid;
                    cap->loopbackMode = PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;
                } else {
                    cap->kind = CaptureSource::DEVICE_LOOPBACK;
                    cap->deviceId = node.deviceId;
                }
            } else if (node.kind == FM_SRC_DEVICE_LOOPBACK) {
                cap->kind = CaptureSource::DEVICE_LOOPBACK;
                cap->deviceId = node.deviceId;
            } else if (node.kind == FM_SRC_MICROPHONE) {
                cap->kind = CaptureSource::MIC_CAPTURE;
                cap->deviceId = node.deviceId;
            }
            smoothSrcGain[i] = node.muted ? 0.0f : node.volume;
            smoothSrcPan[i] = std::clamp(node.pan, -1.0f, 1.0f);
            cap->Start();
            captures[i] = std::move(cap);
        }
    }
};

static MatrixEngineState g_engine;

void MatrixMixerLoop() {
    ScopedCom com(COINIT_MULTITHREADED);
    DWORD taskIdx = 0;
    HANDLE hTask = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIdx);

    FmMatrixConfig localCfg;
    {
        std::lock_guard<std::mutex> lk(g_engine.configMutex);
        localCfg = g_engine.config;
        g_engine.UpdateDspFilters(localCfg.dsp);
    }

    g_engine.StartCaptures(localCfg);

    std::wstring vcId = FindVirtualCableRenderId();
    std::wstring defRenderId;
    {
        ComPtr<IMMDeviceEnumerator> en;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) && en) {
            ComPtr<IMMDevice> dd;
            if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dd)) && dd) {
                LPWSTR pId = nullptr;
                if (SUCCEEDED(dd->GetId(&pId)) && pId) { defRenderId = pId; CoTaskMemFree(pId); }
            }
        }
    }
    RenderSink sinks[FM_MAX_OUTPUTS];
    bool sinkOk[FM_MAX_OUTPUTS]{};
    int outCount = std::clamp(localCfg.outputCount, 0, FM_MAX_OUTPUTS);
    int primaryIdx = -1;

    for (int o = 0; o < outCount; ++o) {
        const auto& outNode = localCfg.outputs[o];
        g_engine.smoothOutGain[o] = outNode.muted ? 0.0f : outNode.volume;
        g_engine.outLimEnv[o] = 1.0f;
        g_engine.outLoudnessEnv[o] = 1.0f;
        if (!outNode.enabled) continue;
        std::wstring devId = outNode.deviceId;
        if (devId.empty()) {
            devId = (o == 0) ? vcId : defRenderId;
        }
        HRESULT hr = S_OK;
        if (!devId.empty()) {
            sinkOk[o] = sinks[o].Open(devId, hr);
        }
        if (!sinkOk[o] && o > 0) {
            ComPtr<IMMDeviceEnumerator> enTmp;
            if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enTmp))) && enTmp) {
                ComPtr<IMMDevice> physDev;
                std::wstring physId, physName;
                if (HwAudioMonitor::ResolvePhysicalRenderDevice(enTmp.Get(), L"", physDev, physId, physName) && !physId.empty()) {
                    sinkOk[o] = sinks[o].Open(physId, hr);
                }
            }
        }
        if (sinkOk[o] && primaryIdx < 0) primaryIdx = o;
    }

    g_engine.spectrum.Reset();
    for (int s = 0; s < FM_MAX_SOURCES; ++s) g_engine.srcWaves[s].Reset();
    for (int o = 0; o < FM_MAX_OUTPUTS; ++o) g_engine.outWaves[o].Reset();
    g_engine.recWave.Reset();

    {
        std::lock_guard<std::mutex> lk(g_engine.configMutex);
        g_engine.telemetry.running = 1;
        g_engine.telemetry.virtualCableFound = vcId.empty() ? 0 : 1;
        g_engine.telemetry.outputSampleRate = (primaryIdx >= 0) ? static_cast<int32_t>(sinks[primaryIdx].dstRate) : 48000;
        g_engine.telemetry.latencyMs = 14.0f;
        if (primaryIdx >= 0) {
            SafeCopyW(g_engine.telemetry.statusMessage, 256, L"Audio Playground active");
            SafeCopyW(g_engine.telemetry.lastError, 256, L"");
        } else {
            SafeCopyW(g_engine.telemetry.statusMessage, 256, L"Preview mode (no active output)");
            SafeCopyW(g_engine.telemetry.lastError, 256, L"");
        }
    }

    constexpr size_t BLOCK_FRAMES = 480; // 10ms @ 48kHz
    std::vector<float> srcBufs[FM_MAX_SOURCES];
    for (int s = 0; s < FM_MAX_SOURCES; ++s) srcBufs[s].assign(BLOCK_FRAMES * 2, 0.0f);

    std::vector<float> outBus(BLOCK_FRAMES * 2, 0.0f);
    std::vector<float> vcBus(BLOCK_FRAMES * 2, 0.0f);
    std::vector<float> recBus(BLOCK_FRAMES * 2, 0.0f);
    std::vector<float> specMono(BLOCK_FRAMES, 0.0f);
    bool srcPrimed[FM_MAX_SOURCES]{};
    float vcLeft32[32]{}, vcRight32[32]{};
    float smoothLimGr = 1.0f;

    FmDspConfig prevDsp = localCfg.dsp;

    auto readCaptureRing = [](StereoRingBuffer& ring, bool& primed, float* dst, UINT32 needed) {
        size_t avail = ring.AvailableRead();
        if (!primed) {
            if (avail < std::max<size_t>(needed, 480)) {
                std::memset(dst, 0, needed * 2 * sizeof(float));
                return;
            }
            primed = true;
        }
        bool trimmed = false;
        if (avail > 4800) {
            ring.Discard(avail - 1440);
            avail = ring.AvailableRead();
            trimmed = true;
        }
        if (avail >= needed) {
            ring.Read(dst, needed);
            if (trimmed) {
                size_t ramp = std::min<size_t>(64, needed);
                for (size_t i = 0; i < ramp; ++i) {
                    float g = static_cast<float>(i) / ramp;
                    dst[i * 2] *= g; dst[i * 2 + 1] *= g;
                }
            }
        } else if (avail > 0) {
            ring.Read(dst, avail);
            // Linear crossfade tail to zero cleanly to avoid sudden step clicks
            size_t tailFade = std::min<size_t>(32, avail);
            size_t startFade = avail - tailFade;
            for (size_t i = 0; i < tailFade; ++i) {
                float g = 1.0f - static_cast<float>(i + 1) / tailFade;
                dst[(startFade + i) * 2] *= g;
                dst[(startFade + i) * 2 + 1] *= g;
            }
            std::memset(dst + avail * 2, 0, (needed - avail) * 2 * sizeof(float));
            primed = false;
        } else {
            std::memset(dst, 0, needed * 2 * sizeof(float));
            primed = false;
        }
    };

    // Broadcast-style loudness maximizer + Mid/Side stereo width + Master L/R pan + smooth anti-clip limiter
    auto computePanGains = [](float pan, float& lBal, float& rBal) {
        float p = std::clamp(pan, -1.0f, 1.0f);
        lBal = (p <= 0.0f) ? 1.0f : std::pow(1.0f - p, 1.35f);
        rBal = (p >= 0.0f) ? 1.0f : std::pow(1.0f + p, 1.35f);
    };

    auto processBusDynamics = [&](float* bus, size_t frames, float gain, const FmDspConfig& dsp,
                                  float widthVal, float panVal,
                                  float& loudEnv, float& limEnv, float& outPeak,
                                  float& outPeakL, float& outPeakR, float& outMinLimEnv,
                                  int busSlotIdx) {
        const float loudAmt = std::clamp(dsp.loudness, 0.0f, 1.0f);
        const float extAmt = std::clamp(dsp.extremeLoudness, 0.0f, 1.0f);
        const float ambAmt = std::clamp(dsp.ambience, 0.0f, 1.0f);
        const float surrAmt = std::clamp(dsp.surround, 0.0f, 1.0f);
        const float effWidth = std::clamp(widthVal + surrAmt * 0.55f, 0.0f, 2.0f);
        const float makeup = 1.0f + loudAmt * 1.10f + extAmt * 2.65f;
        float lBal = 1.0f, rBal = 1.0f;
        computePanGains(panVal, lBal, rBal);
        if (dsp.virtualSoloMode == 1) rBal = 0.0f;
        else if (dsp.virtualSoloMode == 2) lBal = 0.0f;

        float peak = 0.0f, pkL = 0.0f, pkR = 0.0f;
        float minLim = 1.0f;

        for (size_t i = 0; i < frames; ++i) {
            float l = bus[i * 2] * gain;
            float r = bus[i * 2 + 1] * gain;

            // Real early-reflection stereo Ambience & 3D Surround diffuser (zero fake UI)
            if (ambAmt > 0.01f && busSlotIdx >= 0 && busSlotIdx < FM_MAX_OUTPUTS) {
                int pos = g_engine.outAmbPos[busSlotIdx];
                g_engine.outAmbBufL[busSlotIdx][pos] = l;
                g_engine.outAmbBufR[busSlotIdx][pos] = r;
                float tap1L = g_engine.outAmbBufR[busSlotIdx][(pos - 610) & 4095];
                float tap1R = g_engine.outAmbBufL[busSlotIdx][(pos - 830) & 4095];
                float tap2L = g_engine.outAmbBufL[busSlotIdx][(pos - 1490) & 4095];
                float tap2R = g_engine.outAmbBufR[busSlotIdx][(pos - 1930) & 4095];
                float wetL = 0.58f * tap1L + 0.42f * tap2L;
                float wetR = 0.58f * tap1R + 0.42f * tap2R;
                g_engine.outAmbLpL[busSlotIdx] += 0.28f * (wetL - g_engine.outAmbLpL[busSlotIdx]);
                g_engine.outAmbLpR[busSlotIdx] += 0.28f * (wetR - g_engine.outAmbLpR[busSlotIdx]);
                float mixW = ambAmt * 0.34f;
                l += g_engine.outAmbLpL[busSlotIdx] * mixW;
                r += g_engine.outAmbLpR[busSlotIdx] * mixW;
                g_engine.outAmbPos[busSlotIdx] = (pos + 1) & 4095;
            }

            if (dsp.monoSum) {
                float m = 0.5f * (l + r);
                l = m; r = m;
            } else if (std::abs(effWidth - 1.0f) > 0.01f || surrAmt > 0.01f) {
                float mid = 0.5f * (l + r);
                float side = 0.5f * (l - r) * effWidth;
                if (surrAmt > 0.01f && busSlotIdx >= 0 && busSlotIdx < FM_MAX_OUTPUTS) {
                    int pos = g_engine.outAmbPos[busSlotIdx];
                    float cross = g_engine.outAmbBufL[busSlotIdx][(pos - 340) & 4095] -
                                  g_engine.outAmbBufR[busSlotIdx][(pos - 340) & 4095];
                    side += cross * (surrAmt * 0.16f);
                }
                l = mid + side;
                r = mid - side;
            }
            if (dsp.swapLR) std::swap(l, r);

            l *= lBal;
            r *= rBal;

            if (loudAmt > 0.01f || extAmt > 0.01f) {
                float absMax = std::max(std::abs(l), std::abs(r));
                float ceilThresh = (extAmt > 0.01f) ? (0.55f - extAmt * 0.28f) : 0.55f;
                float targetGain = makeup;
                if (absMax * makeup > ceilThresh) {
                    float headroom = std::max(0.18f, 0.95f - ceilThresh);
                    float desired = (ceilThresh + headroom * std::tanh((absMax * makeup - ceilThresh) / 0.55f)) / (absMax + 1e-6f);
                    targetGain = std::min(makeup, desired);
                }
                if (targetGain < loudEnv) loudEnv = loudEnv * 0.90f + targetGain * 0.10f;
                else loudEnv = loudEnv * (extAmt > 0.01f ? 0.996f : 0.9992f) + targetGain * (extAmt > 0.01f ? 0.004f : 0.0008f);

                l *= loudEnv;
                r *= loudEnv;
                float drive = 1.0f + loudAmt * 0.30f + extAmt * 1.65f;
                l = std::tanh(l * drive) / std::tanh(drive);
                r = std::tanh(r * drive) / std::tanh(drive);
            }

            if (dsp.limiterEnabled) {
                float pk = std::max(std::abs(l), std::abs(r));
                float desiredLim = 1.0f;
                if (pk > 0.89f) {
                    float targetPk = 0.89f + 0.095f * std::tanh((pk - 0.89f) / 0.14f);
                    desiredLim = targetPk / pk;
                }
                // Musical smooth attack/release prevents harsh step pumping & crackling
                if (desiredLim < limEnv) limEnv = limEnv * 0.80f + desiredLim * 0.20f;
                else limEnv = limEnv * 0.9994f + desiredLim * 0.0006f;
                if (limEnv < minLim) minLim = limEnv;
                l = std::tanh(l * limEnv * 1.02f) * 0.985f;
                r = std::tanh(r * limEnv * 1.02f) * 0.985f;
            } else {
                limEnv = 1.0f;
                l = std::clamp(l, -1.0f, 1.0f);
                r = std::clamp(r, -1.0f, 1.0f);
            }

            bus[i * 2] = l;
            bus[i * 2 + 1] = r;
            float al = std::abs(l), ar = std::abs(r);
            if (al > pkL) pkL = al;
            if (ar > pkR) pkR = ar;
            peak = std::max(peak, std::max(al, ar));
        }
        outPeak = peak;
        outPeakL = pkL;
        outPeakR = pkR;
        outMinLimEnv = minLim;
    };

    while (!g_engine.stopMixer.load(std::memory_order_relaxed)) {
        if (primaryIdx >= 0 && sinks[primaryIdx].useEvent) {
            WaitForSingleObject(sinks[primaryIdx].hEvent, 12);
        } else {
            Sleep(10);
        }

        {
            std::lock_guard<std::mutex> lk(g_engine.configMutex);
            localCfg = g_engine.config;
        }
        if (localCfg.dsp.bassDb != prevDsp.bassDb ||
            localCfg.dsp.midDb != prevDsp.midDb ||
            localCfg.dsp.clarityDb != prevDsp.clarityDb ||
            localCfg.dsp.micPresenceDb != prevDsp.micPresenceDb ||
            localCfg.dsp.micClarityDb != prevDsp.micClarityDb ||
            localCfg.dsp.micWarmthDb != prevDsp.micWarmthDb ||
            localCfg.dsp.micAirDb != prevDsp.micAirDb ||
            localCfg.dsp.trebleDb != prevDsp.trebleDb ||
            localCfg.dsp.voiceHpfHz != prevDsp.voiceHpfHz) {
            g_engine.UpdateDspFilters(localCfg.dsp);
            prevDsp = localCfg.dsp;
        }

        UINT32 framesToWrite = BLOCK_FRAMES;
        if (primaryIdx >= 0) {
            UINT32 padding = 0;
            if (SUCCEEDED(sinks[primaryIdx].client->GetCurrentPadding(&padding))) {
                UINT32 avail = sinks[primaryIdx].bufferFrameCount - padding;
                UINT32 avail48 = (sinks[primaryIdx].dstRate == ENGINE_SAMPLE_RATE)
                    ? avail
                    : static_cast<UINT32>(static_cast<double>(avail) * ENGINE_SAMPLE_RATE / sinks[primaryIdx].dstRate);
                if (avail48 == 0) continue;
                framesToWrite = std::min<UINT32>(BLOCK_FRAMES, avail48);
            }
        }

        int srcCount = std::clamp(localCfg.sourceCount, 0, FM_MAX_SOURCES);
        float srcPeaks[FM_MAX_SOURCES]{};
        float srcWaveTmp[FM_MAX_SOURCES * FM_WAVE_BARS]{};
        float micSpeakingEnergy = 0.0f;
        bool anyGateOpen = false;
        const float gateThresh = (localCfg.dsp.micNoiseGateDb <= -79.0f)
            ? 0.0f : std::pow(10.0f, localCfg.dsp.micNoiseGateDb / 20.0f);

        float blockMicRawPk = 0.0f;
        float blockMicProcPk = 0.0f;
        float blockMicCompMinGain = 1.0f;
        float blockMicDeEssMinGain = 1.0f;
        float blockMicNoiseMinGain = 1.0f;
        float micMonoMix[BLOCK_FRAMES]{};
        float micSidetoneL[BLOCK_FRAMES]{};
        float micSidetoneR[BLOCK_FRAMES]{};
        bool hasAnyMicProcessed = false;

        // 1. Capture & process each Source Node independently
        for (int s = 0; s < srcCount; ++s) {
            const auto& node = localCfg.sources[s];
            if (g_engine.captures[s]) {
                readCaptureRing(*g_engine.captures[s]->ring, srcPrimed[s], srcBufs[s].data(), framesToWrite);
            } else {
                srcPrimed[s] = false;
                std::fill(srcBufs[s].begin(), srcBufs[s].begin() + framesToWrite * 2, 0.0f);
            }

            float targetGain = node.muted ? 0.0f : node.volume;
            float targetPan = std::clamp(node.pan, -1.0f, 1.0f);
            float pk = 0.0f;

            if (node.kind == FM_SRC_MICROPHONE) {
                const bool mBypass = localCfg.dsp.micBypass != 0;
                const float compAmt = mBypass ? 0.0f : std::clamp(localCfg.dsp.micCompAmount, 0.0f, 1.0f);
                const float deEssAmt = mBypass ? 0.0f : std::clamp(localCfg.dsp.micDeEssAmount, 0.0f, 1.0f);
                const float nsAmt = mBypass ? 0.0f : std::clamp(localCfg.dsp.micNoiseSuppress, 0.0f, 1.0f);
                const float satAmt = mBypass ? 0.0f : std::clamp(localCfg.dsp.micSaturation, 0.0f, 1.0f);
                const float compThresh = 0.42f - compAmt * 0.30f; // 0.42 -> 0.12
                const float compSlope = (compAmt * 0.78f);        // up to ~4.5:1
                const float compMakeup = 1.0f + compAmt * 0.58f;
                const float deEssThresh = 0.18f - deEssAmt * 0.135f;

                for (UINT32 i = 0; i < framesToWrite; ++i) {
                    g_engine.smoothSrcGain[s] += (targetGain - g_engine.smoothSrcGain[s]) * 0.0045f;
                    g_engine.smoothSrcPan[s] += (targetPan - g_engine.smoothSrcPan[s]) * 0.0045f;
                    float mRaw = 0.5f * (srcBufs[s][i * 2] + srcBufs[s][i * 2 + 1]);
                    float mHp = mRaw - g_engine.micDcX1[s] + 0.9974f * g_engine.micDcY1[s];
                    g_engine.micDcX1[s] = mRaw;
                    g_engine.micDcY1[s] = mHp;

                    blockMicRawPk = std::max(blockMicRawPk, std::abs(mHp));

                    // 3-Band Adaptive Background Noise Canceller (Low hum, Mid room, High hiss)
                    if (nsAmt > 0.01f) {
                        g_engine.micNsLpLow[s] += 0.032f * (mHp - g_engine.micNsLpLow[s]); // ~250 Hz
                        g_engine.micNsLpMid[s] += 0.34f * (mHp - g_engine.micNsLpMid[s]);   // ~3.2 kHz
                        float bL = g_engine.micNsLpLow[s];
                        float bM = g_engine.micNsLpMid[s] - bL;
                        float bH = mHp - g_engine.micNsLpMid[s];

                        auto nsBand = [&](float sample, float& env, float& floorE, float& gSmooth) -> float {
                            float a = std::abs(sample);
                            env = (a > env) ? (env * 0.96f + a * 0.04f) : (env * 0.9992f + a * 0.0008f);
                            if (floorE <= 0.0f) floorE = env;
                            if (env < floorE) floorE = floorE * 0.992f + env * 0.008f;
                            else floorE = std::min(0.06f, floorE * 0.99997f + env * 0.00003f);
                            float thr = floorE * (1.8f + nsAmt * 3.8f) + 0.0004f;
                            float tgt = (env >= thr) ? 1.0f : std::max(1.0f - nsAmt * 0.94f, std::pow(env / (thr + 1e-6f), 1.0f + nsAmt * 2.2f));
                            gSmooth = (tgt > gSmooth) ? (gSmooth * 0.92f + tgt * 0.08f) : (gSmooth * 0.996f + tgt * 0.004f);
                            if (gSmooth < blockMicNoiseMinGain) blockMicNoiseMinGain = gSmooth;
                            return sample * gSmooth;
                        };
                        mHp = nsBand(bL, g_engine.micNsEnvL[s], g_engine.micNsFloorL[s], g_engine.micNsGainL[s]) +
                              nsBand(bM, g_engine.micNsEnvM[s], g_engine.micNsFloorM[s], g_engine.micNsGainM[s]) +
                              nsBand(bH, g_engine.micNsEnvH[s], g_engine.micNsFloorH[s], g_engine.micNsGainH[s]);
                    }

                    if (!mBypass) {
                        if (localCfg.dsp.voiceHpfHz > 10) g_engine.voiceHpf[s].ProcessMono(mHp);
                        g_engine.micWarmth.ProcessMono(mHp);
                        g_engine.micPresence.ProcessMono(mHp);
                        g_engine.micClarity.ProcessMono(mHp);
                        g_engine.micAir.ProcessMono(mHp);
                    }

                    float m = mHp * g_engine.smoothSrcGain[s];
                    float mAbs = std::abs(m);
                    if (gateThresh > 0.0f) {
                        if (mAbs >= gateThresh) {
                            g_engine.gateEnv[s] = g_engine.gateEnv[s] * 0.90f + 0.10f;
                            anyGateOpen = true;
                        } else {
                            g_engine.gateEnv[s] *= 0.99975f;
                        }
                        if (g_engine.gateEnv[s] > 0.05f) anyGateOpen = true;
                        m *= g_engine.gateEnv[s];
                    } else {
                        anyGateOpen = (g_engine.smoothSrcGain[s] > 0.0f && mAbs > 0.002f);
                    }

                    // Dynamic De-Esser (~5 kHz high split attenuates only harsh sibilance)
                    if (deEssAmt > 0.01f) {
                        g_engine.micDeEssLp[s] += 0.48f * (m - g_engine.micDeEssLp[s]);
                        float sib = m - g_engine.micDeEssLp[s];
                        float sAbs = std::abs(sib);
                        float targetS = (sAbs > deEssThresh) ? std::max(0.22f, deEssThresh / (sAbs + 1e-6f)) : 1.0f;
                        targetS = 1.0f - deEssAmt * (1.0f - targetS);
                        if (targetS < g_engine.micDeEssEnv[s] || g_engine.micDeEssEnv[s] == 0.0f)
                            g_engine.micDeEssEnv[s] = (g_engine.micDeEssEnv[s] == 0.0f) ? targetS : (g_engine.micDeEssEnv[s] * 0.85f + targetS * 0.15f);
                        else
                            g_engine.micDeEssEnv[s] = g_engine.micDeEssEnv[s] * 0.997f + targetS * 0.003f;
                        float dg = std::clamp(g_engine.micDeEssEnv[s], 0.2f, 1.0f);
                        if (dg < blockMicDeEssMinGain) blockMicDeEssMinGain = dg;
                        m = g_engine.micDeEssLp[s] + sib * dg;
                    } else {
                        g_engine.micDeEssEnv[s] = 1.0f;
                    }

                    // Analog Warm Vocal Saturation / Tube Punch
                    if (satAmt > 0.01f) {
                        float drive = 1.0f + satAmt * 2.2f;
                        m = std::tanh(m * drive) / std::tanh(drive);
                    }

                    // Soft-knee optical vocal compressor + makeup
                    if (compAmt > 0.01f) {
                        float envAbs = std::abs(m);
                        if (envAbs > g_engine.micCompEnv[s])
                            g_engine.micCompEnv[s] = g_engine.micCompEnv[s] * 0.992f + envAbs * 0.008f;
                        else
                            g_engine.micCompEnv[s] = g_engine.micCompEnv[s] * 0.99975f + envAbs * 0.00025f;

                        float cg = 1.0f;
                        if (g_engine.micCompEnv[s] > compThresh) {
                            float over = g_engine.micCompEnv[s] - compThresh;
                            float reduced = compThresh + over * (1.0f - compSlope);
                            cg = reduced / (g_engine.micCompEnv[s] + 1e-6f);
                        }
                        if (cg < blockMicCompMinGain) blockMicCompMinGain = cg;
                        m = std::clamp(m * cg * compMakeup, -0.98f, 0.98f);
                    } else {
                        g_engine.micCompEnv[s] = 0.0f;
                    }

                    float sp = g_engine.smoothSrcPan[s];
                    float lPan = 1.0f, rPan = 1.0f;
                    computePanGains(sp, lPan, rPan);
                    float outL = m * lPan;
                    float outR = m * rPan;
                    srcBufs[s][i * 2] = outL;
                    srcBufs[s][i * 2 + 1] = outR;
                    if (i < BLOCK_FRAMES) {
                        micMonoMix[i] += m;
                        micSidetoneL[i] += outL;
                        micSidetoneR[i] += outR;
                    }
                    micSpeakingEnergy = std::max(micSpeakingEnergy, std::abs(m));
                    blockMicProcPk = std::max(blockMicProcPk, std::abs(m));
                    pk = std::max(pk, std::max(std::abs(outL), std::abs(outR)));
                    hasAnyMicProcessed = true;
                }
            } else {
                for (UINT32 i = 0; i < framesToWrite; ++i) {
                    g_engine.smoothSrcGain[s] += (targetGain - g_engine.smoothSrcGain[s]) * 0.0045f;
                    g_engine.smoothSrcPan[s] += (targetPan - g_engine.smoothSrcPan[s]) * 0.0045f;
                    float l = srcBufs[s][i * 2];
                    float r = srcBufs[s][i * 2 + 1];
                    if (!localCfg.dsp.eqBypass) {
                        g_engine.srcBass[s].Process(l, r);
                        g_engine.srcMid[s].Process(l, r);
                        g_engine.srcClarity[s].Process(l, r);
                        g_engine.srcTreble[s].Process(l, r);
                    }
                    l *= g_engine.smoothSrcGain[s];
                    r *= g_engine.smoothSrcGain[s];
                    float lBal = 1.0f, rBal = 1.0f;
                    computePanGains(g_engine.smoothSrcPan[s], lBal, rBal);
                    l *= lBal;
                    r *= rBal;
                    srcBufs[s][i * 2] = l;
                    srcBufs[s][i * 2 + 1] = r;
                    pk = std::max(pk, std::max(std::abs(l), std::abs(r)));
                }
            }
            srcPeaks[s] = pk;
            g_engine.srcWaves[s].PushStereo(srcBufs[s].data(), framesToWrite, pk, &srcWaveTmp[s * FM_WAVE_BARS]);
        }

        // Auto-ducking envelope from active mic sources
        float targetDuck = 1.0f;
        if (localCfg.dsp.autoDuckEnabled && micSpeakingEnergy > std::max(0.012f, gateThresh)) {
            targetDuck = 1.0f - std::clamp(localCfg.dsp.autoDuckAmount, 0.0f, 0.9f);
        }
        if (targetDuck < g_engine.duckEnv) g_engine.duckEnv = g_engine.duckEnv * 0.88f + targetDuck * 0.12f;
        else g_engine.duckEnv = g_engine.duckEnv * 0.985f + targetDuck * 0.015f;

        float targetWidth = (localCfg.dsp.stereoWidth <= 0.001f && localCfg.dsp.bassDb == 0.0f && localCfg.dsp.loudness == 0.0f && localCfg.dsp.limiterEnabled == 0 && localCfg.dsp.masterPan == 0.0f)
            ? 1.0f
            : std::clamp(localCfg.dsp.stereoWidth, 0.0f, 1.6f);
        g_engine.smoothWidth += (targetWidth - g_engine.smoothWidth) * 0.08f;
        g_engine.smoothMasterPan += (std::clamp(localCfg.dsp.masterPan, -1.0f, 1.0f) - g_engine.smoothMasterPan) * 0.08f;

        // 2. Mix & render each enabled Output Node according to source outputMask
        float outPeaks[FM_MAX_OUTPUTS]{};
        float outWaveTmp[FM_MAX_OUTPUTS * FM_WAVE_BARS]{};
        std::fill(specMono.begin(), specMono.begin() + framesToWrite, 0.0f);
        int activeSpecBuses = 0;
        float specPeak = 0.0f;
        float frameLeftPeak = 0.0f;
        float frameRightPeak = 0.0f;
        float vcPkL = 0.0f, vcPkR = 0.0f;
        float blockMinLimEnv = 1.0f;
        std::fill(vcBus.begin(), vcBus.begin() + framesToWrite * 2, 0.0f);
        bool hasVcBus = false;

        for (int o = 0; o < outCount; ++o) {
            const auto& outNode = localCfg.outputs[o];
            if (!outNode.enabled) {
                g_engine.outWaves[o].PushStereo(outBus.data(), framesToWrite, 0.0f, &outWaveTmp[o * FM_WAVE_BARS]);
                continue;
            }

            std::fill(outBus.begin(), outBus.begin() + framesToWrite * 2, 0.0f);
            bool hasMicWired = false;
            for (int s = 0; s < srcCount; ++s) {
                if ((localCfg.sources[s].outputMask & (1u << o)) != 0 &&
                    localCfg.sources[s].kind == FM_SRC_MICROPHONE) {
                    hasMicWired = true;
                    break;
                }
            }

            for (int s = 0; s < srcCount; ++s) {
                if ((localCfg.sources[s].outputMask & (1u << o)) == 0) continue;
                // Loopback safety: never route Device/Desktop Loopback back onto its own render endpoint
                if (localCfg.sources[s].kind == FM_SRC_DEVICE_LOOPBACK &&
                    _wcsicmp(localCfg.sources[s].deviceId, outNode.deviceId) == 0) {
                    continue;
                }
                if (localCfg.sources[s].kind == FM_SRC_ALL_DESKTOP && wcslen(localCfg.sources[s].deviceId) == 0 &&
                    !defRenderId.empty() && _wcsicmp(defRenderId.c_str(), outNode.deviceId) == 0) {
                    continue;
                }
                float duck = (hasMicWired && localCfg.sources[s].kind != FM_SRC_MICROPHONE) ? g_engine.duckEnv : 1.0f;
                for (size_t i = 0; i < framesToWrite * 2; ++i) {
                    outBus[i] += srcBufs[s][i] * duck;
                }
            }

            float targetOutGain = outNode.muted ? 0.0f : outNode.volume;
            g_engine.smoothOutGain[o] += (targetOutGain - g_engine.smoothOutGain[o]) * 0.08f;

            float pkL = 0.0f, pkR = 0.0f, busLimEnv = 1.0f;
            processBusDynamics(outBus.data(), framesToWrite, g_engine.smoothOutGain[o],
                               localCfg.dsp, g_engine.smoothWidth, g_engine.smoothMasterPan,
                               g_engine.outLoudnessEnv[o], g_engine.outLimEnv[o], outPeaks[o], pkL, pkR, busLimEnv, o);
            if (busLimEnv < blockMinLimEnv) blockMinLimEnv = busLimEnv;
            if (pkL > frameLeftPeak) frameLeftPeak = pkL;
            if (pkR > frameRightPeak) frameRightPeak = pkR;

            // Output slot 0 is Virtual Mic (what listeners on Discord/calls hear)
            if (o == 0) {
                hasVcBus = true;
                vcPkL = pkL;
                vcPkR = pkR;
                std::memcpy(vcBus.data(), outBus.data(), framesToWrite * 2 * sizeof(float));
                for (int b = 0; b < 32; ++b) {
                    size_t f0 = (static_cast<size_t>(b) * framesToWrite) / 32;
                    size_t f1 = std::max(f0 + 1, (static_cast<size_t>(b + 1) * framesToWrite) / 32);
                    float ml = 0.0f, mr = 0.0f;
                    for (size_t k = f0; k < f1 && k < framesToWrite; ++k) {
                        ml = std::max(ml, std::abs(outBus[k * 2]));
                        mr = std::max(mr, std::abs(outBus[k * 2 + 1]));
                    }
                    vcLeft32[b] = (ml >= vcLeft32[b]) ? ml : (vcLeft32[b] * 0.72f + ml * 0.28f);
                    vcRight32[b] = (mr >= vcRight32[b]) ? mr : (vcRight32[b] * 0.72f + mr * 0.28f);
                }
            }

            // Optional Listen-To-Self sidetone on Speakers (slot 1): blend Virtual Mic when monitorListener is active & Hear Myself is not overriding
            if (o == 1 && localCfg.dsp.monitorListener && !localCfg.dsp.micMonitorSelf && hasVcBus && !outNode.muted) {
                bool vcHasDesktop = false;
                for (int s = 0; s < srcCount; ++s) {
                    if ((localCfg.sources[s].outputMask & 1u) != 0 && localCfg.sources[s].kind != FM_SRC_MICROPHONE) {
                        vcHasDesktop = true;
                        break;
                    }
                }
                if (!vcHasDesktop) {
                    float monGain = std::clamp(outNode.volume, 0.0f, 1.0f);
                    for (size_t i = 0; i < framesToWrite * 2; ++i) {
                        outBus[i] = std::clamp(vcBus[i] * monGain, -0.99f, 0.99f);
                    }
                    outPeaks[o] = std::max(outPeaks[o], std::max(vcPkL, vcPkR) * monGain);
                }
            }

            // Inject direct Mic Self Monitor (Hear) into hardware speaker bus if enabled (guaranteed never overwritten)
            if (o > 0 && localCfg.dsp.micMonitorSelf && hasAnyMicProcessed && !hasMicWired && !outNode.muted) {
                float sidGain = std::max(0.75f, std::clamp(outNode.volume, 0.0f, 1.0f));
                for (UINT32 i = 0; i < framesToWrite && i < BLOCK_FRAMES; ++i) {
                    outBus[i * 2]     = std::clamp(outBus[i * 2]     + micSidetoneL[i] * sidGain, -0.99f, 0.99f);
                    outBus[i * 2 + 1] = std::clamp(outBus[i * 2 + 1] + micSidetoneR[i] * sidGain, -0.99f, 0.99f);
                }
                outPeaks[o] = std::max(outPeaks[o], blockMicProcPk * sidGain);
            }

            g_engine.outWaves[o].PushStereo(outBus.data(), framesToWrite, outPeaks[o], &outWaveTmp[o * FM_WAVE_BARS]);

            if (sinkOk[o]) {
                sinks[o].WriteStereo48k(outBus.data(), framesToWrite);
            }

            if (outPeaks[o] > 0.0003f) {
                for (UINT32 i = 0; i < framesToWrite; ++i) {
                    specMono[i] += 0.5f * (outBus[i * 2] + outBus[i * 2 + 1]);
                }
                ++activeSpecBuses;
                specPeak = std::max(specPeak, outPeaks[o]);
            }
        }

        // 3. Mix Recorder bus (all sources with FM_RECORDER_BIT set)
        std::fill(recBus.begin(), recBus.begin() + framesToWrite * 2, 0.0f);
        bool hasRecMic = false;
        for (int s = 0; s < srcCount; ++s) {
            if ((localCfg.sources[s].outputMask & FM_RECORDER_BIT) != 0 &&
                localCfg.sources[s].kind == FM_SRC_MICROPHONE) {
                hasRecMic = true;
                break;
            }
        }
        for (int s = 0; s < srcCount; ++s) {
            if ((localCfg.sources[s].outputMask & FM_RECORDER_BIT) == 0) continue;
            float duck = (hasRecMic && localCfg.sources[s].kind != FM_SRC_MICROPHONE) ? g_engine.duckEnv : 1.0f;
            for (size_t i = 0; i < framesToWrite * 2; ++i) {
                recBus[i] += srcBufs[s][i] * duck;
            }
        }
        float recPeak = 0.0f, recPkL = 0.0f, recPkR = 0.0f, recMinLim = 1.0f;
        processBusDynamics(recBus.data(), framesToWrite, 1.0f, localCfg.dsp,
                           g_engine.smoothWidth, g_engine.smoothMasterPan,
                           g_engine.recLoudnessEnv, g_engine.recLimEnv, recPeak, recPkL, recPkR, recMinLim, -1);
        if (recMinLim < blockMinLimEnv) blockMinLimEnv = recMinLim;
        if (activeSpecBuses == 0) {
            if (recPkL > frameLeftPeak) frameLeftPeak = recPkL;
            if (recPkR > frameRightPeak) frameRightPeak = recPkR;
        }
        float recWaveTmp[FM_WAVE_BARS]{};
        g_engine.recWave.PushStereo(recBus.data(), framesToWrite, recPeak, recWaveTmp);
        if (g_engine.recorder.IsActive()) {
            g_engine.recorder.PushStereo(recBus.data(), framesToWrite);
        }
        if (g_engine.mp4Recorder.IsActive()) {
            g_engine.mp4Recorder.PushStereo(recBus.data(), framesToWrite);
        }

        if (activeSpecBuses > 1) {
            float inv = 1.0f / static_cast<float>(activeSpecBuses);
            for (UINT32 i = 0; i < framesToWrite; ++i) specMono[i] *= inv;
        } else if (activeSpecBuses == 0) {
            if (recPeak > 0.0003f) {
                for (UINT32 i = 0; i < framesToWrite; ++i) {
                    specMono[i] = 0.5f * (recBus[i * 2] + recBus[i * 2 + 1]);
                }
                specPeak = recPeak;
            } else {
                int srcActive = 0;
                for (int s = 0; s < srcCount; ++s) {
                    if (srcPeaks[s] > 0.0003f) {
                        for (UINT32 i = 0; i < framesToWrite; ++i) {
                            float sl = srcBufs[s][i * 2], sr = srcBufs[s][i * 2 + 1];
                            specMono[i] += 0.5f * (sl + sr);
                            frameLeftPeak = std::max(frameLeftPeak, std::abs(sl));
                            frameRightPeak = std::max(frameRightPeak, std::abs(sr));
                        }
                        ++srcActive;
                        specPeak = std::max(specPeak, srcPeaks[s]);
                    }
                }
                if (srcActive > 1) {
                    float inv = 1.0f / static_cast<float>(srcActive);
                    for (UINT32 i = 0; i < framesToWrite; ++i) specMono[i] *= inv;
                }
            }
        }

        float bands[32]{};
        g_engine.spectrum.PushMono(specMono.data(), framesToWrite, specPeak, bands);

        float micBands16[16]{};
        float micWave32[32]{};
        g_engine.micSpectrumAnalyzer.PushMono(micMonoMix, framesToWrite, blockMicProcPk, micBands16);
        for (int b = 0; b < 32; ++b) {
            size_t f0 = (static_cast<size_t>(b) * framesToWrite) / 32;
            size_t f1 = std::max(f0 + 1, (static_cast<size_t>(b + 1) * framesToWrite) / 32);
            float mp = 0.0f;
            for (size_t k = f0; k < f1 && k < BLOCK_FRAMES; ++k) {
                float a = std::abs(micMonoMix[k]);
                if (a > mp) mp = a;
            }
            micWave32[b] = std::min(1.0f, mp);
        }

        std::memmove(g_engine.leftWaveHist, g_engine.leftWaveHist + 1, 31 * sizeof(float));
        std::memmove(g_engine.rightWaveHist, g_engine.rightWaveHist + 1, 31 * sizeof(float));
        g_engine.leftWaveHist[31] = std::min(1.0f, frameLeftPeak);
        g_engine.rightWaveHist[31] = std::min(1.0f, frameRightPeak);

        smoothLimGr = (blockMinLimEnv < smoothLimGr) ? blockMinLimEnv : (smoothLimGr * 0.85f + blockMinLimEnv * 0.15f);
        float limGrDb = (localCfg.dsp.limiterEnabled && smoothLimGr < 0.999f)
            ? std::max(-24.0f, 20.0f * std::log10(std::max(0.01f, smoothLimGr))) : 0.0f;
        float micCompGrDb = (blockMicCompMinGain < 0.999f)
            ? std::max(-24.0f, 20.0f * std::log10(std::max(0.01f, blockMicCompMinGain))) : 0.0f;
        float micDeEssGrDb = (blockMicDeEssMinGain < 0.999f)
            ? std::max(-18.0f, 20.0f * std::log10(std::max(0.01f, blockMicDeEssMinGain))) : 0.0f;
        float micNoiseGrDb = (blockMicNoiseMinGain < 0.995f)
            ? std::max(-24.0f, 20.0f * std::log10(std::max(0.01f, blockMicNoiseMinGain))) : 0.0f;

        {
            std::lock_guard<std::mutex> lk(g_engine.configMutex);
            auto decay = [](float prev, float cur) { return (cur >= prev) ? cur : (prev * 0.80f + cur * 0.20f); };
            for (int s = 0; s < FM_MAX_SOURCES; ++s) {
                g_engine.telemetry.sourcePeaks[s] = decay(g_engine.telemetry.sourcePeaks[s], std::min(1.0f, srcPeaks[s]));
            }
            for (int o = 0; o < FM_MAX_OUTPUTS; ++o) {
                g_engine.telemetry.outputPeaks[o] = decay(g_engine.telemetry.outputPeaks[o], std::min(1.0f, outPeaks[o]));
            }
            g_engine.telemetry.recorderPeak = decay(g_engine.telemetry.recorderPeak, std::min(1.0f, recPeak));
            g_engine.telemetry.leftPeak = decay(g_engine.telemetry.leftPeak, std::min(1.0f, frameLeftPeak));
            g_engine.telemetry.rightPeak = decay(g_engine.telemetry.rightPeak, std::min(1.0f, frameRightPeak));
            g_engine.telemetry.vcLeftPeak = decay(g_engine.telemetry.vcLeftPeak, std::min(1.0f, vcPkL));
            g_engine.telemetry.vcRightPeak = decay(g_engine.telemetry.vcRightPeak, std::min(1.0f, vcPkR));
            g_engine.telemetry.limiterGrDb = limGrDb;
            g_engine.telemetry.micRawPeak = decay(g_engine.telemetry.micRawPeak, std::min(1.0f, blockMicRawPk));
            g_engine.telemetry.micProcessedPeak = decay(g_engine.telemetry.micProcessedPeak, std::min(1.0f, blockMicProcPk));
            g_engine.telemetry.micCompGrDb = micCompGrDb;
            g_engine.telemetry.micDeEssGrDb = micDeEssGrDb;
            g_engine.telemetry.micNoiseGrDb = micNoiseGrDb;
            std::memcpy(g_engine.telemetry.micWave, micWave32, sizeof(micWave32));
            std::memcpy(g_engine.telemetry.micSpectrum, micBands16, sizeof(micBands16));
            g_engine.telemetry.duckGain = g_engine.duckEnv;
            g_engine.telemetry.gateOpen = anyGateOpen ? 1 : 0;
            bool wavAct = g_engine.recorder.IsActive();
            bool vidAct = g_engine.mp4Recorder.IsActive();
            g_engine.telemetry.recordingActive = (wavAct || vidAct) ? 1 : 0;
            g_engine.telemetry.videoRecordingActive = vidAct ? 1 : 0;
            g_engine.telemetry.recordingSeconds = vidAct ? g_engine.mp4Recorder.SecondsWritten() : g_engine.recorder.SecondsWritten();
            g_engine.telemetry.recordingBytes = vidAct ? g_engine.mp4Recorder.BytesWritten() : g_engine.recorder.BytesWritten();
            g_engine.telemetry.actualVideoFps = vidAct ? g_engine.mp4Recorder.ActualFps() : 0.0;
            g_engine.telemetry.droppedFrames = vidAct ? g_engine.mp4Recorder.DroppedFrames() : 0;
            std::memcpy(g_engine.telemetry.spectrum, bands, sizeof(bands));
            std::memcpy(g_engine.telemetry.sourceWaves, srcWaveTmp, sizeof(srcWaveTmp));
            std::memcpy(g_engine.telemetry.outputWaves, outWaveTmp, sizeof(outWaveTmp));
            std::memcpy(g_engine.telemetry.recorderWave, recWaveTmp, sizeof(recWaveTmp));
            std::memcpy(g_engine.telemetry.leftWave, g_engine.leftWaveHist, sizeof(g_engine.leftWaveHist));
            std::memcpy(g_engine.telemetry.rightWave, g_engine.rightWaveHist, sizeof(g_engine.rightWaveHist));
            std::memcpy(g_engine.telemetry.vcLeftWave, vcLeft32, sizeof(vcLeft32));
            std::memcpy(g_engine.telemetry.vcRightWave, vcRight32, sizeof(vcRight32));
        }
    }

    g_engine.StopCaptures();
    for (int o = 0; o < FM_MAX_OUTPUTS; ++o) sinks[o].Close();

    {
        std::lock_guard<std::mutex> lk(g_engine.configMutex);
        g_engine.telemetry.running = 0;
        std::memset(g_engine.telemetry.sourcePeaks, 0, sizeof(g_engine.telemetry.sourcePeaks));
        std::memset(g_engine.telemetry.outputPeaks, 0, sizeof(g_engine.telemetry.outputPeaks));
        g_engine.telemetry.recorderPeak = 0.0f;
        g_engine.telemetry.leftPeak = 0.0f;
        g_engine.telemetry.rightPeak = 0.0f;
        std::memset(g_engine.telemetry.spectrum, 0, sizeof(g_engine.telemetry.spectrum));
        std::memset(g_engine.telemetry.sourceWaves, 0, sizeof(g_engine.telemetry.sourceWaves));
        std::memset(g_engine.telemetry.outputWaves, 0, sizeof(g_engine.telemetry.outputWaves));
        std::memset(g_engine.telemetry.recorderWave, 0, sizeof(g_engine.telemetry.recorderWave));
        std::memset(g_engine.telemetry.vcLeftWave, 0, sizeof(g_engine.telemetry.vcLeftWave));
        std::memset(g_engine.telemetry.vcRightWave, 0, sizeof(g_engine.telemetry.vcRightWave));
        std::memset(g_engine.telemetry.micWave, 0, sizeof(g_engine.telemetry.micWave));
        std::memset(g_engine.telemetry.micSpectrum, 0, sizeof(g_engine.telemetry.micSpectrum));
        g_engine.telemetry.vcLeftPeak = 0.0f;
        g_engine.telemetry.vcRightPeak = 0.0f;
        g_engine.telemetry.micRawPeak = 0.0f;
        g_engine.telemetry.micProcessedPeak = 0.0f;
        g_engine.telemetry.micCompGrDb = 0.0f;
        g_engine.telemetry.micDeEssGrDb = 0.0f;
        g_engine.telemetry.micNoiseGrDb = 0.0f;
        g_engine.telemetry.limiterGrDb = 0.0f;
        SafeCopyW(g_engine.telemetry.statusMessage, 256, L"Paused");
    }

    if (hTask) AvRevertMmThreadCharacteristics(hTask);
}

static std::unordered_map<uint32_t, float> s_lastAppPans;

static void ApplyWindowsSpatialBalance(const FmMatrixConfig& cfg, bool forceReset = false) {
    // Only apply per-process session balance for individual app sources; never hijack physical Windows speaker L/R unless user clicks HW balance.
    std::unordered_map<uint32_t, float> wantedAppPans;
    if (!forceReset) {
        int sc = std::clamp(cfg.sourceCount, 0, FM_MAX_SOURCES);
        for (int s = 0; s < sc; ++s) {
            if (cfg.sources[s].kind == FM_SRC_PROCESS && cfg.sources[s].targetPid != 0 &&
                std::abs(cfg.sources[s].pan) >= 0.01f) {
                wantedAppPans[cfg.sources[s].targetPid] = std::clamp(cfg.sources[s].pan, -1.0f, 1.0f);
            }
        }
    }

    if (wantedAppPans == s_lastAppPans) return;

    ScopedCom com(COINIT_APARTMENTTHREADED);
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) || !enumerator)
        return;

    ComPtr<IMMDevice> defDev;
    std::wstring hwId, hwName;
    if (!HwAudioMonitor::ResolvePhysicalRenderDevice(enumerator.Get(), g_hwMonitor.GetActiveDeviceId(), defDev, hwId, hwName) || !defDev)
        return;

    auto panToLR = [](float pan, float& lBal, float& rBal) {
        float p = std::clamp(pan, -1.0f, 1.0f);
        lBal = (p <= 0.0f) ? 1.0f : std::pow(1.0f - p, 1.35f);
        rBal = (p >= 0.0f) ? 1.0f : std::pow(1.0f + p, 1.35f);
    };

    if (true) {
        ComPtr<IAudioSessionManager2> mgr;
        if (SUCCEEDED(defDev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(mgr.GetAddressOf()))) && mgr) {
            ComPtr<IAudioSessionEnumerator> enumSess;
            if (SUCCEEDED(mgr->GetSessionEnumerator(&enumSess)) && enumSess) {
                auto procs = SnapshotProcesses();
                int count = 0;
                enumSess->GetCount(&count);
                for (int i = 0; i < count; ++i) {
                    ComPtr<IAudioSessionControl> ctrl;
                    if (FAILED(enumSess->GetSession(i, &ctrl)) || !ctrl) continue;
                    ComPtr<IAudioSessionControl2> ctrl2;
                    if (FAILED(ctrl.As(&ctrl2)) || !ctrl2) continue;
                    DWORD pid = 0;
                    if (FAILED(ctrl2->GetProcessId(&pid)) || pid == 0) continue;
                    uint32_t rootPid = ResolveSameExeRoot(pid, procs);

                    float targetPan = 0.0f;
                    bool touchedBefore = (s_lastAppPans.find(rootPid) != s_lastAppPans.end()) || (s_lastAppPans.find(pid) != s_lastAppPans.end());
                    auto it = wantedAppPans.find(rootPid);
                    if (it != wantedAppPans.end()) targetPan = it->second;
                    else {
                        auto it2 = wantedAppPans.find(pid);
                        if (it2 != wantedAppPans.end()) targetPan = it2->second;
                        else if (!touchedBefore) continue;
                    }

                    ComPtr<IChannelAudioVolume> chVol;
                    if (SUCCEEDED(ctrl.As(&chVol)) && chVol) {
                        UINT32 ch = 0;
                        if (SUCCEEDED(chVol->GetChannelCount(&ch)) && ch >= 2) {
                            float lBal = 1.0f, rBal = 1.0f;
                            panToLR(targetPan, lBal, rBal);
                            chVol->SetChannelVolume(0, lBal, nullptr);
                            chVol->SetChannelVolume(1, rBal, nullptr);
                        }
                    }
                }
            }
        }
        s_lastAppPans = std::move(wantedAppPans);
    }
}

} // namespace

extern "C" {

FM_API int32_t FM_Init() {
    {
        std::lock_guard<std::mutex> lk(g_engine.apiMutex);
        std::memset(&g_engine.telemetry, 0, sizeof(g_engine.telemetry));
        SafeCopyW(g_engine.telemetry.statusMessage, 256, L"Ready");
    }
    g_hwMonitor.Start();
    return 0;
}

FM_API void FM_Shutdown() {
    g_engine.mp4Recorder.Stop();
    g_engine.recorder.Stop();
    {
        std::lock_guard<std::mutex> lk(g_previewCapMutex);
        g_idlePreviewCapturer.Reset();
    }
    FM_Stop();
    g_hwMonitor.Stop();
}

FM_API int32_t FM_EnumDevices(int32_t dataFlow, FmDeviceInfo* outDevices, int32_t maxCount) {
    if (!outDevices || maxCount <= 0) return 0;
    ScopedCom com(COINIT_APARTMENTTHREADED);

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) return 0;

    EDataFlow flow = (dataFlow == 0) ? eRender : eCapture;
    std::wstring defaultId;
    ComPtr<IMMDevice> defDev;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, &defDev)) && defDev) {
        LPWSTR pId = nullptr;
        if (SUCCEEDED(defDev->GetId(&pId)) && pId) { defaultId = pId; CoTaskMemFree(pId); }
    }

    ComPtr<IMMDeviceCollection> coll;
    if (FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &coll)) || !coll) return 0;

    UINT count = 0;
    coll->GetCount(&count);
    int32_t written = 0;
    for (UINT i = 0; i < count && written < maxCount; ++i) {
        ComPtr<IMMDevice> dev;
        if (FAILED(coll->Item(i, &dev)) || !dev) continue;
        LPWSTR pId = nullptr;
        if (FAILED(dev->GetId(&pId)) || !pId) continue;
        std::wstring devId = pId; CoTaskMemFree(pId);

        std::wstring friendlyName = L"Audio Device";
        ComPtr<IPropertyStore> props;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props) {
            PROPVARIANT pv; PropVariantInit(&pv);
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) friendlyName = pv.pwszVal;
            PropVariantClear(&pv);
        }

        FmDeviceInfo& info = outDevices[written++];
        std::memset(&info, 0, sizeof(info));
        SafeCopyW(info.id, 256, devId);
        SafeCopyW(info.name, 256, friendlyName);
        info.isDefault = (devId == defaultId) ? 1 : 0;
        info.isVirtualCable = IsVirtualCableName(friendlyName) ? 1 : 0;
        info.isFlowMixer = IsFlowMixerName(friendlyName) ? 1 : 0;
    }
    return written;
}

FM_API int32_t FM_EnumAudioSessions(FmAudioSessionInfo* outSessions, int32_t maxCount) {
    if (!outSessions || maxCount <= 0) return 0;
    ScopedCom com(COINIT_APARTMENTTHREADED);

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) return 0;

    ComPtr<IMMDeviceCollection> devs;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devs)) || !devs) return 0;

    auto procMap = SnapshotProcesses();
    DWORD selfPid = GetCurrentProcessId();

    struct AggSession {
        uint32_t rootPid = 0, samplePid = 0;
        std::wstring procName, exePath, displayName;
        float peak = 0.0f;
        int32_t state = 0, isDiscord = 0;
    };
    std::unordered_map<uint32_t, AggSession> agg;

    UINT devCount = 0;
    devs->GetCount(&devCount);
    for (UINT d = 0; d < devCount; ++d) {
        ComPtr<IMMDevice> dev;
        if (FAILED(devs->Item(d, &dev)) || !dev) continue;
        ComPtr<IAudioSessionManager2> mgr;
        if (FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &mgr)) || !mgr) continue;
        ComPtr<IAudioSessionEnumerator> sessionEnum;
        if (FAILED(mgr->GetSessionEnumerator(&sessionEnum)) || !sessionEnum) continue;

        int sCount = 0;
        sessionEnum->GetCount(&sCount);
        for (int s = 0; s < sCount; ++s) {
            ComPtr<IAudioSessionControl> ctrl;
            if (FAILED(sessionEnum->GetSession(s, &ctrl)) || !ctrl) continue;
            ComPtr<IAudioSessionControl2> ctrl2;
            if (FAILED(ctrl.As(&ctrl2)) || !ctrl2) continue;
            if (ctrl2->IsSystemSoundsSession() == S_OK) continue;

            DWORD pid = 0;
            if (FAILED(ctrl2->GetProcessId(&pid)) || pid == 0 || pid == selfPid) continue;

            AudioSessionState st = AudioSessionStateInactive;
            ctrl->GetState(&st);

            float peak = 0.0f;
            ComPtr<IAudioMeterInformation> meter;
            if (SUCCEEDED(ctrl.As(&meter)) && meter) meter->GetPeakValue(&peak);

            uint32_t rootPid = ResolveSameExeRoot(pid, procMap);
            auto& entry = agg[rootPid];
            entry.rootPid = rootPid;
            entry.samplePid = pid;
            entry.peak = std::max(entry.peak, peak);
            if (st == AudioSessionStateActive) entry.state = 1;
            else if (entry.state == 0 && st == AudioSessionStateExpired) entry.state = 2;

            if (entry.procName.empty()) {
                auto pit = procMap.find(rootPid);
                if (pit != procMap.end()) entry.procName = pit->second.second;
                HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
                if (hProc) {
                    wchar_t pathBuf[520] = {}; DWORD sz = 520;
                    if (QueryFullProcessImageNameW(hProc, 0, pathBuf, &sz)) entry.exePath = pathBuf;
                    CloseHandle(hProc);
                }
                LPWSTR disp = nullptr;
                if (SUCCEEDED(ctrl->GetDisplayName(&disp)) && disp) {
                    std::wstring dstr = disp; CoTaskMemFree(disp);
                    if (!dstr.empty() && dstr[0] != L'@') entry.displayName = dstr;
                }
                if (entry.displayName.empty()) {
                    entry.displayName = entry.procName;
                    auto dot = entry.displayName.rfind(L'.');
                    if (dot != std::wstring::npos) entry.displayName.resize(dot);
                }
                entry.isDiscord = (_wcsicmp(entry.procName.c_str(), L"Discord.exe") == 0) ? 1 : 0;
            }
        }
    }

    std::vector<AggSession> list;
    list.reserve(agg.size());
    for (auto& kv : agg) list.push_back(std::move(kv.second));
    std::sort(list.begin(), list.end(), [](const AggSession& a, const AggSession& b) {
        if (a.state != b.state) return a.state == 1 || (a.state == 0 && b.state == 2);
        if (a.peak != b.peak) return a.peak > b.peak;
        return a.displayName < b.displayName;
    });

    int32_t written = 0;
    for (const auto& item : list) {
        if (written >= maxCount) break;
        FmAudioSessionInfo& out = outSessions[written++];
        std::memset(&out, 0, sizeof(out));
        out.pid = item.samplePid;
        out.rootPid = item.rootPid;
        SafeCopyW(out.processName, 128, item.procName);
        SafeCopyW(out.exePath, 520, item.exePath);
        SafeCopyW(out.displayName, 256, item.displayName);
        out.peakLevel = item.peak;
        out.state = item.state;
        out.isDiscord = item.isDiscord;
    }
    return written;
}

FM_API int32_t FM_StartMatrix(const FmMatrixConfig* config) {
    if (!config) return -1;
    std::lock_guard<std::mutex> lk(g_engine.apiMutex);
    if (g_engine.running.load()) {
        g_engine.stopMixer = true;
        if (g_engine.mixerThread.joinable()) g_engine.mixerThread.join();
        g_engine.running = false;
    }
    {
        std::lock_guard<std::mutex> clk(g_engine.configMutex);
        g_engine.config = *config;
    }
    g_engine.stopMixer = false;
    g_engine.running = true;
    ApplyWindowsSpatialBalance(*config, false);
    g_engine.mixerThread = std::thread(MatrixMixerLoop);
    return 0;
}

FM_API void FM_Stop() {
    std::lock_guard<std::mutex> lk(g_engine.apiMutex);
    if (g_engine.running.load()) {
        g_engine.stopMixer = true;
        if (g_engine.mixerThread.joinable()) g_engine.mixerThread.join();
        g_engine.running = false;
    }
    FmMatrixConfig empty{};
    ApplyWindowsSpatialBalance(empty, true);
}

FM_API int32_t FM_UpdateMatrix(const FmMatrixConfig* config) {
    if (!config) return -1;
    bool needRestart = false;
    {
        std::lock_guard<std::mutex> clk(g_engine.configMutex);
        const auto& old = g_engine.config;
        if (old.sourceCount != config->sourceCount || old.outputCount != config->outputCount) {
            needRestart = true;
        } else {
            for (int i = 0; i < config->sourceCount; ++i) {
                if (old.sources[i].kind != config->sources[i].kind ||
                    old.sources[i].targetPid != config->sources[i].targetPid ||
                    _wcsicmp(old.sources[i].deviceId, config->sources[i].deviceId) != 0 ||
                    _wcsicmp(old.sources[i].excludeExe, config->sources[i].excludeExe) != 0) {
                    needRestart = true; break;
                }
            }
            if (!needRestart) {
                for (int o = 0; o < config->outputCount; ++o) {
                    if (old.outputs[o].enabled != config->outputs[o].enabled ||
                        _wcsicmp(old.outputs[o].deviceId, config->outputs[o].deviceId) != 0) {
                        needRestart = true; break;
                    }
                }
            }
        }
        g_engine.config = *config;
    }
    if (needRestart && g_engine.running.load()) {
        FmMatrixConfig copy = *config;
        return FM_StartMatrix(&copy);
    }
    ApplyWindowsSpatialBalance(*config, false);
    return 0;
}

FM_API void FM_GetMatrixTelemetry(FmMatrixTelemetry* outTelemetry) {
    if (!outTelemetry) return;
    {
        std::lock_guard<std::mutex> clk(g_engine.configMutex);
        *outTelemetry = g_engine.telemetry;
    }
    auto hw = g_hwMonitor.GetSnapshot();
    outTelemetry->hwLeftPeak = hw.hwLeftPeak;
    outTelemetry->hwRightPeak = hw.hwRightPeak;
    outTelemetry->hwLeftVol = hw.hwLeftVol;
    outTelemetry->hwRightVol = hw.hwRightVol;
    outTelemetry->hwChannels = hw.hwChannels;
    outTelemetry->hwMuted = hw.hwMuted;
    outTelemetry->hwDeviceName[127] = L'\0';
    SafeCopyW(outTelemetry->hwDeviceName, 128, hw.hwDeviceName);

    // Keep Speakers/Hardware telemetry in leftWave/rightWave/leftPeak/rightPeak cleanly separated from Listener Virtual Mic (vcLeftWave/vcRightWave)
    outTelemetry->leftPeak = hw.hwLeftPeak;
    outTelemetry->rightPeak = hw.hwRightPeak;
    std::memcpy(outTelemetry->leftWave, hw.leftWave, sizeof(hw.leftWave));
    std::memcpy(outTelemetry->rightWave, hw.rightWave, sizeof(hw.rightWave));
}

FM_API int32_t FM_StartRecording(const wchar_t* filePath) {
    if (!filePath || !*filePath) return -1;
    return g_engine.recorder.Start(filePath) ? 0 : -2;
}

FM_API int32_t FM_StopRecording() {
    g_engine.recorder.Stop();
    return 0;
}

FM_API int32_t FM_EnumCaptureTargets(FmCaptureTargetInfo* outTargets, int32_t maxCount) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!outTargets || maxCount <= 0) return 0;
    int32_t count = 0;

    struct MonCtx { FmCaptureTargetInfo* arr; int32_t maxC; int32_t* cnt; int idx; };
    MonCtx mctx{outTargets, maxCount, &count, 0};
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hMon, HDC, LPRECT lprc, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<MonCtx*>(lp);
        if (*c->cnt >= c->maxC) return FALSE;
        MONITORINFOEXW mi{}; mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(hMon, &mi)) {
            FmCaptureTargetInfo& info = c->arr[(*c->cnt)++];
            std::memset(&info, 0, sizeof(info));
            info.handle = reinterpret_cast<uint64_t>(hMon);
            info.isMonitor = 1;
            info.width = mi.rcMonitor.right - mi.rcMonitor.left;
            info.height = mi.rcMonitor.bottom - mi.rcMonitor.top;
            c->idx++;
            bool isPri = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
            swprintf_s(info.title, 256, L"Display %d%ls (%dx%d)",
                       c->idx, isPri ? L" (Primary)" : L"", info.width, info.height);
            SafeCopyW(info.processName, 128, L"Screen");
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&mctx));

    struct WinCtx { FmCaptureTargetInfo* arr; int32_t maxC; int32_t* cnt; DWORD selfPid; };
    WinCtx wctx{outTargets, maxCount, &count, GetCurrentProcessId()};
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<WinCtx*>(lp);
        if (*c->cnt >= c->maxC) return FALSE;
        if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
        if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;
        LONG exStyle = GetWindowLongW(hwnd, GWL_EXSTYLE);
        if (exStyle & WS_EX_TOOLWINDOW) return TRUE;

        wchar_t titleBuf[256] = {};
        int len = GetWindowTextW(hwnd, titleBuf, 256);
        if (len <= 0) return TRUE;

        RECT r{};
        if (!GetWindowRect(hwnd, &r)) return TRUE;
        int w = r.right - r.left, h = r.bottom - r.top;
        if (w < 120 || h < 80) return TRUE;

        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == 0 || pid == c->selfPid) return TRUE;

        wchar_t procName[128] = {};
        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (hProc) {
            wchar_t full[520] = {}; DWORD sz = 520;
            if (QueryFullProcessImageNameW(hProc, 0, full, &sz)) {
                const wchar_t* slash = wcsrchr(full, L'\\');
                SafeCopyW(procName, 128, slash ? (slash + 1) : full);
            }
            CloseHandle(hProc);
        }
        if (_wcsicmp(procName, L"TextInputHost.exe") == 0 ||
            _wcsicmp(procName, L"ApplicationFrameHost.exe") == 0 && wcsstr(titleBuf, L"Settings") == nullptr && len == 0) {
            return TRUE;
        }

        FmCaptureTargetInfo& info = c->arr[(*c->cnt)++];
        std::memset(&info, 0, sizeof(info));
        info.handle = reinterpret_cast<uint64_t>(hwnd);
        info.isMonitor = 0;
        info.width = w;
        info.height = h;
        SafeCopyW(info.title, 256, titleBuf);
        SafeCopyW(info.processName, 128, procName);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&wctx));

    return count;
}

FM_API int32_t FM_StartVideoRecording(const wchar_t* filePath, const FmVideoRecConfig* cfg) {
    if (!filePath || !*filePath || !cfg) return -1;
    return g_engine.mp4Recorder.Start(filePath, *cfg) ? 0 : -2;
}

FM_API int32_t FM_StopVideoRecording() {
    g_engine.mp4Recorder.Stop();
    return 0;
}

FM_API int32_t FM_GrabPreviewFrame(int32_t mode, uint64_t targetHandle, int32_t maxW, int32_t maxH,
                                   uint8_t* outRgba, int32_t* outW, int32_t* outH) {
    if (!outRgba || !outW || !outH || maxW < 32 || maxH < 32) return -1;
    if (g_engine.mp4Recorder.IsActive()) {
        int pw = 0, ph = 0;
        if (g_engine.mp4Recorder.CopyLatestPreview(maxW, maxH, outRgba, pw, ph) && pw <= maxW && ph <= maxH) {
            *outW = pw; *outH = ph;
            return 0;
        }
    }

    RECT r{};
    if (!FrameCapturer::ResolveSourceRect(mode, targetHandle, r)) return -2;
    int sw = std::max(2, static_cast<int>(r.right - r.left));
    int sh = std::max(2, static_cast<int>(r.bottom - r.top));
    double sc = std::min(static_cast<double>(maxW) / sw, static_cast<double>(maxH) / sh);
    int dw = std::max(32, (static_cast<int>(sw * sc)) & ~1);
    int dh = std::max(32, (static_cast<int>(sh * sc)) & ~1);

    std::lock_guard<std::mutex> lk(g_previewCapMutex);
    const uint8_t* ptr = nullptr;
    int stride = 0;
    if (!g_idlePreviewCapturer.Capture(mode, targetHandle, dw, dh, true, ptr, stride) || !ptr) return -3;
    std::memcpy(outRgba, ptr, static_cast<size_t>(dw) * dh * 4);
    *outW = dw;
    *outH = dh;
    return 0;
}

FM_API int32_t FM_SetHardwareBalance(const wchar_t* deviceId, float pan, int32_t soloMode, int32_t hwMuted) {
    return g_hwMonitor.SetBalance(deviceId, pan, soloMode, hwMuted);
}

FM_API int32_t FM_SetHardwareMonitorTarget(const wchar_t* deviceId) {
    g_hwMonitor.SetTargetDevice(deviceId);
    return 0;
}

FM_API int32_t FM_PlayTestTone(const wchar_t* deviceId, int32_t channel) {
    return g_hwMonitor.PlayTestTone(deviceId, channel);
}

FM_API int32_t FM_RenameVirtualCableEndpoints(const wchar_t* inputName, const wchar_t* outputName) {
    ScopedCom com(COINIT_APARTMENTTHREADED);
    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
    if (FAILED(hr)) return hr;

    auto renameFlow = [&](EDataFlow flow, const wchar_t* matchSubstr, const wchar_t* newDesc) -> HRESULT {
        ComPtr<IMMDeviceCollection> coll;
        HRESULT r = enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &coll);
        if (FAILED(r) || !coll) return r;
        UINT cnt = 0; coll->GetCount(&cnt);
        for (UINT i = 0; i < cnt; ++i) {
            ComPtr<IMMDevice> dev;
            if (FAILED(coll->Item(i, &dev)) || !dev) continue;
            ComPtr<IPropertyStore> props;
            if (FAILED(dev->OpenPropertyStore(STGM_READWRITE, &props)) || !props) continue;
            PROPVARIANT pv; PropVariantInit(&pv);
            std::wstring name;
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) name = pv.pwszVal;
            PropVariantClear(&pv);

            if (ContainsInsensitive(name, L"VB-Audio") || ContainsInsensitive(name, matchSubstr) || ContainsInsensitive(name, L"FlowMixer")) {
                PROPVARIANT pvNew; PropVariantInit(&pvNew);
                pvNew.vt = VT_LPWSTR;
                pvNew.pwszVal = const_cast<LPWSTR>(newDesc);
                HRESULT hrSet = props->SetValue(PKEY_Device_DeviceDesc, pvNew);
                if (SUCCEEDED(hrSet)) props->Commit();
                return hrSet;
            }
        }
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    };
    HRESULT hr1 = renameFlow(eRender, L"CABLE Input", inputName ? inputName : L"FlowMixer Input");
    HRESULT hr2 = renameFlow(eCapture, L"CABLE Output", outputName ? outputName : L"FlowMixer Virtual Mic");
    return FAILED(hr1) ? hr1 : hr2;
}

} // extern "C"
