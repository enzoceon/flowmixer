<div align="center">

<img src="assets/hero-banner.svg" alt="FlowMixer Node Studio Animated Hero" width="100%" />

<br/>

[![Typing SVG](https://readme-typing-svg.demolab.com?font=JetBrains+Mono&weight=700&size=15&duration=2500&pause=850&color=00F5D4&center=true&vCenter=true&width=820&height=34&lines=Visual+Node+Audio+Router+%E2%80%A2+Per-App+WASAPI+Process+Loopback;8-Control+Sound+%26+Spatial+EQ+%E2%80%A2+Real+Hardware+%2B+Listener+L%2FR+Balance;Studio+Voice+DSP+%E2%80%A2+3-Band+Noise+Control+%2B+Live+Hear+Headphone+Sidetone;DXGI+GPU+Capture+%E2%80%A2+Catmull-Rom+1440p60+up+to+200+Mbps+BT.709+MP4)](https://github.com/enzoceon/flowmixer)

<p>
  <a href="https://github.com/enzoceon/flowmixer/releases/latest">
    <img src="https://img.shields.io/github/v/release/enzoceon/flowmixer?style=for-the-badge&label=DOWNLOAD%20PORTABLE&color=00F5D4&logo=windows&logoColor=070910" alt="Download Latest Release" />
  </a>
  <img src="https://img.shields.io/badge/Windows-10%20%2F%2011%20x64-0078D4?style=for-the-badge&logo=windows11&logoColor=white" />
  <img src="https://img.shields.io/badge/Engine-C%2B%2B20%20WASAPI%20%2B%20D3D11-00599C?style=for-the-badge&logo=cplusplus&logoColor=white" />
  <img src="https://img.shields.io/badge/Video-1440p60%20%E2%80%A2%20200%20Mbps-F43F8E?style=for-the-badge" />
  <img src="https://img.shields.io/badge/Audio-48%20kHz%2024--bit%20WAV-8B5CF6?style=for-the-badge" />
  <img src="https://img.shields.io/github/license/enzoceon/flowmixer?style=for-the-badge&color=38BDF8" />
</p>

<p>
  <a href="https://github.com/enzoceon/flowmixer/releases/latest"><strong>&#x2B07; Download FlowMixer Portable (.zip)</strong></a>
  &nbsp;&bull;&nbsp;
  <a href="#quick-install"><strong>Quick Install</strong></a>
  &nbsp;&bull;&nbsp;
  <a href="#architecture--signal-flow"><strong>Signal Flow</strong></a>
  &nbsp;&bull;&nbsp;
  <a href="#studio-workspaces"><strong>Studio Workspaces</strong></a>
  &nbsp;&bull;&nbsp;
  <a href="#technical-specifications"><strong>Specs</strong></a>
  &nbsp;&bull;&nbsp;
  <a href="#developer-guide--build-from-source"><strong>Build From Source</strong></a>
  &nbsp;&bull;&nbsp;
  <a href="#about-the-developer"><strong>About the Dev</strong></a>
</p>

</div>

<img src="assets/studio-wave-divider.svg" alt="" width="100%" />

## Why FlowMixer?

Most Windows audio routers either force clunky multi-window virtual cables with zero voice processing, or leave Discord listeners hearing distorted echoes while your screen recorder spits out washed-out blurry video.

**FlowMixer** unifies everything inside one responsive, dark-glass desktop studio powered by a custom **48 kHz C++20 WASAPI + Direct3D 11 native engine**:

- **Route any app independently** — send Spotify, browser tabs, or game audio cleanly to your **Virtual Mic**, **Speakers**, or **Recorder** while isolating voice apps like Discord (`Excl. Discord`).
- **Shape every frequency in real time** — dial in deep sub-bass, mid-range warmth, vocal presence, 3D surround, overdrive loudness, and real **hardware + listener Left/Center/Right channel balance**.
- **Hear yourself with studio clarity** — process your microphone through a full broadcast DSP rack and toggle instant **`Hear`** headphone monitoring straight from the titlebar.
- **Record crisp `1440p60` MP4s up to `200 Mbps`** — DXGI GPU capture with **16-tap Catmull-Rom bicubic scaling**, Full-Range `0–255` BT.709 color, and lossless `24-bit WAV` playback built right into the same deck.

<img src="assets/studio-wave-divider.svg" alt="" width="100%" />

## Quick Install

1. Download **`FlowMixer-v1.0.0-win-x64-Portable.zip`** from **[Releases](https://github.com/enzoceon/flowmixer/releases/latest)**.
2. Extract the archive anywhere and launch **`FlowMixer.exe`** *(everything required is bundled — no external .NET setup needed)*.
3. *(Optional for Discord / calls)* Click **Install Virtual Mic** in the top bar once to set up the bundled VB-Audio Virtual Cable device, then set **CABLE Output (VB-Audio Virtual Cable)** as your input device inside Discord, OBS, or Zoom.

<img src="assets/studio-wave-divider.svg" alt="" width="100%" />

## Architecture & Signal Flow

<div align="center">
  <img src="assets/signal-pipeline.svg" alt="FlowMixer Live Audio and Video Signal Architecture" width="100%" />
</div>

Every audio frame flows through a lock-free `48 kHz` stereo mixing matrix (`FlowMixerEngine.dll`) with zero sample-rate drift, while DXGI Desktop Duplication captures monitor/window surfaces directly on GPU for both `640×360` live UI preview and `H.264 High L5.2` encoding.

<img src="assets/studio-wave-divider.svg" alt="" width="100%" />

## Studio Workspaces

### 1. Playground — Visual Node Patchbay
- **Per-Application Process Loopback**: Capture individual running processes (`chrome.exe`, games, media players) or system-wide desktop audio excluding Discord (`All Desktop (Excl. Discord)`).
- **Drag-and-Wire Routing**: Drag glowing port dots between Source nodes and **Virtual Mic**, **Speakers**, or **Recording** nodes with live animated Bezier wires and per-node 22-bar real-time meters.
- **Instant Titlebar Controls**: One-click **Audio (`Live / Muted`)**, **Hear (`Hear / Muted`)**, **Mic (`Live / Muted`)**, **Always-on-Top Pin**, and **Minimize to System Tray**.

---

### 2. Sound & EQ + 3. Mic DSP Studio

<div align="center">
  <img src="assets/eq-dsp-showcase.svg" alt="FlowMixer 8-Control EQ, Hardware L/R Monitor and Voice DSP" width="100%" />
</div>

<table>
  <tr>
    <td width="50%" valign="top">
      <h4>Sound &amp; Spatial Equalizer</h4>
      <ul>
        <li><strong>8 Live DSP Shaping Controls</strong>: Bass, Mid-Range, Clarity, Treble, Loudness AGC, Room Ambience, 3D Surround, and Overdrive.</li>
        <li><strong>Real-Time Biquad Curve &amp; 32-Band FFT</strong>: Instant visual frequency response graph + animated per-band micro waveforms.</li>
        <li><strong>True Hardware + Listener L/C/R Balance</strong>: Simultaneously controls Virtual Mic stereo pan and physical Windows playback endpoints via <code>IAudioEndpointVolume</code> + persistent <code>IChannelAudioVolume</code> session routing, with built-in <strong>Test L</strong> / <strong>Test R</strong> diagnostic tone pings.</li>
        <li><strong>Anti-Clip Peak Limiter</strong>: Look-ahead gain reduction badge protects both local monitors and voice-chat listeners from clipping.</li>
      </ul>
    </td>
    <td width="50%" valign="top">
      <h4>Dedicated Mic Voice Studio</h4>
      <ul>
        <li><strong>Broadcast Tone Shaping</strong>: DC offset removal, selectable 80/120 Hz Voice High-Pass Filter, Warmth, Presence, Clarity, and Air sheen.</li>
        <li><strong>3-Band Adaptive Noise Control</strong>: Independent low-hum, mid-room, and high-hiss adaptive floor tracking + smooth threshold Noise Gate with open/closed LED telemetry.</li>
        <li><strong>Dynamics &amp; Auto-Ducking</strong>: Dynamic 5 kHz De-Esser, analog Tube Saturation, soft-knee Optical Compressor, and automatic background app ducking when speaking.</li>
        <li><strong>Direct <code>Hear</code> Monitor</strong>: Click <code>Hear</code> in the top bar or Mic tab to audition your exact processed voice live in headphones.</li>
      </ul>
    </td>
  </tr>
</table>

---

### 4. Studio Capture & 1440p60 Recorder

<div align="center">
  <img src="assets/recorder-showcase.svg" alt="FlowMixer 1440p60 200 Mbps Studio Recorder" width="100%" />
</div>

- **Unified Single-Screen Studio**: Capture Display, Application Window, or Lossless Stereo Audio with quick **1440p Studio**, **1080p60**, and **Audio** presets, live FPS/Drop/Bitrate pills, and mixed `System / Mic / Both` audio routing.
- **GPU Catmull-Rom Sharpening**: Exact `1:1` native pixel passthrough or 16-tap bicubic Catmull-Rom GPU scaling for crisp text and sharp edges when upscaling to `2560×1440 QHD`.
- **Up to `200 Mbps` Full-Range BT.709 H.264 L5.2**: Select `8M`, `15M`, `25M`, `40M`, `50M`, **`80M`**, **`120M`**, **`160M`**, or **`200M`** video bitrate paired with `192–320 kbps` AAC or `48 kHz / 24-bit WAV` audio.
- **Built-In Preview & Inline Player**: `640×360` GPU capture monitor, live audio visualizer bars, inline MP4/WAV playback deck with 72-bar seekable waveform, loop, `0.5x–2.0x` playback speed, and capture manager.

<img src="assets/studio-wave-divider.svg" alt="" width="100%" />

## Technical Specifications

| Subsystem | Implementation Details |
| :--- | :--- |
| **Audio Matrix Core** | `48 kHz` Stereo Float32 WASAPI Shared/Loopback + Process Loopback (`AUDCLNT_STREAMFLAGS_LOOPBACK` & `ActivateAudioInterfaceAsync`), Hermite resampling |
| **Hardware Balance** | `IAudioEndpointVolume` channel scalars + `IAudioSessionManager2` / `IChannelAudioVolume` periodic session balance sync |
| **Voice DSP Chain** | Biquad EQ filters + 3-band adaptive noise suppressor + RMS gate + 5 kHz dynamic de-esser + `tanh` saturation + optical compressor + auto-ducker |
| **Video Capture & Scale** | Direct3D 11 + DXGI `IDXGIOutputDuplication` (DWM `PrintWindow` & GDI `HALFTONE` fallback) + HLSL 16-tap Catmull-Rom shader |
| **Video Color & Encoding** | 4-worker persistent thread pool `BGRA -> NV12` Full-Range BT.709 (`0–255`) + Media Foundation H.264 High Profile Level 5.2 (`1–200 Mbps`) + AAC |
| **Desktop Interface** | .NET 9 WPF frameless host + Edge WebView2 zero-copy shared memory preview + 100% custom glass dropdowns, sliders, switches & tooltips |

<img src="assets/studio-wave-divider.svg" alt="" width="100%" />

## Developer Guide & Build From Source

> This section is for contributors modifying the C++ engine or WPF/WebView2 UI locally.

### Prerequisites
- **OS**: Windows 10 / 11 (`x64`)
- **C++ Toolchain**: Visual Studio 2022 (`vcvars64.bat`, C++20 toolchain + Windows SDK)
- **.NET SDK**: .NET 9 SDK (`net9.0-windows`)
- **Runtime**: Microsoft Edge WebView2 Runtime

### 1. Compile the Native C++ Audio & Video Engine
```bat
cd engine
build_engine.bat
```
Produces `engine\FlowMixerEngine.dll` from `engine\FlowMixerEngine.cpp`.

### 2. Publish the Portable Application
```powershell
dotnet publish "app\FlowMixer.csproj" -c Release -r win-x64 --self-contained true -o "dist"
```

### Repository Structure
```text
FlowMixer/
├── engine/
│   ├── FlowMixerEngine.cpp     # WASAPI matrix mixer, voice DSP, DXGI/D3D11 & MF MP4/WAV encoder
│   ├── FlowMixerEngine.h       # Native C ABI definitions
│   └── build_engine.bat        # MSVC x64 C++20 DLL compiler script
├── app/
│   ├── MainWindow.xaml(.cs)    # WPF host, WebView2 shared preview buffer & native resize chrome
│   ├── TrayMenuWindow.xaml(.cs)# Compact custom system tray menu
│   ├── NativeEngine.cs         # P/Invoke declarations for FlowMixerEngine.dll
│   ├── MixerModels.cs          # Patchbay, DSP & recording JSON state models
│   └── Assets/ui/              # Studio HTML/CSS/JS UI & custom tooltip/dropdown components
├── drivers/vbcable/            # Bundled VB-Audio Virtual Cable installer files
├── assets/                     # Animated GitHub SVG banners, diagrams & showcase graphics
└── .github/workflows/          # Automated Windows x64 MSVC + .NET 9 Release CI
```

<img src="assets/studio-wave-divider.svg" alt="" width="100%" />

## About the Developer

<div align="center">

<a href="https://github.com/enzoceon">
  <img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/terminal.svg" alt="Enzoceon — Vibecoder and Creative Developer" width="92%" />
</a>

<br/><br/>

<img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/h-connect.svg" alt="Connect with Enzoceon" width="100%" />

<br/>

<a href="mailto:hello@enzoceon.com"><img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/btn-email.svg" alt="Email" /></a>
<a href="https://x.com/enzoceon"><img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/btn-x.svg" alt="X" /></a>
<a href="https://youtube.com/@enzoceon"><img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/btn-youtube.svg" alt="YouTube" /></a>
<a href="https://instagram.com/enzoceon"><img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/btn-instagram.svg" alt="Instagram" /></a>
<a href="https://linkedin.com/in/enzoceon"><img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/btn-linkedin.svg" alt="LinkedIn" /></a>
<a href="https://discord.gg/s6hGbr4wRC"><img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/btn-discord.svg" alt="Discord" /></a>
<a href="https://behance.net/enzoceon"><img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/btn-behance.svg" alt="Behance" /></a>
<a href="https://bsky.app/profile/enzoceon"><img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/btn-bluesky.svg" alt="Bluesky" /></a>

<br/><br/>

<img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/h-support.svg" alt="Support Enzoceon" width="100%" />

<br/>

<a href="https://github.com/sponsors/Enzoceon"><img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/btn-sponsors.svg" alt="GitHub Sponsors" /></a>
<a href="https://ko-fi.com/enzoceon"><img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/btn-kofi.svg" alt="Ko-fi" /></a>
<a href="https://patreon.com/enzoceon"><img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/btn-patreon.svg" alt="Patreon" /></a>
<a href="https://paypal.me/enzoceon"><img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/btn-paypal.svg" alt="PayPal" /></a>

<br/><br/>

<img src="https://raw.githubusercontent.com/enzoceon/enzoceon/main/assets/footer.svg" alt="See you in the next ship. Made with caffeine, curiosity and questionable prompts." width="100%" />

<br/>
<sub>Released under the <a href="LICENSE">MIT License</a> &bull; Built by <a href="https://github.com/enzoceon">Enzoceon</a></sub>
</div>
