<div align="center">

<img src="assets/hero-banner.svg" alt="FlowMixer Animated Banner" width="100%" />

<br/>

[![Typing SVG](https://readme-typing-svg.demolab.com?font=JetBrains+Mono&weight=700&size=15&duration=2600&pause=900&color=00F5D4&center=true&vCenter=true&width=760&height=34&lines=Node+Audio+Playground+%E2%80%A2+Per-App+WASAPI+Loopback;Voice+DSP+Studio+%E2%80%A2+3-Band+Adaptive+Noise+Suppression;Zero-Copy+60FPS+DXGI+Capture+%E2%80%A2+Up+to+1440p60+%40+200+Mbps;Real+Hardware+L%2FR+Balance+%2B+Live+Hear+Headphone+Sidetone)](https://github.com/enzoceon/flowmixer)

<p>
  <a href="https://github.com/enzoceon/flowmixer/releases/latest">
    <img src="https://img.shields.io/github/v/release/enzoceon/flowmixer?style=for-the-badge&label=DOWNLOAD%20RELEASE&color=00F5D4&logo=windows&logoColor=070910" alt="Download Latest Release" />
  </a>
  <img src="https://img.shields.io/badge/.NET-9.0%20WPF-512BD4?style=for-the-badge&logo=dotnet&logoColor=white" />
  <img src="https://img.shields.io/badge/Engine-C%2B%2B20%20WASAPI%20%2B%20D3D11-00599C?style=for-the-badge&logo=cplusplus&logoColor=white" />
  <img src="https://img.shields.io/badge/Video-H.264%20L5.2%20%E2%80%A2%20200%20Mbps-F43F8E?style=for-the-badge" />
  <img src="https://img.shields.io/badge/Audio-48%20kHz%2024--bit%20WAV-8B5CF6?style=for-the-badge" />
  <img src="https://img.shields.io/github/license/enzoceon/flowmixer?style=for-the-badge&color=38BDF8" />
</p>

<p>
  <a href="https://github.com/enzoceon/flowmixer/releases/latest"><strong>&#x2B07; Download Portable Windows x64 (.zip)</strong></a>
  &nbsp;&bull;&nbsp;
  <a href="#build-from-source"><strong>Build From Source</strong></a>
  &nbsp;&bull;&nbsp;
  <a href="#architecture--live-signal-flow"><strong>Signal Architecture</strong></a>
</p>

</div>

<img src="assets/studio-wave-divider.svg" alt="" width="100%" />

## Quick Install (Portable Windows x64)

1. Download **`FlowMixer-v1.0.0-win-x64-Portable.zip`** from the **[Latest Releases](https://github.com/enzoceon/flowmixer/releases/latest)** page *(no separate .NET install required)*.
2. Extract anywhere and launch **`FlowMixer.exe`**.
3. *(Optional)* Click **Install Virtual Mic** in the top bar once to install the bundled VB-Audio Virtual Cable for isolated Discord / voice-call routing.

<img src="assets/studio-wave-divider.svg" alt="" width="100%" />

## Architecture & Live Signal Flow

<div align="center">
  <img src="assets/signal-pipeline.svg" alt="FlowMixer Audio and Video Signal Pipeline" width="100%" />
</div>

FlowMixer pairs a custom-engineered **C++20 native audio/video engine** (`FlowMixerEngine.dll`) with a **WPF + Edge WebView2 hardware-accelerated studio interface** (`FlowMixer.exe`) built to route desktop applications cleanly into Discord, calls, speakers, and ultra-high-bitrate local recordings — with zero bloat.

<img src="assets/studio-wave-divider.svg" alt="" width="100%" />

## Core Studio Workspaces

<table>
  <tr>
    <td width="50%" valign="top">
      <h3>1. Playground — Visual Node Patchbay</h3>
      <ul>
        <li><strong>Per-App WASAPI Process Loopback</strong>: Isolate or exclude Discord, browsers, games, or full desktop audio independently.</li>
        <li><strong>Interactive Drag &amp; Wire Matrix</strong>: Connect any Source node to <strong>Virtual Mic</strong>, <strong>Speakers</strong>, or <strong>Recorder</strong> with live animated Bezier signal wires.</li>
        <li><strong>Built-In VB-Cable Installer</strong>: One-click virtual audio device setup bundled under <code>drivers/vbcable/</code>.</li>
      </ul>
    </td>
    <td width="50%" valign="top">
      <h3>2. Sound &amp; EQ — Tone, Stage &amp; L/R Control</h3>
      <ul>
        <li><strong>8 Live DSP Shaping Controls</strong>: Bass, Mid-Range, Presence Clarity, Treble, Loudness, Room Ambience, Surround, and Overdrive.</li>
        <li><strong>Real Hardware + Listener L/R Balance</strong>: Adjust physical playback channel balance via Windows <code>IAudioEndpointVolume</code> + <code>IChannelAudioVolume</code> session persistence alongside Virtual Mic mix pan, plus <strong>Test L / Test R</strong> ping tones.</li>
        <li><strong>Anti-Clip Limiter &amp; Real-Time 32-Band FFT</strong>: Interactive EQ response curve + live L/R oscilloscope meters.</li>
      </ul>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <h3>3. Mic — Dedicated Voice DSP Chain</h3>
      <ul>
        <li><strong>Studio Voice Chain</strong>: DC blocker, Voice HPF (80 / 120 Hz), Warmth, Presence, Clarity, Air, <strong>3-Band Adaptive Noise Suppressor</strong>, Noise Gate, Dynamic De-Esser, Tube Saturation, Optical Compressor, and <strong>Auto-Ducking</strong>.</li>
        <li><strong>Instant Headphone Sidetone (<code>Hear</code>)</strong>: Top-bar toggle lets you hear your live processed voice immediately in your speakers/headphones.</li>
        <li><strong>16-Band Mic Spectrum</strong> &amp; RAW/OUT gain-reduction meters (NS, Comp, De-Ess, Duck).</li>
      </ul>
    </td>
    <td width="50%" valign="top">
      <h3>4. Recorder — 1440p60 GPU Capture &amp; Deck</h3>
      <ul>
        <li><strong>DXGI Desktop Duplication + 16-Tap Catmull-Rom GPU Scaling</strong>: Exact <code>1:1</code> native passthrough or edge-sharp upscaling to <code>1440p QHD</code>.</li>
        <li><strong>Full-Range BT.709 <code>0–255</code> H.264 L5.2 MP4</strong>: 4-worker persistent NV12 stripe converter + bitrate tiers from <code>8 Mbps</code> all the way to <strong><code>80 / 120 / 160 / 200 Mbps</code></strong> + lossless <code>24-bit 48 kHz WAV</code>.</li>
        <li><strong>All-in-One Studio Deck</strong>: <code>640x360</code> live preview canvas, live audio oscilloscope, inline seekable waveform player, and captures library.</li>
      </ul>
    </td>
  </tr>
</table>

<img src="assets/studio-wave-divider.svg" alt="" width="100%" />

## Custom UI Polish & Desktop UX

- **100% Custom Controls**: Zero native browser `<select>` elements or white OS `title=` tooltips — custom animated dropdowns, sliders, switches, pill toggles, and viewport-clamped dark-glass tooltips (`#flowTooltip`).
- **Frameless Precision Windowing**: Thin `1px` edge, flush perimeter edge/corner resizing, locked `1180x780` minimum size matching launch dimensions, Pin Always-on-Top button, and a minimal 3-item system tray menu (**Open FlowMixer**, **Pause/Resume Engine**, **Quit FlowMixer**).

<img src="assets/studio-wave-divider.svg" alt="" width="100%" />

## Build From Source

### Prerequisites
- Windows 10 / 11 (`x64`)
- Visual Studio 2022 (`vcvars64.bat` C++20 Desktop toolchain + Windows SDK)
- .NET 9 SDK (`net9.0-windows`)
- Microsoft Edge WebView2 Runtime

### 1. Build Native C++ Engine
```bat
cd engine
build_engine.bat
```

### 2. Build or Publish WPF Application
```powershell
dotnet publish "app\FlowMixer.csproj" -c Release -r win-x64 --self-contained false -o "dist"
```

### Project Layout
```text
FlowMixer/
├── engine/
│   ├── FlowMixerEngine.cpp   # WASAPI matrix, voice DSP, DXGI/D3D11 + Media Foundation MP4/WAV
│   ├── FlowMixerEngine.h     # Native C ABI exports
│   └── build_engine.bat      # MSVC C++20 DLL build script
├── app/
│   ├── MainWindow.xaml(.cs)  # WPF host, WebView2 shared preview buffer, Win32 resize chrome
│   ├── TrayMenuWindow.*      # Custom dark-glass system tray popup
│   ├── NativeEngine.cs       # P/Invoke bridge to FlowMixerEngine.dll
│   └── Assets/ui/            # HTML/CSS/JS studio interface & custom tooltip/dropdown engine
├── drivers/vbcable/          # Bundled VB-Audio Virtual Cable installer files
└── assets/                   # Animated SVG banners & pipeline diagrams
```
