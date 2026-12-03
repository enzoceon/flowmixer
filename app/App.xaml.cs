using System;
using System.Diagnostics;
using System.IO;
using System.Threading;
using System.Windows;

namespace FlowMixer;

public partial class App : System.Windows.Application
{
    private Mutex? _singleInstanceMutex;
    private EventWaitHandle? _showWindowEvent;
    private EventWaitHandle? _ackWindowEvent;

    protected override void OnStartup(StartupEventArgs e)
    {
        DispatcherUnhandledException += (_, ex) =>
        {
            LogError("DispatcherUnhandledException", ex.Exception);
        };
        AppDomain.CurrentDomain.UnhandledException += (_, ex) =>
        {
            if (ex.ExceptionObject is Exception err) LogError("UnhandledException", err);
        };
        // Elevated helper mode to rename virtual cable endpoints cleanly
        if (e.Args.Length > 0 && string.Equals(e.Args[0], "--rename-cable", StringComparison.OrdinalIgnoreCase))
        {
            NativeEngine.FM_Init();
            int hr = NativeEngine.FM_RenameVirtualCableEndpoints("FlowMixer Input", "FlowMixer Virtual Mic");
            NativeEngine.FM_Shutdown();
            Environment.Exit(hr);
            return;
        }

        const string mutexName = "FlowMixer_SingleInstance_Mutex_v1";
        const string eventName = "FlowMixer_ShowWindow_Event_v1";
        const string ackName = "FlowMixer_AckWindow_Event_v1";

        bool createdNew;
        _singleInstanceMutex = new Mutex(true, mutexName, out createdNew);
        if (!createdNew)
        {
            bool acked = false;
            try
            {
                using var ackEv = new EventWaitHandle(false, EventResetMode.AutoReset, ackName);
                using var ev = EventWaitHandle.OpenExisting(eventName);
                ev.Set();
                acked = ackEv.WaitOne(500);
            }
            catch { }

            if (acked)
            {
                Shutdown();
                return;
            }

            // Existing instance is deadlocked or windowless: clean it up so the app always opens!
            try
            {
                int myPid = Environment.ProcessId;
                foreach (var p in Process.GetProcessesByName("FlowMixer"))
                {
                    if (p.Id != myPid)
                    {
                        try { p.Kill(true); p.WaitForExit(1000); } catch { }
                    }
                }
            }
            catch { }

            try { _singleInstanceMutex.WaitOne(800); }
            catch (AbandonedMutexException) { }
            catch { }
        }

        _showWindowEvent = new EventWaitHandle(false, EventResetMode.AutoReset, eventName);
        _ackWindowEvent = new EventWaitHandle(false, EventResetMode.AutoReset, ackName);

        base.OnStartup(e);

        var mainWin = new MainWindow(_showWindowEvent, _ackWindowEvent);
        MainWindow = mainWin;
        mainWin.Show();
    }

    protected override void OnExit(ExitEventArgs e)
    {
        _ackWindowEvent?.Dispose();
        _showWindowEvent?.Dispose();
        try { _singleInstanceMutex?.ReleaseMutex(); } catch { }
        _singleInstanceMutex?.Dispose();
        base.OnExit(e);
    }

    private static void LogError(string kind, Exception ex)
    {
        try
        {
            var dir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "FlowMixer");
            Directory.CreateDirectory(dir);
            File.AppendAllText(Path.Combine(dir, "error.log"), $"[{DateTime.Now:O}] {kind}: {ex}\n\n");
        }
        catch { }
    }
}
