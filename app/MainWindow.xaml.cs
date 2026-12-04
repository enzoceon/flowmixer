using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Interop;
using System.Windows.Threading;
using Microsoft.Web.WebView2.Core;
using Forms = System.Windows.Forms;

namespace FlowMixer;

public partial class MainWindow : Window
{
    private const int WM_NCLBUTTONDOWN = 0xA1;
    private const int HTCAPTION = 0x2;
    private const int WM_GETMINMAXINFO = 0x0024;
    private const int DWMWA_TRANSITIONS_FORCEDISABLED = 3;
    private const int DWMWA_WINDOW_CORNER_PREFERENCE = 33;
    private const int DWMWA_BORDER_COLOR = 34;

    [StructLayout(LayoutKind.Sequential)]
    private struct POINT { public int x, y; }

    [StructLayout(LayoutKind.Sequential)]
    private struct RECT { public int left, top, right, bottom; }

    [StructLayout(LayoutKind.Sequential)]
    private struct MINMAXINFO
    {
        public POINT ptReserved;
        public POINT ptMaxSize;
        public POINT ptMaxPosition;
        public POINT ptMinTrackSize;
        public POINT ptMaxTrackSize;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Auto)]
    private struct MONITORINFO
    {
        public int cbSize;
        public RECT rcMonitor;
        public RECT rcWork;
        public int dwFlags;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct GUITHREADINFO
    {
        public int cbSize;
        public int flags;
        public IntPtr hwndActive;
        public IntPtr hwndFocus;
        public IntPtr hwndCapture;
        public IntPtr hwndMenuOwner;
        public IntPtr hwndMoveSize;
        public IntPtr hwndCaret;
        public RECT rcCaret;
    }

    [DllImport("user32.dll")]
    private static extern bool ReleaseCapture();

    [DllImport("user32.dll")]
    private static extern IntPtr SendMessage(IntPtr hWnd, int Msg, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    private static extern bool GetCursorPos(out POINT lpPoint);

    [DllImport("user32.dll")]
    private static extern IntPtr WindowFromPoint(POINT Point);

    [DllImport("user32.dll")]
    private static extern bool GetGUIThreadInfo(uint idThread, ref GUITHREADINFO lpgui);

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);

    [DllImport("user32.dll")]
    private static extern bool AttachThreadInput(uint idAttach, uint idAttachTo, bool fAttach);

    [DllImport("kernel32.dll")]
    private static extern uint GetCurrentThreadId();

    [DllImport("user32.dll")]
    private static extern void SwitchToThisWindow(IntPtr hWnd, bool fAltTab);

    [DllImport("user32.dll")]
    private static extern IntPtr MonitorFromWindow(IntPtr hwnd, int dwFlags);

    [DllImport("user32.dll", CharSet = CharSet.Auto)]
    private static extern bool GetMonitorInfo(IntPtr hMonitor, ref MONITORINFO lpmi);

    [DllImport("dwmapi.dll")]
    private static extern int DwmSetWindowAttribute(IntPtr hwnd, int dwAttribute, ref int pvAttribute, int cbAttribute);

    private readonly PatchbayState _patchbay;
    private readonly EventWaitHandle _showWindowEvent;
    private readonly EventWaitHandle _ackWindowEvent;
    private readonly Dictionary<string, string> _iconCache = new(StringComparer.OrdinalIgnoreCase);
    private readonly HashSet<string> _iconPending = new(StringComparer.OrdinalIgnoreCase);
    private readonly JsonSerializerOptions _jsonOpts = new() { PropertyNamingPolicy = JsonNamingPolicy.CamelCase };

    private DispatcherTimer? _telemetryTimer;
    private DispatcherTimer? _sessionTimer;
    private DispatcherTimer? _previewTimer;
    private Forms.NotifyIcon? _trayIcon;
    private IntPtr _hwnd;
    private bool _webReady;
    private bool _splashDismissed;
    private DateTime _splashShownUtc = DateTime.UtcNow;
    private bool _isQuitting;
    private TrayMenuWindow? _trayPopup;
    private int _lastVirtualCableCount = -1;
    private Task? _audioInitTask;
    private bool _sessionPollBusy;
    private bool _previewActive;
    private bool _previewBusy;
    private string _currentRecordingPath = "";
    private readonly int[] _specInt = new int[32];
    private readonly int[] _srcWavesInt = new int[176];
    private readonly int[] _outWavesInt = new int[88];
    private readonly int[] _recWaveInt = new int[22];
    private readonly int[] _leftWaveInt = new int[32];
    private readonly int[] _rightWaveInt = new int[32];
    private readonly int[] _vcLeftWaveInt = new int[32];
    private readonly int[] _vcRightWaveInt = new int[32];
    private readonly int[] _micWaveInt = new int[32];
    private readonly int[] _micSpecInt = new int[16];
    private CoreWebView2SharedBuffer? _previewSharedBuf;
    private IntPtr _previewSharedPtr = IntPtr.Zero;

    private List<DeviceDto> _renderDevices = new();
    private List<DeviceDto> _captureDevices = new();
    private List<AudioSessionDto> _sessions = new();
    private List<CaptureTargetDto> _captureTargets = new();

    public MainWindow(EventWaitHandle showWindowEvent, EventWaitHandle ackWindowEvent)
    {
        _showWindowEvent = showWindowEvent;
        _ackWindowEvent = ackWindowEvent;
        _patchbay = PatchbayState.Load();
        InitializeComponent();
        Topmost = _patchbay.AlwaysOnTop;

        var icoPath = Path.Combine(AppContext.BaseDirectory, "Assets", "flowmixer.ico");
        if (File.Exists(icoPath))
        {
            try
            {
                Icon = System.Windows.Media.Imaging.BitmapFrame.Create(
                    new Uri(icoPath, UriKind.Absolute),
                    System.Windows.Media.Imaging.BitmapCreateOptions.None,
                    System.Windows.Media.Imaging.BitmapCacheOption.OnLoad);
            }
            catch { }
        }

        _audioInitTask = Task.Run(() =>
        {
            NativeEngine.FM_Init();
            RefreshDevicesInternal();
            RefreshSessionsInternal();
            RefreshCaptureTargetsInternal();
            EnsureDefaultPatchbay();
            if (_patchbay.AutoStartEngine)
            {
                StartEngine();
            }
        });

        Loaded += MainWindow_Loaded;
        Closing += MainWindow_Closing;
        SetupTrayIcon(icoPath);
        StartShowWindowWatcher();
        StateChanged += (_, _) =>
        {
            RootFrame.Padding = new Thickness(0);
            bool isMax = WindowState == WindowState.Maximized;
            RootFrame.BorderThickness = isMax ? new Thickness(0) : new Thickness(1);
            PostMessage(new { type = "windowState", maximized = isMax });
        };
    }

    private void StartShowWindowWatcher()
    {
        var t = new Thread(() =>
        {
            while (!_isQuitting)
            {
                if (_showWindowEvent.WaitOne(500))
                {
                    try
                    {
                        Dispatcher.Invoke(RestoreFromTray);
                        _ackWindowEvent.Set();
                    }
                    catch { }
                }
            }
        })
        { IsBackground = true };
        t.Start();
    }

    private void SetupTrayIcon(string icoPath)
    {
        _trayIcon = new Forms.NotifyIcon
        {
            Text = "FlowMixer",
            Visible = true
        };
        _trayIcon.Icon = File.Exists(icoPath) ? new Icon(icoPath) : SystemIcons.Application;
        _trayIcon.MouseUp += (_, e) =>
        {
            if (e.Button == Forms.MouseButtons.Right)
            {
                Dispatcher.Invoke(ShowCustomTrayMenu);
            }
            else if (e.Button == Forms.MouseButtons.Left)
            {
                Dispatcher.Invoke(RestoreFromTray);
            }
        };
        _trayIcon.DoubleClick += (_, _) => Dispatcher.Invoke(RestoreFromTray);
    }

    private void ShowCustomTrayMenu()
    {
        try { _trayPopup?.Close(); } catch { }
        NativeEngine.FM_GetMatrixTelemetry(out var tel);

        var popup = new TrayMenuWindow();
        popup.UpdateState(tel.Running != 0);
        popup.OpenRequested += RestoreFromTray;
        popup.ToggleEngineRequested += () =>
        {
            bool next = !_patchbay.AutoStartEngine;
            _patchbay.AutoStartEngine = next;
            _patchbay.Save();
            if (next) StartEngine();
            else StopEngine();
            PushFullStateToUi();
            PushTelemetryToUi();
        };
        popup.QuitRequested += QuitApplication;
        _trayPopup = popup;
        popup.ShowAtCursor();
    }

    private void BringToFront()
    {
        ShowInTaskbar = true;
        Show();
        if (WindowState == WindowState.Minimized) WindowState = WindowState.Normal;
        Activate();
        if (_hwnd != IntPtr.Zero) SwitchToThisWindow(_hwnd, true);
        if (_trayIcon != null) _trayIcon.Visible = true;
    }

    private void RestoreFromTray()
    {
        BringToFront();
    }

    private void QuitApplication()
    {
        _isQuitting = true;
        _telemetryTimer?.Stop();
        _sessionTimer?.Stop();
        _previewTimer?.Stop();
        NativeEngine.FM_Shutdown();
        if (_trayIcon != null)
        {
            _trayIcon.Visible = false;
            _trayIcon.Dispose();
        }
        System.Windows.Application.Current.Shutdown();
    }

    private void DismissSplashOverlay()
    {
        if (_splashDismissed) return;
        _splashDismissed = true;
        SplashStatusText.Text = "Studio Ready";
        var anim = new System.Windows.Media.Animation.DoubleAnimation(1, 0, TimeSpan.FromMilliseconds(220))
        {
            EasingFunction = new System.Windows.Media.Animation.CubicEase { EasingMode = System.Windows.Media.Animation.EasingMode.EaseOut }
        };
        anim.Completed += (_, _) =>
        {
            WebView.Visibility = Visibility.Visible;
            SplashOverlay.Visibility = Visibility.Collapsed;
            SplashOverlay.IsHitTestVisible = false;
        };
        SplashOverlay.BeginAnimation(OpacityProperty, anim);
    }

    protected override void OnSourceInitialized(EventArgs e)
    {
        base.OnSourceInitialized(e);
        var h = new WindowInteropHelper(this).Handle;
        if (h != IntPtr.Zero)
        {
            int disableTrans = 0;
            DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, ref disableTrans, sizeof(int));
            int roundPref = 2; // DWMWCP_ROUND
            DwmSetWindowAttribute(h, DWMWA_WINDOW_CORNER_PREFERENCE, ref roundPref, sizeof(int));
            uint noBorder = 0xFFFFFFFE; // DWMWA_COLOR_NONE
            int borderAttr = unchecked((int)noBorder);
            DwmSetWindowAttribute(h, DWMWA_BORDER_COLOR, ref borderAttr, sizeof(int));
        }
    }

    private async void MainWindow_Loaded(object sender, RoutedEventArgs e)
    {
        _splashShownUtc = DateTime.UtcNow;
        _hwnd = new WindowInteropHelper(this).Handle;
        var source = HwndSource.FromHwnd(_hwnd);
        source?.AddHook(WndProc);

        ShowInTaskbar = true;
        BringToFront();

        SplashStatusText.Text = "Warming Audio Playground...";

        var userDataDir = Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "FlowMixer", "WebView2");
        Directory.CreateDirectory(userDataDir);

        var env = await CoreWebView2Environment.CreateAsync(null, userDataDir);
        await WebView.EnsureCoreWebView2Async(env);

        _previewSharedBuf = env.CreateSharedBuffer(640 * 360 * 4);
        _previewSharedPtr = _previewSharedBuf.Buffer;

        if (_audioInitTask != null) await _audioInitTask;
        if (!string.IsNullOrEmpty(_patchbay.Dsp.HwMonitorDeviceId))
        {
            NativeEngine.FM_SetHardwareMonitorTarget(_patchbay.Dsp.HwMonitorDeviceId);
        }

        var uiFolder = Path.Combine(AppContext.BaseDirectory, "Assets", "ui");
        WebView.CoreWebView2.SetVirtualHostNameToFolderMapping(
            "flowmixer.local",
            uiFolder,
            CoreWebView2HostResourceAccessKind.Allow);
        UpdateRecordingsVirtualHost();

        WebView.CoreWebView2.Settings.AreDefaultContextMenusEnabled = false;
        WebView.CoreWebView2.Settings.AreDevToolsEnabled = false;
        WebView.CoreWebView2.Settings.IsStatusBarEnabled = false;
        WebView.CoreWebView2.Settings.IsZoomControlEnabled = false;

        WebView.CoreWebView2.WebMessageReceived += CoreWebView2_WebMessageReceived;
        WebView.CoreWebView2.NavigationCompleted += async (_, _) =>
        {
            _webReady = true;
            if (_previewSharedBuf != null)
            {
                WebView.CoreWebView2.PostSharedBufferToScript(_previewSharedBuf, CoreWebView2SharedBufferAccess.ReadOnly, "{\"kind\":\"preview\"}");
            }
            PushFullStateToUi();
            double elapsedMs = (DateTime.UtcNow - _splashShownUtc).TotalMilliseconds;
            int remainMs = Math.Max(80, (int)Math.Ceiling(2000.0 - elapsedMs));
            await Task.Delay(remainMs);
            DismissSplashOverlay();
        };

        WebView.CoreWebView2.Navigate("https://flowmixer.local/index.html");
        _ = Task.Delay(3500).ContinueWith(_ => Dispatcher.Invoke(DismissSplashOverlay));

        _telemetryTimer = new DispatcherTimer(DispatcherPriority.Normal)
        {
            Interval = TimeSpan.FromMilliseconds(16)
        };
        _telemetryTimer.Tick += (_, _) =>
        {
            if (IsVisible && WindowState != WindowState.Minimized)
            {
                PushTelemetryToUi();
            }
        };
        _telemetryTimer.Start();

        _sessionTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(1600) };
        _sessionTimer.Tick += async (_, _) =>
        {
            if (_sessionPollBusy || !IsVisible || WindowState == WindowState.Minimized) return;
            _sessionPollBusy = true;
            try
            {
                int prevVc = _lastVirtualCableCount;
                await Task.Run(() =>
                {
                    RefreshDevicesInternal();
                    RefreshSessionsInternal();
                });
                if (_lastVirtualCableCount != prevVc)
                {
                    PushFullStateToUi();
                    if (_lastVirtualCableCount > 0 && _patchbay.AutoStartEngine) StartEngine();
                }
                else if (_webReady)
                {
                    PostMessage(new { type = "sessions", sessions = _sessions });
                }
            }
            finally
            {
                _sessionPollBusy = false;
            }
        };
        _sessionTimer.Start();

        _previewTimer = new DispatcherTimer(DispatcherPriority.Render)
        {
            Interval = TimeSpan.FromMilliseconds(20)
        };
        _previewTimer.Tick += async (_, _) =>
        {
            if (!_previewActive || _previewBusy || !_webReady || _previewSharedPtr == IntPtr.Zero || !IsVisible || WindowState == WindowState.Minimized) return;
            var recCfg = _patchbay.Record;
            if (recCfg.Mode == "audio") return;
            _previewBusy = true;
            try
            {
                int mode = recCfg.Mode == "window" ? 2 : 1;
                ulong handle = ulong.TryParse(recCfg.TargetHandle, out var hVal) ? hVal : 0UL;
                var ptr = _previewSharedPtr;
                var (ok, w, h) = await Task.Run(() =>
                {
                    int rc = NativeEngine.FM_GrabPreviewFrame(mode, handle, 640, 360, ptr, out int pw, out int ph);
                    return (rc == 0 && pw > 0 && ph > 0, pw, ph);
                });
                if (ok && _previewActive)
                {
                    PostMessage(new { type = "previewTick", w, h });
                }
            }
            finally
            {
                _previewBusy = false;
            }
        };
        _previewTimer.Start();
    }

    private IntPtr WndProc(IntPtr hwnd, int msg, IntPtr wParam, IntPtr lParam, ref bool handled)
    {
        if (msg == WM_GETMINMAXINFO && lParam != IntPtr.Zero)
        {
            var mmi = Marshal.PtrToStructure<MINMAXINFO>(lParam);
            IntPtr mon = MonitorFromWindow(hwnd, 2 /* MONITOR_DEFAULTTONEAREST */);
            if (mon != IntPtr.Zero)
            {
                var mi = new MONITORINFO { cbSize = Marshal.SizeOf<MONITORINFO>() };
                if (GetMonitorInfo(mon, ref mi))
                {
                    double scaleX = 1.0, scaleY = 1.0;
                    var src = PresentationSource.FromVisual(this);
                    if (src?.CompositionTarget != null)
                    {
                        scaleX = src.CompositionTarget.TransformToDevice.M11;
                        scaleY = src.CompositionTarget.TransformToDevice.M22;
                    }
                    int workW = Math.Abs(mi.rcWork.right - mi.rcWork.left);
                    int workH = Math.Abs(mi.rcWork.bottom - mi.rcWork.top);
                    mmi.ptMinTrackSize.x = Math.Min(workW, (int)Math.Ceiling(MinWidth * scaleX));
                    mmi.ptMinTrackSize.y = Math.Min(workH, (int)Math.Ceiling(MinHeight * scaleY));
                    mmi.ptMaxPosition.x = Math.Abs(mi.rcWork.left - mi.rcMonitor.left);
                    mmi.ptMaxPosition.y = Math.Abs(mi.rcWork.top - mi.rcMonitor.top);
                    mmi.ptMaxSize.x = workW;
                    mmi.ptMaxSize.y = workH;
                    Marshal.StructureToPtr(mmi, lParam, true);
                    handled = true;
                    return IntPtr.Zero;
                }
            }
        }
        return IntPtr.Zero;
    }

    private async void HideToTrayAnimated()
    {
        WindowState = WindowState.Minimized;
        await Task.Delay(175);
        if (WindowState == WindowState.Minimized && _patchbay.MinimizeToTray && !_isQuitting)
        {
            Hide();
            if (_trayIcon != null) _trayIcon.Visible = true;
        }
    }

    private void MainWindow_Closing(object? sender, System.ComponentModel.CancelEventArgs e)
    {
        if (!_isQuitting && _patchbay.MinimizeToTray)
        {
            e.Cancel = true;
            HideToTrayAnimated();
            return;
        }
        _isQuitting = true;
        _telemetryTimer?.Stop();
        _sessionTimer?.Stop();
        _previewTimer?.Stop();
        _previewSharedPtr = IntPtr.Zero;
        _previewSharedBuf?.Dispose();
        _previewSharedBuf = null;
        NativeEngine.FM_Shutdown();
        if (_trayIcon != null)
        {
            _trayIcon.Visible = false;
            _trayIcon.Dispose();
        }
        System.Windows.Application.Current.Shutdown();
    }

    private void ToggleMediaMute()
    {
        var media = _patchbay.Sources.Where(s => s.Kind != (int)FmSourceKind.Microphone).ToList();
        bool anyUnmuted = media.Any(s => !s.Muted);
        foreach (var s in media) s.Muted = anyUnmuted;
        _patchbay.Save();
        ApplyLiveMatrix();
        PushFullStateToUi();
    }

    private void ToggleMicMute()
    {
        var mics = _patchbay.Sources.Where(s => s.Kind == (int)FmSourceKind.Microphone).ToList();
        bool anyUnmuted = mics.Any(s => !s.Muted);
        foreach (var s in mics) s.Muted = anyUnmuted;
        _patchbay.Save();
        ApplyLiveMatrix();
        PushFullStateToUi();
    }

    private void EnsureDefaultPatchbay()
    {
        if (_patchbay.Sources.Count > 0 && _patchbay.Outputs.Count > 0)
        {
            // Refresh virtual cable output device ID if needed
            var vcOut = _renderDevices.FirstOrDefault(d => d.IsVirtualCable && !d.Name.Contains("16ch", StringComparison.OrdinalIgnoreCase))
                     ?? _renderDevices.FirstOrDefault(d => d.IsVirtualCable);
            if (vcOut != null)
            {
                var vcNode = _patchbay.Outputs.FirstOrDefault(o => o.Id == "out_vc");
                if (vcNode != null && (string.IsNullOrEmpty(vcNode.DeviceId) || !_renderDevices.Any(d => d.Id == vcNode.DeviceId) || vcNode.Subtitle.Contains("16ch", StringComparison.OrdinalIgnoreCase)))
                {
                    vcNode.DeviceId = vcOut.Id;
                    vcNode.Subtitle = vcOut.Name;
                }
            }
            return;
        }

        var vc = _renderDevices.FirstOrDefault(d => d.IsVirtualCable && !d.Name.Contains("16ch", StringComparison.OrdinalIgnoreCase))
              ?? _renderDevices.FirstOrDefault(d => d.IsVirtualCable);
        var speaker = _renderDevices.FirstOrDefault(d => !d.IsVirtualCable && d.IsDefault)
                   ?? _renderDevices.FirstOrDefault(d => !d.IsVirtualCable);
        var mic = _captureDevices.FirstOrDefault(d => !d.IsVirtualCable && d.IsDefault)
               ?? _captureDevices.FirstOrDefault(d => !d.IsVirtualCable)
               ?? _captureDevices.FirstOrDefault();

        _patchbay.Sources = new List<PatchSourceDto>
        {
            new()
            {
                Id = "src_desktop",
                Kind = (int)FmSourceKind.AllDesktop,
                Title = "All Desktop Audio",
                Subtitle = "Apps & Media (Voice Excluded)",
                ExcludeExe = "Discord.exe",
                Volume = 0.85f,
                Accent = "#00f5d4",
                X = 42, Y = 44,
                Connections = new List<string> { "out_vc", "out_rec" }
            },
            new()
            {
                Id = "src_mic",
                Kind = (int)FmSourceKind.Microphone,
                Title = "Microphone",
                Subtitle = mic?.Name ?? "Default Microphone",
                DeviceId = mic?.Id ?? "",
                Volume = 1.0f,
                Accent = "#f59e0b",
                X = 42, Y = 278,
                Connections = new List<string> { "out_vc" }
            }
        };

        _patchbay.Outputs = new List<PatchOutputDto>
        {
            new()
            {
                Id = "out_vc",
                Title = "Virtual Mic",
                Subtitle = vc?.Name ?? "CABLE Input (Install Driver)",
                DeviceId = vc?.Id ?? "",
                Volume = 1.0f,
                Enabled = true,
                Accent = "#8b5cf6",
                X = 720, Y = 36
            },
            new()
            {
                Id = "out_spk",
                Title = "Speakers / Monitor",
                Subtitle = speaker?.Name ?? "Default Speakers",
                DeviceId = speaker?.Id ?? "",
                Volume = 0.75f,
                Enabled = true,
                Accent = "#38bdf8",
                X = 720, Y = 200
            },
            new()
            {
                Id = "out_rec",
                IsRecorder = true,
                Title = "Recording",
                Subtitle = "Lossless 24-bit WAV",
                Volume = 1.0f,
                Enabled = true,
                Accent = "#f43f8e",
                X = 720, Y = 364
            }
        };
        _patchbay.Save();
    }

    private void RefreshDevicesInternal()
    {
        var rawRender = new FmDeviceInfo[32];
        int rCount = NativeEngine.FM_EnumDevices(0, rawRender, 32);
        _renderDevices = Enumerable.Range(0, rCount).Select(i => new DeviceDto
        {
            Id = rawRender[i].Id ?? "",
            Name = rawRender[i].Name ?? "",
            IsDefault = rawRender[i].IsDefault != 0,
            IsVirtualCable = rawRender[i].IsVirtualCable != 0,
            IsFlowMixer = rawRender[i].IsFlowMixer != 0
        }).ToList();

        var rawCap = new FmDeviceInfo[32];
        int cCount = NativeEngine.FM_EnumDevices(1, rawCap, 32);
        _captureDevices = Enumerable.Range(0, cCount).Select(i => new DeviceDto
        {
            Id = rawCap[i].Id ?? "",
            Name = rawCap[i].Name ?? "",
            IsDefault = rawCap[i].IsDefault != 0,
            IsVirtualCable = rawCap[i].IsVirtualCable != 0,
            IsFlowMixer = rawCap[i].IsFlowMixer != 0
        }).ToList();

        _lastVirtualCableCount = _renderDevices.Count(d => d.IsVirtualCable);
    }

    private void RefreshSessionsInternal()
    {
        var raw = new FmAudioSessionInfo[64];
        int count = NativeEngine.FM_EnumAudioSessions(raw, 64);
        var list = new List<AudioSessionDto>(count);
        for (int i = 0; i < count; i++)
        {
            var s = raw[i];
            list.Add(new AudioSessionDto
            {
                Pid = s.Pid,
                RootPid = s.RootPid,
                ProcessName = s.ProcessName ?? "",
                DisplayName = s.DisplayName ?? "",
                PeakLevel = s.PeakLevel,
                State = s.State,
                IsDiscord = s.IsDiscord != 0,
                IconDataUrl = GetAppIconDataUrl(s.ExePath ?? "")
            });
        }
        _sessions = list;
    }

    private void RefreshCaptureTargetsInternal()
    {
        var raw = new FmCaptureTargetInfo[64];
        int count = NativeEngine.FM_EnumCaptureTargets(raw, 64);
        var list = new List<CaptureTargetDto>(count);
        for (int i = 0; i < count; i++)
        {
            var t = raw[i];
            string proc = t.ProcessName ?? "";
            string ico = "";
            if (t.IsMonitor == 0 && !string.IsNullOrEmpty(proc))
            {
                var match = _sessions.FirstOrDefault(s =>
                    string.Equals(s.ProcessName, proc, StringComparison.OrdinalIgnoreCase) && !string.IsNullOrEmpty(s.IconDataUrl));
                if (match != null) ico = match.IconDataUrl;
            }
            list.Add(new CaptureTargetDto
            {
                Handle = t.Handle.ToString(),
                IsMonitor = t.IsMonitor != 0,
                Width = t.Width,
                Height = t.Height,
                Title = t.Title ?? "",
                ProcessName = proc,
                IconDataUrl = ico
            });
        }
        _captureTargets = list;
    }

    private void StartConfiguredRecording()
    {
        Directory.CreateDirectory(_patchbay.RecordingFolder);
        var rec = _patchbay.Record ?? new RecordSettingsDto();
        if (rec.Mode == "screen" || rec.Mode == "window")
        {
            ulong handle = ulong.TryParse(rec.TargetHandle, out var hVal) ? hVal : 0UL;
            if (rec.Mode == "window" && handle == 0)
            {
                var firstWin = _captureTargets.FirstOrDefault(t => !t.IsMonitor);
                if (firstWin != null && ulong.TryParse(firstWin.Handle, out var fw)) handle = fw;
            }
            if (rec.Mode == "screen" && handle == 0)
            {
                var firstMon = _captureTargets.FirstOrDefault(t => t.IsMonitor);
                if (firstMon != null && ulong.TryParse(firstMon.Handle, out var fm)) handle = fm;
            }

            (int tw, int th) = rec.Resolution switch
            {
                "720p" => (1280, 720),
                "1080p" => (1920, 1080),
                "1440p" => (2560, 1440),
                _ => (0, 0)
            };

            var cfg = new FmVideoRecConfig
            {
                Mode = rec.Mode == "window" ? 2 : 1,
                TargetHandle = handle,
                TargetWidth = tw,
                TargetHeight = th,
                Fps = Math.Clamp(rec.Fps > 0 ? rec.Fps : 60, 15, 60),
                VideoBitrateKbps = Math.Clamp(rec.VideoBitrateKbps > 0 ? rec.VideoBitrateKbps : 25000, 1000, 250000),
                AudioBitrateKbps = Math.Clamp(rec.AudioBitrateKbps > 0 ? rec.AudioBitrateKbps : 320, 96, 320)
            };

            _currentRecordingPath = Path.Combine(
                _patchbay.RecordingFolder,
                $"FlowMixer_{DateTime.Now:yyyy-MM-dd_HH-mm-ss}.mp4");

            int rc = NativeEngine.FM_StartVideoRecording(_currentRecordingPath, ref cfg);
            if (rc == 0)
                PostMessage(new { type = "toast", level = "success", text = $"Video recording started: {Path.GetFileName(_currentRecordingPath)}" });
            else
                PostMessage(new { type = "toast", level = "error", text = "Failed to start MP4 video encoder. Check target window." });
        }
        else
        {
            _currentRecordingPath = Path.Combine(
                _patchbay.RecordingFolder,
                $"FlowMixer_{DateTime.Now:yyyy-MM-dd_HH-mm-ss}.wav");
            int rc = NativeEngine.FM_StartRecording(_currentRecordingPath);
            if (rc == 0)
                PostMessage(new { type = "toast", level = "success", text = $"Audio recording started: {Path.GetFileName(_currentRecordingPath)}" });
            else
                PostMessage(new { type = "toast", level = "error", text = "Failed to create WAV recording file." });
        }
        PushTelemetryToUi();
    }

    private void StopActiveRecording()
    {
        NativeEngine.FM_StopVideoRecording();
        NativeEngine.FM_StopRecording();
        _currentRecordingPath = "";
        PostMessage(new { type = "recordings", recordings = ScanRecordings() });
        PostMessage(new { type = "toast", level = "success", text = "Recording saved!" });
        PushTelemetryToUi();
    }

    private string GetAppIconDataUrl(string exePath)
    {
        if (string.IsNullOrEmpty(exePath)) return "";
        lock (_iconCache)
        {
            if (_iconCache.TryGetValue(exePath, out var cached)) return cached;
            if (!_iconPending.Add(exePath)) return "";
        }
        _ = Task.Run(() =>
        {
            string url = "";
            try
            {
                if (File.Exists(exePath))
                {
                    using var ico = System.Drawing.Icon.ExtractAssociatedIcon(exePath);
                    if (ico != null)
                    {
                        using var bmp = ico.ToBitmap();
                        using var ms = new MemoryStream();
                        bmp.Save(ms, ImageFormat.Png);
                        url = "data:image/png;base64," + Convert.ToBase64String(ms.ToArray());
                    }
                }
            }
            catch { }
            lock (_iconCache)
            {
                _iconCache[exePath] = url;
                _iconPending.Remove(exePath);
            }
        });
        return "";
    }

    private FmMatrixConfig BuildNativeMatrix()
    {
        var cfg = new FmMatrixConfig
        {
            Sources = new FmSourceNode[8],
            Outputs = new FmOutputNode[4],
            Dsp = new FmDspConfig
            {
                BassDb = _patchbay.Dsp.BassDb,
                MicPresenceDb = _patchbay.Dsp.MicPresenceDb,
                TrebleDb = _patchbay.Dsp.TrebleDb,
                Loudness = _patchbay.Dsp.Loudness,
                MicNoiseGateDb = _patchbay.Dsp.MicNoiseGateDb,
                AutoDuckEnabled = _patchbay.Dsp.AutoDuckEnabled ? 1 : 0,
                AutoDuckAmount = _patchbay.Dsp.AutoDuckAmount,
                LimiterEnabled = _patchbay.Dsp.LimiterEnabled ? 1 : 0,
                StereoWidth = _patchbay.Dsp.StereoWidth,
                MasterPan = _patchbay.Dsp.MasterPan,
                EqBypass = _patchbay.Dsp.EqBypass ? 1 : 0,
                VoiceHpfHz = _patchbay.Dsp.VoiceHpfHz,
                SwapLR = _patchbay.Dsp.SwapLR ? 1 : 0,
                MonoSum = _patchbay.Dsp.MonoSum ? 1 : 0,
                VirtualSoloMode = _patchbay.Dsp.VirtualSoloMode,
                MonitorListener = _patchbay.Dsp.MonitorListener ? 1 : 0,
                MidDb = _patchbay.Dsp.MidDb,
                MicWarmthDb = _patchbay.Dsp.MicWarmthDb,
                MicAirDb = _patchbay.Dsp.MicAirDb,
                MicCompAmount = _patchbay.Dsp.MicCompAmount,
                MicDeEssAmount = _patchbay.Dsp.MicDeEssAmount,
                MicBypass = _patchbay.Dsp.MicBypass ? 1 : 0,
                MicMonitorSelf = _patchbay.Dsp.MicMonitorSelf ? 1 : 0,
                ClarityDb = _patchbay.Dsp.ClarityDb,
                Ambience = _patchbay.Dsp.Ambience,
                Surround = _patchbay.Dsp.Surround,
                ExtremeLoudness = _patchbay.Dsp.ExtremeLoudness,
                MicClarityDb = _patchbay.Dsp.MicClarityDb,
                MicNoiseSuppress = _patchbay.Dsp.MicNoiseSuppress,
                MicSaturation = _patchbay.Dsp.MicSaturation
            }
        };

        var hwOutputs = _patchbay.Outputs.Where(o => !o.IsRecorder).Take(4).ToList();
        var recOutput = _patchbay.Outputs.FirstOrDefault(o => o.IsRecorder);
        cfg.OutputCount = hwOutputs.Count;
        for (int o = 0; o < hwOutputs.Count; o++)
        {
            var outNode = hwOutputs[o];
            bool forceSpk = (o > 0 && _patchbay.Dsp.MicMonitorSelf);
            cfg.Outputs[o] = new FmOutputNode
            {
                DeviceId = outNode.DeviceId ?? "",
                Volume = forceSpk && outNode.Volume < 0.5f ? 0.85f : outNode.Volume,
                Muted = forceSpk ? 0 : (outNode.Muted ? 1 : 0),
                Enabled = forceSpk ? 1 : (outNode.Enabled ? 1 : 0)
            };
        }
        // Guarantee a physical speaker output slot (slot 1) when Hear Myself is enabled even if user removed Speaker node
        if (hwOutputs.Count == 1 && _patchbay.Dsp.MicMonitorSelf)
        {
            cfg.Outputs[1] = new FmOutputNode
            {
                DeviceId = _patchbay.Dsp.HwMonitorDeviceId ?? "",
                Volume = 1.0f,
                Muted = 0,
                Enabled = 1
            };
            cfg.OutputCount = 2;
        }

        var activeSources = _patchbay.Sources.Take(8).ToList();
        cfg.SourceCount = activeSources.Count;
        for (int s = 0; s < activeSources.Count; s++)
        {
            var srcNode = activeSources[s];
            uint pid = 0;
            if (srcNode.Kind == (int)FmSourceKind.Process && !string.IsNullOrEmpty(srcNode.ProcessName))
            {
                var sess = _sessions.FirstOrDefault(x => string.Equals(x.ProcessName, srcNode.ProcessName, StringComparison.OrdinalIgnoreCase));
                if (sess != null) pid = sess.RootPid;
            }

            uint mask = 0;
            for (int o = 0; o < hwOutputs.Count; o++)
            {
                if (srcNode.Connections.Contains(hwOutputs[o].Id)) mask |= (1u << o);
            }
            if (recOutput != null && srcNode.Connections.Contains(recOutput.Id))
            {
                mask |= (1u << 4);
            }

            cfg.Sources[s] = new FmSourceNode
            {
                Kind = srcNode.Kind,
                TargetPid = pid,
                DeviceId = srcNode.DeviceId ?? "",
                ExcludeExe = srcNode.ExcludeExe ?? "",
                Volume = srcNode.Volume,
                Pan = srcNode.Pan,
                Muted = srcNode.Muted ? 1 : 0,
                OutputMask = mask
            };
        }
        return cfg;
    }

    private void StartEngine()
    {
        var cfg = BuildNativeMatrix();
        NativeEngine.FM_StartMatrix(ref cfg);
    }

    private void StopEngine()
    {
        NativeEngine.FM_Stop();
    }

    private void ApplyLiveMatrix()
    {
        var cfg = BuildNativeMatrix();
        NativeEngine.FM_UpdateMatrix(ref cfg);
    }

    private void UpdateRecordingsVirtualHost()
    {
        try
        {
            if (WebView.CoreWebView2 == null) return;
            Directory.CreateDirectory(_patchbay.RecordingFolder);
            WebView.CoreWebView2.SetVirtualHostNameToFolderMapping(
                "flowmixer.recordings",
                _patchbay.RecordingFolder,
                CoreWebView2HostResourceAccessKind.Allow);
        }
        catch { }
    }

    private static (long dataOffset, long dataSize, int channels, int sampleRate, int bitsPerSample, int blockAlign, double duration) ReadWavHeader(FileStream fs)
    {
        fs.Position = 0;
        if (fs.Length < 44) return (0, 0, 2, 48000, 24, 6, 0);
        Span<byte> hdr = stackalloc byte[12];
        if (fs.Read(hdr) < 12) return (0, 0, 2, 48000, 24, 6, 0);

        int channels = 2, sampleRate = 48000, bitsPerSample = 24, blockAlign = 6;
        uint byteRate = 0;
        long dataOffset = 44, dataSize = Math.Max(0, fs.Length - 44);
        Span<byte> chunkHdr = stackalloc byte[8];
        Span<byte> fmt = stackalloc byte[16];

        while (fs.Position + 8 <= fs.Length)
        {
            if (fs.Read(chunkHdr) < 8) break;
            uint id = BitConverter.ToUInt32(chunkHdr.Slice(0, 4));
            uint sz = BitConverter.ToUInt32(chunkHdr.Slice(4, 4));
            if (id == 0x20746D66) // "fmt "
            {
                if (sz >= 16 && fs.Position + 16 <= fs.Length)
                {
                    fs.ReadExactly(fmt);
                    channels = BitConverter.ToUInt16(fmt.Slice(2, 2));
                    sampleRate = (int)BitConverter.ToUInt32(fmt.Slice(4, 4));
                    byteRate = BitConverter.ToUInt32(fmt.Slice(8, 4));
                    blockAlign = BitConverter.ToUInt16(fmt.Slice(12, 2));
                    bitsPerSample = BitConverter.ToUInt16(fmt.Slice(14, 2));
                    if (sz > 16) fs.Position += (sz - 16);
                }
                else break;
            }
            else if (id == 0x61746164) // "data"
            {
                dataOffset = fs.Position;
                dataSize = Math.Min(sz, Math.Max(0, fs.Length - dataOffset));
                break;
            }
            else
            {
                fs.Position += sz + (sz & 1);
            }
        }
        double dur = byteRate > 0 ? (double)dataSize / byteRate : 0;
        return (dataOffset, dataSize, Math.Max(1, channels), Math.Max(8000, sampleRate), bitsPerSample, Math.Max(1, blockAlign), dur);
    }

    private static (int[] peaks, double duration, int sampleRate, int channels) ExtractWavWaveform(string path, int barCount = 72)
    {
        var peaks = new int[barCount];
        try
        {
            using var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
            var (dataOffset, dataSize, channels, sampleRate, bitsPerSample, blockAlign, duration) = ReadWavHeader(fs);
            long totalFrames = dataSize / blockAlign;
            if (totalFrames <= 0) return (peaks, duration, sampleRate, channels);

            int bytesPerSample = Math.Max(1, bitsPerSample / 8);
            byte[] buf = new byte[blockAlign * 32];
            for (int b = 0; b < barCount; b++)
            {
                long startFrame = (b * totalFrames) / barCount;
                long endFrame = Math.Max(startFrame + 1, ((b + 1) * totalFrames) / barCount);
                long span = endFrame - startFrame;
                long step = Math.Max(1, span / 24);
                float maxAmp = 0f;

                for (long f = startFrame; f < endFrame; f += step)
                {
                    fs.Position = dataOffset + f * blockAlign;
                    int read = fs.Read(buf, 0, blockAlign);
                    if (read < blockAlign) break;
                    for (int ch = 0; ch < channels; ch++)
                    {
                        int off = ch * bytesPerSample;
                        float s = 0f;
                        if (bitsPerSample == 16 && off + 1 < read)
                        {
                            s = Math.Abs(BitConverter.ToInt16(buf, off) / 32768f);
                        }
                        else if (bitsPerSample == 24 && off + 2 < read)
                        {
                            int val = buf[off] | (buf[off + 1] << 8) | ((sbyte)buf[off + 2] << 16);
                            s = Math.Abs(val / 8388608f);
                        }
                        else if (bitsPerSample == 32 && off + 3 < read)
                        {
                            s = Math.Abs(BitConverter.ToSingle(buf, off));
                        }
                        if (s > maxAmp) maxAmp = s;
                    }
                }
                float dbNorm = maxAmp > 0.0005f ? Math.Clamp((20f * MathF.Log10(maxAmp) + 52f) / 52f, 0.05f, 1f) : 0.04f;
                peaks[b] = (int)Math.Round(dbNorm * 100f);
            }
            return (peaks, duration, sampleRate, channels);
        }
        catch
        {
            return (peaks, 0, 48000, 2);
        }
    }

    private List<RecordingFileDto> ScanRecordings()
    {
        var list = new List<RecordingFileDto>();
        try
        {
            if (Directory.Exists(_patchbay.RecordingFolder))
            {
                var files = new DirectoryInfo(_patchbay.RecordingFolder)
                    .EnumerateFiles()
                    .Where(f => f.Extension.Equals(".wav", StringComparison.OrdinalIgnoreCase) ||
                                f.Extension.Equals(".mp4", StringComparison.OrdinalIgnoreCase))
                    .OrderByDescending(f => f.CreationTimeUtc)
                    .Take(35);
                foreach (var f in files)
                {
                    bool isVid = f.Extension.Equals(".mp4", StringComparison.OrdinalIgnoreCase);
                    double dur = 0;
                    if (!isVid)
                    {
                        try
                        {
                            using var fs = new FileStream(f.FullName, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
                            dur = ReadWavHeader(fs).duration;
                        }
                        catch { }
                    }
                    list.Add(new RecordingFileDto
                    {
                        FileName = f.Name,
                        FullPath = f.FullName,
                        SizeBytes = f.Length,
                        DurationSeconds = dur,
                        IsVideo = isVid,
                        CreatedAt = f.CreationTime.ToString("MMM dd, HH:mm:ss")
                    });
                }
            }
        }
        catch { }
        return list;
    }

    private static void Quantize01(float[]? src, int[] dst)
    {
        if (src == null)
        {
            Array.Clear(dst, 0, dst.Length);
            return;
        }
        int len = Math.Min(src.Length, dst.Length);
        for (int i = 0; i < len; i++)
        {
            int v = (int)Math.Round(Math.Clamp(src[i], 0f, 1f) * 100f);
            dst[i] = v;
        }
    }

    private void PushTelemetryToUi()
    {
        if (!_webReady) return;
        NativeEngine.FM_GetMatrixTelemetry(out var tel);
        Quantize01(tel.Spectrum, _specInt);
        Quantize01(tel.SourceWaves, _srcWavesInt);
        Quantize01(tel.OutputWaves, _outWavesInt);
        Quantize01(tel.RecorderWave, _recWaveInt);
        Quantize01(tel.LeftWave, _leftWaveInt);
        Quantize01(tel.RightWave, _rightWaveInt);
        Quantize01(tel.VcLeftWave, _vcLeftWaveInt);
        Quantize01(tel.VcRightWave, _vcRightWaveInt);
        Quantize01(tel.MicWave, _micWaveInt);
        Quantize01(tel.MicSpectrum, _micSpecInt);
        PostMessage(new
        {
            type = "telemetry",
            running = tel.Running != 0,
            virtualCableFound = tel.VirtualCableFound != 0 || _lastVirtualCableCount > 0,
            outputSampleRate = tel.OutputSampleRate,
            latencyMs = tel.LatencyMs,
            recordingActive = tel.RecordingActive != 0,
            videoRecordingActive = tel.VideoRecordingActive != 0,
            recordingSeconds = tel.RecordingSeconds,
            recordingBytes = tel.RecordingBytes,
            actualVideoFps = tel.ActualVideoFps,
            droppedFrames = tel.DroppedFrames,
            sourcePeaks = tel.SourcePeaks ?? new float[8],
            outputPeaks = tel.OutputPeaks ?? new float[4],
            recorderPeak = tel.RecorderPeak,
            leftPeak = tel.LeftPeak,
            rightPeak = tel.RightPeak,
            duckGain = tel.DuckGain,
            gateOpen = tel.GateOpen != 0,
            spectrum = _specInt,
            sourceWaves = _srcWavesInt,
            outputWaves = _outWavesInt,
            recorderWave = _recWaveInt,
            leftWave = _leftWaveInt,
            rightWave = _rightWaveInt,
            hwLeftPeak = tel.HwLeftPeak,
            hwRightPeak = tel.HwRightPeak,
            hwLeftVol = tel.HwLeftVol,
            hwRightVol = tel.HwRightVol,
            hwChannels = tel.HwChannels,
            hwMuted = tel.HwMuted != 0,
            hwDeviceName = tel.HwDeviceName ?? "",
            vcLeftPeak = tel.VcLeftPeak,
            vcRightPeak = tel.VcRightPeak,
            vcLeftWave = _vcLeftWaveInt,
            vcRightWave = _vcRightWaveInt,
            limiterGrDb = tel.LimiterGrDb,
            micRawPeak = tel.MicRawPeak,
            micProcessedPeak = tel.MicProcessedPeak,
            micCompGrDb = tel.MicCompGrDb,
            micDeEssGrDb = tel.MicDeEssGrDb,
            micNoiseGrDb = tel.MicNoiseGrDb,
            micWave = _micWaveInt,
            micSpectrum = _micSpecInt,
            statusMessage = tel.StatusMessage ?? "",
            lastError = tel.LastError ?? ""
        });
    }

    private void PushFullStateToUi()
    {
        if (!_webReady) return;
        var vcCap = _captureDevices.FirstOrDefault(d => d.IsVirtualCable);
        var vcRen = _renderDevices.FirstOrDefault(d => d.IsVirtualCable);
        PostMessage(new
        {
            type = "state",
            patchbay = _patchbay,
            renderDevices = _renderDevices,
            captureDevices = _captureDevices,
            sessions = _sessions,
            captureTargets = _captureTargets,
            recordings = ScanRecordings(),
            virtualCableInstalled = vcRen != null && vcCap != null,
            virtualMicName = vcCap?.Name ?? "Not Installed"
        });
    }

    private void PostMessage(object payload)
    {
        try
        {
            if (!_webReady || WebView.CoreWebView2 == null) return;
            var json = JsonSerializer.Serialize(payload, _jsonOpts);
            WebView.CoreWebView2.PostWebMessageAsJson(json);
        }
        catch { }
    }

    private void BeginNativeNonClientAction(int hitTest)
    {
        Dispatcher.BeginInvoke(DispatcherPriority.Send, new Action(() =>
        {
            try
            {
                if (!Forms.Control.MouseButtons.HasFlag(Forms.MouseButtons.Left)) return;
                GetCursorPos(out var pt);
                IntPtr targetHwnd = IntPtr.Zero;
                var gui = new GUITHREADINFO { cbSize = Marshal.SizeOf<GUITHREADINFO>() };
                if (GetGUIThreadInfo(0, ref gui) && gui.hwndCapture != IntPtr.Zero && gui.hwndCapture != _hwnd)
                {
                    targetHwnd = gui.hwndCapture;
                }
                else
                {
                    IntPtr ptHwnd = WindowFromPoint(pt);
                    if (ptHwnd != IntPtr.Zero && ptHwnd != _hwnd) targetHwnd = ptHwnd;
                }
                if (targetHwnd != IntPtr.Zero)
                {
                    SendMessage(targetHwnd, 0x001F /* WM_CANCELMODE */, IntPtr.Zero, IntPtr.Zero);
                    uint capTid = GetWindowThreadProcessId(targetHwnd, out _);
                    uint curTid = GetCurrentThreadId();
                    if (capTid != 0 && capTid != curTid && AttachThreadInput(curTid, capTid, true))
                    {
                        ReleaseCapture();
                        AttachThreadInput(curTid, capTid, false);
                    }
                }
                ReleaseCapture();
                IntPtr lp = (IntPtr)(((pt.y & 0xFFFF) << 16) | (pt.x & 0xFFFF));
                SendMessage(_hwnd, WM_NCLBUTTONDOWN, (IntPtr)hitTest, lp);
            }
            catch { }
        }));
    }

    private void CoreWebView2_WebMessageReceived(object? sender, CoreWebView2WebMessageReceivedEventArgs e)
    {
        try
        {
            using var doc = JsonDocument.Parse(e.WebMessageAsJson);
            var root = doc.RootElement;
            var type = root.GetProperty("type").GetString() ?? "";

            switch (type)
            {
                case "windowDrag":
                    if (WindowState == WindowState.Maximized) WindowState = WindowState.Normal;
                    BeginNativeNonClientAction(HTCAPTION);
                    break;
                case "windowResize":
                    if (WindowState == WindowState.Normal && root.TryGetProperty("ht", out var htEl))
                    {
                        int ht = htEl.GetInt32();
                        if (ht >= 10 && ht <= 17)
                        {
                            BeginNativeNonClientAction(ht);
                        }
                    }
                    break;
                case "windowMinimize": WindowState = WindowState.Minimized; break;
                case "windowMaximize": WindowState = (WindowState == WindowState.Maximized) ? WindowState.Normal : WindowState.Maximized; break;
                case "togglePin":
                    Topmost = !Topmost;
                    _patchbay.AlwaysOnTop = Topmost;
                    _patchbay.Save();
                    PostMessage(new { type = "pinState", pinned = Topmost });
                    break;
                case "windowClose":
                    if (_patchbay.MinimizeToTray)
                    {
                        HideToTrayAnimated();
                    }
                    else QuitApplication();
                    break;
                case "quitApp": QuitApplication(); break;

                case "toggleEngine":
                    bool start = root.GetProperty("start").GetBoolean();
                    _patchbay.AutoStartEngine = start;
                    _patchbay.Save();
                    if (start) StartEngine();
                    else StopEngine();
                    PushTelemetryToUi();
                    break;

                case "toggleAudioMute":
                    ToggleMediaMute();
                    break;

                case "toggleMicMute":
                    ToggleMicMute();
                    break;

                case "refreshDevices":
                    RefreshDevicesInternal();
                    RefreshSessionsInternal();
                    RefreshCaptureTargetsInternal();
                    PushFullStateToUi();
                    break;

                case "refreshCaptureTargets":
                    RefreshSessionsInternal();
                    RefreshCaptureTargetsInternal();
                    PostMessage(new { type = "captureTargets", captureTargets = _captureTargets });
                    break;

                case "setRecorderPreviewActive":
                    _previewActive = root.GetProperty("active").GetBoolean();
                    break;

                case "setHwMonitorTarget":
                    var hwDevId = root.TryGetProperty("deviceId", out var hdEl) ? (hdEl.GetString() ?? "") : "";
                    _patchbay.Dsp.HwMonitorDeviceId = hwDevId;
                    _patchbay.Save();
                    NativeEngine.FM_SetHardwareMonitorTarget(hwDevId);
                    break;

                case "setHwBalance":
                    var bDevId = root.TryGetProperty("deviceId", out var bdEl) ? (bdEl.GetString() ?? "") : _patchbay.Dsp.HwMonitorDeviceId;
                    float bPan = root.TryGetProperty("pan", out var bpEl) ? bpEl.GetSingle() : 0.0f;
                    int solo = root.TryGetProperty("soloMode", out var bsEl) ? bsEl.GetInt32() : _patchbay.Dsp.HwSoloMode;
                    int hwM = root.TryGetProperty("hwMuted", out var bmEl) ? (bmEl.GetBoolean() ? 1 : 0) : (_patchbay.Dsp.HwMuted ? 1 : 0);
                    _patchbay.Dsp.HwSoloMode = solo;
                    _patchbay.Dsp.HwMuted = hwM != 0;
                    _patchbay.Save();
                    NativeEngine.FM_SetHardwareBalance(bDevId, bPan, solo, hwM);
                    break;

                case "playTestTone":
                    var tDevId = root.TryGetProperty("deviceId", out var tdEl) ? (tdEl.GetString() ?? "") : _patchbay.Dsp.HwMonitorDeviceId;
                    int ch = root.TryGetProperty("channel", out var chEl) ? chEl.GetInt32() : 2;
                    NativeEngine.FM_PlayTestTone(tDevId, ch);
                    break;

                case "updatePatchbay":
                    var pJson = root.GetProperty("patchbay").GetRawText();
                    var updated = JsonSerializer.Deserialize<PatchbayState>(pJson, _jsonOpts);
                    if (updated != null)
                    {
                        _patchbay.Sources = updated.Sources ?? new();
                        _patchbay.Outputs = updated.Outputs ?? new();
                        _patchbay.Dsp = updated.Dsp ?? new();
                        _patchbay.Record = updated.Record ?? new();
                        _patchbay.RecordingFolder = updated.RecordingFolder ?? _patchbay.RecordingFolder;
                        _patchbay.AutoStartEngine = updated.AutoStartEngine;
                        _patchbay.MinimizeToTray = updated.MinimizeToTray;
                        _patchbay.AlwaysOnTop = updated.AlwaysOnTop;
                        Topmost = _patchbay.AlwaysOnTop;
                        _patchbay.Save();
                        ApplyLiveMatrix();
                    }
                    break;

                case "startRecording":
                    StartConfiguredRecording();
                    break;

                case "stopRecording":
                    StopActiveRecording();
                    break;

                case "browseRecordingFolder":
                    var dlg = new Microsoft.Win32.OpenFolderDialog
                    {
                        Title = "Choose Default Recording Folder",
                        InitialDirectory = Directory.Exists(_patchbay.RecordingFolder)
                            ? _patchbay.RecordingFolder
                            : Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments)
                    };
                    if (dlg.ShowDialog(this) == true && !string.IsNullOrEmpty(dlg.FolderName))
                    {
                        _patchbay.RecordingFolder = dlg.FolderName;
                        _patchbay.Save();
                        UpdateRecordingsVirtualHost();
                        PushFullStateToUi();
                        PostMessage(new { type = "toast", level = "success", text = "Recording folder updated!" });
                    }
                    break;

                case "openRecordingFolder":
                    Directory.CreateDirectory(_patchbay.RecordingFolder);
                    Process.Start(new ProcessStartInfo("explorer.exe", _patchbay.RecordingFolder) { UseShellExecute = true });
                    break;

                case "getRecordingWaveform":
                    var wfPath = root.GetProperty("path").GetString() ?? "";
                    if (File.Exists(wfPath))
                    {
                        _ = Task.Run(() =>
                        {
                            var res = ExtractWavWaveform(wfPath, 72);
                            Dispatcher.Invoke(() => PostMessage(new
                            {
                                type = "recordingWaveform",
                                path = wfPath,
                                peaks = res.peaks,
                                durationSeconds = res.duration,
                                sampleRate = res.sampleRate,
                                channels = res.channels
                            }));
                        });
                    }
                    break;

                case "revealRecording":
                    var revPath = root.GetProperty("path").GetString() ?? "";
                    if (File.Exists(revPath))
                    {
                        Process.Start(new ProcessStartInfo("explorer.exe", $"/select,\"{revPath}\"") { UseShellExecute = true });
                    }
                    break;

                case "deleteRecording":
                    var delPath = root.GetProperty("path").GetString() ?? "";
                    if (File.Exists(delPath) && !string.Equals(delPath, _currentRecordingPath, StringComparison.OrdinalIgnoreCase))
                    {
                        File.Delete(delPath);
                        PostMessage(new { type = "recordings", recordings = ScanRecordings() });
                    }
                    break;

                case "installVirtualCable":
                    _ = InstallVirtualCableAsync();
                    break;

                case "renameVirtualCable":
                    _ = RenameVirtualCableAsync();
                    break;
            }
        }
        catch { }
    }

    private async Task InstallVirtualCableAsync()
    {
        var setupPath = Path.Combine(AppContext.BaseDirectory, "drivers", "vbcable", "VBCABLE_Setup_x64.exe");
        if (!File.Exists(setupPath))
        {
            PostMessage(new { type = "toast", level = "error", text = "Driver installer missing in drivers/vbcable/." });
            return;
        }
        try
        {
            var proc = Process.Start(new ProcessStartInfo
            {
                FileName = setupPath,
                WorkingDirectory = Path.GetDirectoryName(setupPath)!,
                UseShellExecute = true,
                Verb = "runas"
            });
            if (proc != null) await proc.WaitForExitAsync();
            await Task.Delay(800);
            RefreshDevicesInternal();
            EnsureDefaultPatchbay();
            PushFullStateToUi();
            if (_lastVirtualCableCount > 0) StartEngine();
        }
        catch (Exception ex)
        {
            PostMessage(new { type = "toast", level = "error", text = "Install cancelled: " + ex.Message });
        }
    }

    private async Task RenameVirtualCableAsync()
    {
        try
        {
            var exe = Environment.ProcessPath ?? Path.Combine(AppContext.BaseDirectory, "FlowMixer.exe");
            var proc = Process.Start(new ProcessStartInfo { FileName = exe, Arguments = "--rename-cable", UseShellExecute = true, Verb = "runas" });
            if (proc != null)
            {
                await proc.WaitForExitAsync();
                await Task.Delay(400);
                RefreshDevicesInternal();
                PushFullStateToUi();
            }
        }
        catch { }
    }
}
