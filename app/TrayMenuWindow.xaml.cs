using System;
using System.Windows;
using System.Windows.Input;
using System.Windows.Media;
using MediaColor = System.Windows.Media.Color;

namespace FlowMixer;

public partial class TrayMenuWindow : Window
{
    public event Action? OpenRequested;
    public event Action? ToggleEngineRequested;
    public event Action? QuitRequested;

    public TrayMenuWindow()
    {
        InitializeComponent();
        Deactivated += (_, _) => CloseSafely();
        KeyDown += (_, e) => { if (e.Key == Key.Escape) CloseSafely(); };
    }

    public void UpdateState(bool engineRunning)
    {
        if (engineRunning)
        {
            StatusText.Text = "LIVE";
            StatusText.Foreground = new SolidColorBrush(MediaColor.FromRgb(110, 231, 183));
            StatusDot.Fill = new SolidColorBrush(MediaColor.FromRgb(16, 185, 129));
            StatusPill.Background = new SolidColorBrush(MediaColor.FromArgb(26, 16, 185, 129));
            StatusPill.BorderBrush = new SolidColorBrush(MediaColor.FromArgb(88, 16, 185, 129));
            EngineLabel.Text = "Pause Engine";
            EngineDot.Fill = new SolidColorBrush(MediaColor.FromRgb(16, 185, 129));
        }
        else
        {
            StatusText.Text = "PAUSED";
            StatusText.Foreground = new SolidColorBrush(MediaColor.FromRgb(253, 230, 138));
            StatusDot.Fill = new SolidColorBrush(MediaColor.FromRgb(245, 158, 11));
            StatusPill.Background = new SolidColorBrush(MediaColor.FromArgb(26, 245, 158, 11));
            StatusPill.BorderBrush = new SolidColorBrush(MediaColor.FromArgb(88, 245, 158, 11));
            EngineLabel.Text = "Resume Engine";
            EngineDot.Fill = new SolidColorBrush(MediaColor.FromRgb(245, 158, 11));
        }
    }

    public void ShowAtCursor()
    {
        var pt = System.Windows.Forms.Cursor.Position;
        Left = -10000;
        Top = -10000;
        Show();
        UpdateLayout();

        double scaleX = 1.0, scaleY = 1.0;
        var src = PresentationSource.FromVisual(this);
        if (src?.CompositionTarget != null)
        {
            scaleX = src.CompositionTarget.TransformToDevice.M11;
            scaleY = src.CompositionTarget.TransformToDevice.M22;
        }

        double dipX = pt.X / scaleX;
        double dipY = pt.Y / scaleY;
        var work = SystemParameters.WorkArea;

        double targetLeft = dipX - ActualWidth * 0.5;
        double targetTop = dipY - ActualHeight + 6;

        if (targetLeft + ActualWidth > work.Right - 4) targetLeft = work.Right - ActualWidth - 4;
        if (targetLeft < work.Left + 4) targetLeft = work.Left + 4;
        if (targetTop < work.Top + 4) targetTop = Math.Min(work.Bottom - ActualHeight - 4, dipY + 8);
        if (targetTop + ActualHeight > work.Bottom - 4) targetTop = work.Bottom - ActualHeight - 4;

        Left = targetLeft;
        Top = targetTop;
        Activate();
    }

    private bool _closed;
    private void CloseSafely()
    {
        if (_closed) return;
        _closed = true;
        try { Close(); } catch { }
    }

    private void OnOpenClick(object sender, RoutedEventArgs e) { CloseSafely(); OpenRequested?.Invoke(); }
    private void OnEngineClick(object sender, RoutedEventArgs e) { CloseSafely(); ToggleEngineRequested?.Invoke(); }
    private void OnQuitClick(object sender, RoutedEventArgs e) { CloseSafely(); QuitRequested?.Invoke(); }
}
