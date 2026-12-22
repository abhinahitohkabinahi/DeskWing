using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Animation;
using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using Windows.Foundation;
using WinRT.Interop;

namespace DeskWing.App;

public sealed partial class MainWindow : Window
{
    private readonly HostIpcClient _ipc = new();
    private readonly CancellationTokenSource _appCts = new();
    private readonly List<string> _logLines = new();
    private readonly TrayIconHelper _tray;
    private readonly UserSettings _settings;
    private readonly DispatcherTimer _sessionTimer = new();
    private readonly DispatcherTimer _pulseTimer = new();

    private readonly ObservableCollection<MonitorPreviewEntry> _monitorEntries = new();
    private readonly ObservableCollection<AppWindowEntry> _filteredAppEntries = new();
    private readonly List<AppWindowEntry> _allAppEntries = new();

    private Process? _hostProcess;
    private HostSourcesInfo? _sources;
    private string _selectedTransport = "usb-adb";
    private string _selectedMode = "share-monitor";
    private string _currentNav = "devices";
    private string _currentSettingsTab = "general";
    private string _detectedDeviceName = "Android Tablet";
    private string? _activeAdbSerial;
    private bool _ownedAdbReverse;
    private bool _isClosing;
    private bool _uiReady;
    private bool _suppressUiEvents;
    private bool _sizedOnce;
    private bool _sessionActive;
    private bool _sessionControlApproved;
    private bool _lastControlRequested;
    private long _pendingApprovalSessionId;
    private DateTimeOffset _streamingStartedAt;
    private string _lastState = "Idle";
    private string _lastRawError = "";
    private bool _pulseBright;

    // Display Arrangement drag state
    private bool _isDraggingTablet;
    private Point _dragStartPointer;
    private double _dragStartLeft;
    private double _dragStartTop;

    private static readonly Regex SafeSerialRegex = new(@"^[A-Za-z0-9.:_-]{1,64}$", RegexOptions.Compiled);

    [DllImport("user32.dll")]
    private static extern uint GetDpiForWindow(IntPtr hwnd);

    [DllImport("user32.dll")]
    private static extern bool ShowWindow(IntPtr hwnd, int nCmdShow);

    [DllImport("user32.dll")]
    private static extern bool SetForegroundWindow(IntPtr hwnd);

    [DllImport("user32.dll")]
    private static extern bool IsWindowVisible(IntPtr hWnd);

    [DllImport("user32.dll")]
    private static extern bool IsIconic(IntPtr hWnd);

    private const int SW_HIDE = 0;
    private const int SW_RESTORE = 9;

    public MainWindow()
    {
        InitializeComponent();
        ExtendsContentIntoTitleBar = true;
        SetTitleBar(AppTitleBar);

        _settings = UserSettings.Load();
        ThemeManager.ApplyTheme(RootGrid, _settings.ThemeMode, AppWindow);

        MonitorPreviewGrid.ItemsSource = _monitorEntries;
        AppWindowList.ItemsSource = _filteredAppEntries;

        ApplySavedSettings();
        _uiReady = true;

        _sessionTimer.Interval = TimeSpan.FromSeconds(1);
        _sessionTimer.Tick += (_, _) => UpdateActiveSessionClock();

        _pulseTimer.Interval = TimeSpan.FromMilliseconds(450);
        _pulseTimer.Tick += (_, _) => AnimateConnectionDots();

        _tray = new TrayIconHelper(
            onShow: () => DispatcherQueue.TryEnqueue(RestoreFromTray),
            onDisconnect: () => DispatcherQueue.TryEnqueue(async () => await StopSessionGracefullyAsync()),
            onExit: () => DispatcherQueue.TryEnqueue(() =>
            {
                _isClosing = true;
                Close();
            }));

        Activated += (_, _) =>
        {
            if (!_sizedOnce)
            {
                _sizedOnce = true;
                ResizeForDpi();
            }
        };
        ResizeForDpi();

        Closed += (_, _) =>
        {
            _isClosing = true;
            _sessionTimer.Stop();
            _pulseTimer.Stop();
            _appCts.Cancel();
            ForceKillHostAndTunnel();
            _tray.Dispose();
            _ipc.Dispose();
        };

        AppendLog($"DeskWing initialized · Host: {(File.Exists(HostIpcClient.FindHostExecutable()) ? "ready" : "missing")}");
        _ = _ipc.ConnectLoopAsync(OnHostSnapshot, _appCts.Token);
        _ = RefreshAllAsync();
    }

    private void ApplySavedSettings()
    {
        _suppressUiEvents = true;

        _selectedTransport = _settings.DefaultConnectionPreference switch
        {
            "lan-tls" => "lan-tls",
            "usb-adb" => "usb-adb",
            _ => _settings.Transport == "lan-tls" ? "lan-tls" : "usb-adb"
        };

        _selectedMode = _settings.Mode is "extend" or "share-monitor" or "share-window"
            ? _settings.Mode
            : "share-monitor";

        SelectComboByTag(ThemeCombo, _settings.ThemeMode, 0);
        SelectComboByTag(DefaultConnCombo, _settings.DefaultConnectionPreference, 0);
        SelectComboByTag(DisplayResolutionCombo, _settings.ResolutionPreset, 0);
        SelectComboByTag(DisplayFpsCombo, _settings.Fps.ToString(), 1);
        SelectComboByTag(DisplayOrientationCombo, _settings.Orientation, 0);
        SelectComboByTag(DisplayScaleCombo, _settings.DisplayScalePercent.ToString(), 2);

        SettingsMinimizeTrayToggle.IsOn = _settings.MinimizeToTrayOnStream;
        SettingsRecentAppsToggle.IsOn = _settings.RememberRecentApps;
        SettingsViewOnlyToggle.IsOn = _settings.ViewOnly;
        SettingsAudioToggle.IsOn = _settings.ForwardAudio;
        ActiveAudioToggle.IsOn = _settings.ForwardAudio;
        ActiveControlToggle.IsOn = !_settings.ViewOnly;

        AdvBitrateSlider.Value = Math.Clamp(_settings.BitrateMbps, 10, 50);
        AdvBitrateText.Text = $"Manual Bitrate: {(int)AdvBitrateSlider.Value} Mbps";
        AdbSerialBox.Text = _settings.PreferredAdbSerial;
        ReducedMotionStatusText.Text = ThemeManager.AnimationsEnabled
            ? "Smooth transitions enabled (150–250 ms)."
            : "Reduced motion is enabled in Windows Accessibility; transitions minimized.";

        UpdateConnectionMethodVisuals();
        UpdateModeVisuals();
        UpdateQualityPresetVisuals();
        SnapTabletToPosition(_settings.TabletPosition);
        UpdateRecentAppsStrip();
        UpdateSettingsTabVisuals();

        _suppressUiEvents = false;
    }

    private static void SelectComboByTag(ComboBox combo, string tagValue, int fallbackIndex)
    {
        for (int i = 0; i < combo.Items.Count; i++)
        {
            if (combo.Items[i] is ComboBoxItem item &&
                string.Equals(item.Tag?.ToString(), tagValue, StringComparison.OrdinalIgnoreCase))
            {
                combo.SelectedIndex = i;
                return;
            }
        }
        combo.SelectedIndex = Math.Clamp(fallbackIndex, 0, Math.Max(0, combo.Items.Count - 1));
    }

    private static string GetSelectedComboTag(ComboBox combo, string fallback)
    {
        return (combo.SelectedItem as ComboBoxItem)?.Tag?.ToString() ?? fallback;
    }

    private void SaveSettings()
    {
        if (!_uiReady || _suppressUiEvents) return;
        _settings.Transport = _selectedTransport;
        _settings.Mode = _selectedMode;
        _settings.Save();
    }

    private void ResizeForDpi()
    {
        double scale = 1.0;
        try
        {
            if (Content?.XamlRoot != null && Content.XamlRoot.RasterizationScale > 0)
            {
                scale = Content.XamlRoot.RasterizationScale;
            }
            else
            {
                IntPtr hwnd = WindowNative.GetWindowHandle(this);
                uint dpi = GetDpiForWindow(hwnd);
                if (dpi >= 96) scale = dpi / 96.0;
            }
        }
        catch { }

        int targetW = (int)Math.Round(1060 * scale);
        int targetH = (int)Math.Round(800 * scale);
        try
        {
            var display = DisplayArea.GetFromWindowId(AppWindow.Id, DisplayAreaFallback.Primary);
            if (display != null)
            {
                int maxW = Math.Max(760, display.WorkArea.Width - 36);
                int maxH = Math.Max(580, display.WorkArea.Height - 36);
                targetW = Math.Min(targetW, maxW);
                targetH = Math.Min(targetH, maxH);
            }
        }
        catch { }

        AppWindow.Resize(new Windows.Graphics.SizeInt32(targetW, targetH));
    }

    private void OnWindowContentSizeChanged(object sender, SizeChangedEventArgs e)
    {
        if (SidebarCol == null || NavDevicesLabel == null) return;
        bool compact = e.NewSize.Width > 0 && e.NewSize.Width < 560;
        SidebarCol.Width = new GridLength(compact ? 64 : 216);
        var vis = compact ? Visibility.Collapsed : Visibility.Visible;
        NavDevicesLabel.Visibility = vis;
        NavDisplayLabel.Visibility = vis;
        NavSettingsLabel.Visibility = vis;
        NavHelpLabel.Visibility = vis;
        SidebarTrayLabel.Visibility = vis;

        UpdateResponsiveWorkspaceLayout(e.NewSize.Width);
    }

    private void UpdateResponsiveWorkspaceLayout(double contentWidth = -1)
    {
        if (ContentContainerGrid == null || HeroColLeft == null || DisplayColRight == null) return;
        double w = contentWidth > 0 ? contentWidth : ContentScroller.ActualWidth;
        if (w <= 0) return;
        bool wide = w >= 920;

        double horizontalPad = wide ? 88 : 48;
        ContentContainerGrid.Width = Math.Min(1160, Math.Max(360, w - horizontalPad));
        ContentContainerGrid.Margin = wide ? new Thickness(0, 24, 0, 36) : new Thickness(0, 18, 0, 28);

        // Two-column hero + active session workspace on fullscreen/wide screens
        bool twoColSession = wide && ActiveSessionCard.Visibility == Visibility.Visible;
        if (twoColSession)
        {
            HeroColLeft.Width = new GridLength(1.0, GridUnitType.Star);
            HeroColRight.Width = new GridLength(1.35, GridUnitType.Star);
            Grid.SetRow(ActiveSessionCard, 0);
            Grid.SetColumn(ActiveSessionCard, 1);
        }
        else
        {
            HeroColLeft.Width = new GridLength(1.0, GridUnitType.Star);
            HeroColRight.Width = new GridLength(0);
            Grid.SetRow(ActiveSessionCard, 1);
            Grid.SetColumn(ActiveSessionCard, 0);
        }

        // Two-column Display Preferences + Streaming Quality on wide screens
        if (wide)
        {
            DisplayColRight.Width = new GridLength(1.0, GridUnitType.Star);
            Grid.SetRow(DisplayQualityCard, 0);
            Grid.SetColumn(DisplayQualityCard, 1);
        }
        else
        {
            DisplayColRight.Width = new GridLength(0);
            Grid.SetRow(DisplayQualityCard, 1);
            Grid.SetColumn(DisplayQualityCard, 0);
        }
    }

    private void OnNavClick(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is string tag)
        {
            SwitchToNav(tag);
        }
    }

    private void SwitchToNav(string tag)
    {
        _currentNav = tag;
        PageDevices.Visibility = tag == "devices" ? Visibility.Visible : Visibility.Collapsed;
        PageDisplay.Visibility = tag == "display" ? Visibility.Visible : Visibility.Collapsed;
        PageSettings.Visibility = tag == "settings" ? Visibility.Visible : Visibility.Collapsed;
        PageHelp.Visibility = tag == "help" ? Visibility.Visible : Visibility.Collapsed;

        var selectedBg = (Brush)Application.Current.Resources["DwSurfaceSubtleBrush"];
        var transparent = new SolidColorBrush(Windows.UI.Color.FromArgb(0, 0, 0, 0));
        var primaryText = (Brush)Application.Current.Resources["DwTextPrimaryBrush"];
        var secondaryText = (Brush)Application.Current.Resources["DwTextSecondaryBrush"];
        var accent = (Brush)Application.Current.Resources["DwAccentBrush"];

        void StyleNav(Button b, TextBlock lbl, bool active)
        {
            b.Background = active ? selectedBg : transparent;
            lbl.Foreground = active ? primaryText : secondaryText;
            lbl.FontWeight = active ? Microsoft.UI.Text.FontWeights.SemiBold : Microsoft.UI.Text.FontWeights.Normal;
            if (b.Content is StackPanel sp && sp.Children[0] is FontIcon fi)
            {
                fi.Foreground = active ? accent : secondaryText;
            }
        }

        StyleNav(NavDevicesBtn, NavDevicesLabel, tag == "devices");
        StyleNav(NavDisplayBtn, NavDisplayLabel, tag == "display");
        StyleNav(NavSettingsBtn, NavSettingsLabel, tag == "settings");
        StyleNav(NavHelpBtn, NavHelpLabel, tag == "help");

        FrameworkElement activePage = tag switch
        {
            "display" => PageDisplay,
            "settings" => PageSettings,
            "help" => PageHelp,
            _ => PageDevices
        };
        AnimateFadeIn(activePage);
    }

    private static void AnimateFadeIn(FrameworkElement el)
    {
        if (!ThemeManager.AnimationsEnabled) return;
        try
        {
            el.Opacity = 0.0;
            var sb = new Storyboard();
            var anim = new DoubleAnimation
            {
                From = 0.0,
                To = 1.0,
                Duration = new Duration(TimeSpan.FromMilliseconds(180)),
                EasingFunction = new CubicEase { EasingMode = EasingMode.EaseOut }
            };
            Storyboard.SetTarget(anim, el);
            Storyboard.SetTargetProperty(anim, "Opacity");
            sb.Children.Add(anim);
            sb.Begin();
        }
        catch
        {
            el.Opacity = 1.0;
        }
    }

    private void UpdateConnectionMethodVisuals()
    {
        bool usb = _selectedTransport == "usb-adb";
        var selBg = (Brush)Application.Current.Resources["DwSurfaceSelectedBrush"];
        var idleBg = (Brush)Application.Current.Resources["DwSurfaceBrush"];
        var accent = (Brush)Application.Current.Resources["DwAccentBorderBrush"];
        var border = (Brush)Application.Current.Resources["DwBorderBrush"];

        ConnUsbCard.Background = usb ? selBg : idleBg;
        ConnUsbCard.BorderBrush = usb ? accent : border;
        ConnUsbCard.BorderThickness = new Thickness(usb ? 1.25 : 1);

        ConnWifiCard.Background = !usb ? selBg : idleBg;
        ConnWifiCard.BorderBrush = !usb ? accent : border;
        ConnWifiCard.BorderThickness = new Thickness(!usb ? 1.25 : 1);

        HeroLinkBadgeText.Text = usb ? "USB" : "Wi-Fi";
    }

    private void UpdateModeVisuals()
    {
        var selBg = (Brush)Application.Current.Resources["DwSurfaceSelectedBrush"];
        var idleBg = (Brush)Application.Current.Resources["DwSurfaceBrush"];
        var accent = (Brush)Application.Current.Resources["DwAccentBorderBrush"];
        var border = (Brush)Application.Current.Resources["DwBorderBrush"];

        void StyleMode(Border card, bool active)
        {
            card.Background = active ? selBg : idleBg;
            card.BorderBrush = active ? accent : border;
            card.BorderThickness = new Thickness(active ? 1.25 : 1);
        }

        StyleMode(ModeExtendCard, _selectedMode == "extend");
        StyleMode(ModeMirrorCard, _selectedMode == "share-monitor");
        StyleMode(ModeAppCard, _selectedMode == "share-window");

        // Dynamic Hero Illustration Contents
        HeroTabContentExtend.Visibility = _selectedMode == "extend" ? Visibility.Visible : Visibility.Collapsed;
        HeroTabContentMirror.Visibility = _selectedMode == "share-monitor" ? Visibility.Visible : Visibility.Collapsed;
        HeroTabContentApp.Visibility = _selectedMode == "share-window" ? Visibility.Visible : Visibility.Collapsed;

        // Progressive source pickers
        MonitorPickerCard.Visibility = _selectedMode == "share-monitor" ? Visibility.Visible : Visibility.Collapsed;
        AppPickerCard.Visibility = _selectedMode == "share-window" ? Visibility.Visible : Visibility.Collapsed;

        // Calm Extend setup banner ONLY when Extend Display is selected and unavailable
        bool extendBlocked = _selectedMode == "extend" && (_sources == null || !_sources.ExtendAvailable);
        ExtendSetupBanner.Visibility = extendBlocked ? Visibility.Visible : Visibility.Collapsed;

        // Dynamic Primary CTA
        if (!_sessionActive)
        {
            PrimaryConnectBtn.Content = _selectedMode switch
            {
                "extend" => "Extend Display",
                "share-window" => "Start Sharing",
                _ => "Start Mirroring"
            };
        }
    }

    private void UpdateQualityPresetVisuals()
    {
        var selBg = (Brush)Application.Current.Resources["DwSurfaceSelectedBrush"];
        var idleBg = (Brush)Application.Current.Resources["DwSurfaceSubtleBrush"];
        var accent = (Brush)Application.Current.Resources["DwAccentBorderBrush"];
        var border = (Brush)Application.Current.Resources["DwBorderBrush"];

        void StyleQual(Border card, bool active)
        {
            card.Background = active ? selBg : idleBg;
            card.BorderBrush = active ? accent : border;
            card.BorderThickness = new Thickness(active ? 1.25 : 1);
        }

        StyleQual(QualAutoCard, _settings.QualityPreset == "Auto");
        StyleQual(QualBestCard, _settings.QualityPreset == "Best");
        StyleQual(QualSmoothCard, _settings.QualityPreset == "Smooth");
        StyleQual(QualBatteryCard, _settings.QualityPreset == "Battery");
    }

    private async void OnRefreshClick(object sender, RoutedEventArgs e) => await RefreshAllAsync();

    private async Task RefreshAllAsync()
    {
        try
        {
            SetFriendlyStatus("Searching for devices", isSearching: true);
            RefreshAdbDeviceList();
            await QueryFriendlyAdbDeviceNameAsync();

            var (sources, diag) = await HostIpcClient.QuerySourcesDetailedAsync();
            if (_isClosing) return;
            if (sources == null)
            {
                DispatcherQueue.TryEnqueue(() =>
                {
                    if (_isClosing) return;
                    SetFriendlyStatus("Ready to connect");
                    if (!string.IsNullOrEmpty(diag)) AppendLog($"Source scan: {diag}");
                });
                return;
            }
            _sources = sources;

            DispatcherQueue.TryEnqueue(() =>
            {
                if (_isClosing) return;
                // Auto-select USB if default preference is Auto and USB device detected
                if (_settings.DefaultConnectionPreference == "auto" && _sources.UsbPresent && !_sessionActive)
                {
                    _selectedTransport = "usb-adb";
                    UpdateConnectionMethodVisuals();
                }

                UsbRecommendedPill.Visibility = _sources.UsbPresent ? Visibility.Visible : Visibility.Collapsed;

                AdvDriverStatusText.Text = _sources.ExtendAvailable
                    ? "DeskWingIdd virtual display driver is active and ready."
                    : $"DeskWingIdd driver is inactive: {_sources.ExtendBlocker}";

                try { PopulateMonitorPreviews(); } catch (Exception ex) { AppendLog($"Monitor preview error: {ex.Message}"); }
                try { PopulateAppWindows(); } catch (Exception ex) { AppendLog($"App list error: {ex.Message}"); }
                UpdateModeVisuals();

                if (!_sessionActive)
                {
                    if (_sources.UsbPresent || _selectedTransport == "lan-tls")
                    {
                        SetFriendlyStatus("Ready to connect", isReady: true);
                    }
                    else
                    {
                        SetFriendlyStatus("Ready to connect");
                    }
                }
                AppendLog($"Refreshed: {_sources.Monitors.Count} screen(s), {_sources.Windows.Count} app(s), ExtendAvailable={_sources.ExtendAvailable}");
            });
        }
        catch (Exception ex)
        {
            DispatcherQueue.TryEnqueue(() =>
            {
                if (_isClosing) return;
                AppendLog($"Refresh error: {ex.GetType().Name}: {ex.Message}");
                SetFriendlyStatus("Ready to connect");
            });
        }
    }

    private async Task QueryFriendlyAdbDeviceNameAsync()
    {
        string serial = AdbSerialBox?.Text?.Trim() ?? "";
        await Task.Run(() =>
        {
            string adb = FindAdbPath();
            if (!File.Exists(adb)) return;

            var (_, listOut) = RunAdbArgs(adb, "devices", "-l");
            string? detectedModel = null;

            foreach (var raw in listOut.Split('\n'))
            {
                var line = raw.Trim();
                if (string.IsNullOrEmpty(line) || line.StartsWith("List of")) continue;
                var parts = line.Split(new[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
                if (parts.Length < 2 || parts[1] != "device") continue;
                if (string.IsNullOrEmpty(serial)) serial = parts[0];
                foreach (var part in parts)
                {
                    if (part.StartsWith("model:", StringComparison.OrdinalIgnoreCase))
                    {
                        detectedModel = part[6..].Replace('_', ' ');
                        break;
                    }
                }
                if (parts[0] == serial) break;
            }

            if (string.IsNullOrEmpty(serial) || !SafeSerialRegex.IsMatch(serial)) return;

            var (c1, market) = RunAdbArgs(adb, "-s", serial, "shell", "getprop", "ro.product.marketname");
            var (c2, devName) = RunAdbArgs(adb, "-s", serial, "shell", "settings", "get", "global", "device_name");

            string friendly = "Android Tablet";
            if (c2 == 0 && !string.IsNullOrWhiteSpace(devName) && devName != "null")
                friendly = devName.Trim();
            else if (c1 == 0 && !string.IsNullOrWhiteSpace(market))
                friendly = market.Trim();
            else if (!string.IsNullOrWhiteSpace(detectedModel))
                friendly = MapModelFriendlyName(detectedModel);

            DispatcherQueue.TryEnqueue(() =>
            {
                if (_isClosing) return;
                _detectedDeviceName = friendly;
                HeroDeviceNameText.Text = friendly;
                ArrangeTabNameText.Text = friendly;
            });
        });
    }

    private static string MapModelFriendlyName(string model)
    {
        if (model.Contains("SM X710", StringComparison.OrdinalIgnoreCase) ||
            model.Contains("SM-X710", StringComparison.OrdinalIgnoreCase))
            return "Galaxy Tab S9";
        if (model.Contains("SM X810", StringComparison.OrdinalIgnoreCase))
            return "Galaxy Tab S9+";
        if (model.Contains("SM X910", StringComparison.OrdinalIgnoreCase))
            return "Galaxy Tab S9 Ultra";
        return model;
    }

    private void PopulateMonitorPreviews()
    {
        _monitorEntries.Clear();
        if (_sources == null) return;

        var thumb = WindowPreviewHelper.CaptureDesktopThumbnail();
        foreach (var m in _sources.Monitors)
        {
            string res = ExtractResolutionFromLabel(m.Label);
            string friendly = m.Primary ? "Main Display" : $"External Display {m.Index + 1}";
            if (m.Primary && !string.IsNullOrEmpty(res)) ArrangePcResText.Text = res;
            _monitorEntries.Add(new MonitorPreviewEntry
            {
                Index = m.Index,
                IsPrimary = m.Primary,
                DisplayName = friendly,
                ResolutionText = res,
                PreviewBitmap = m.Primary ? thumb : null
            });
        }
        if (_monitorEntries.Count > 0 && MonitorPreviewGrid.SelectedIndex < 0)
        {
            MonitorPreviewGrid.SelectedIndex = 0;
        }
    }

    private static string ExtractResolutionFromLabel(string label)
    {
        var match = Regex.Match(label, @"(\d{3,5})x(\d{3,5})");
        return match.Success ? $"{match.Groups[1].Value} × {match.Groups[2].Value}" : "";
    }

    private void PopulateAppWindows()
    {
        _allAppEntries.Clear();
        if (_sources == null) return;

        foreach (var w in _sources.Windows)
        {
            string title = w.Label ?? "";
            string appName = WindowPreviewHelper.GetHumanAppName(w.Hwnd, title);
            string cleanTitle = Regex.Replace(title, @"\s*-\s*[^\s\\/:]+\.exe$", "", RegexOptions.IgnoreCase).Trim();
            if (string.Equals(cleanTitle, appName, StringComparison.OrdinalIgnoreCase))
            {
                cleanTitle = "Open window";
            }
            var icon = WindowPreviewHelper.ExtractWindowIcon(w.Hwnd);
            bool isRecent = _settings.RecentApps.Any(r => string.Equals(r, appName, StringComparison.OrdinalIgnoreCase));
            _allAppEntries.Add(new AppWindowEntry
            {
                Hwnd = w.Hwnd,
                Title = cleanTitle,
                AppName = appName,
                IsRecent = isRecent,
                IconBitmap = icon
            });
        }

        // Order recent apps first
        _allAppEntries.Sort((a, b) => b.IsRecent.CompareTo(a.IsRecent));
        ApplyAppSearchFilter();
    }

    private void ApplyAppSearchFilter()
    {
        string query = AppSearchBox?.Text?.Trim() ?? "";
        _filteredAppEntries.Clear();
        foreach (var item in _allAppEntries)
        {
            if (string.IsNullOrEmpty(query) ||
                item.AppName.Contains(query, StringComparison.OrdinalIgnoreCase) ||
                item.Title.Contains(query, StringComparison.OrdinalIgnoreCase))
            {
                _filteredAppEntries.Add(item);
            }
        }
        if (_filteredAppEntries.Count > 0 && AppWindowList.SelectedItem == null)
        {
            AppWindowList.SelectedIndex = 0;
        }
    }

    private void UpdateRecentAppsStrip()
    {
        if (_settings.RememberRecentApps && _settings.RecentApps.Count > 0)
        {
            RecentAppsItems.ItemsSource = _settings.RecentApps.ToList();
            RecentAppsRow.Visibility = Visibility.Visible;
        }
        else
        {
            RecentAppsRow.Visibility = Visibility.Collapsed;
        }
    }

    private void OnAppSearchChanged(object sender, TextChangedEventArgs e) => ApplyAppSearchFilter();

    private void OnRecentAppChipClick(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Content is string name)
        {
            AppSearchBox.Text = name;
        }
    }

    private void OnAppWindowSelected(object sender, SelectionChangedEventArgs e)
    {
        if (AppWindowList.SelectedItem is not AppWindowEntry entry)
        {
            SelectedAppPreviewImg.Source = null;
            SelectedAppPreviewLabel.Text = "Select an app to preview";
            return;
        }

        entry.PreviewBitmap ??= WindowPreviewHelper.CaptureWindowThumbnail(entry.Hwnd);
        SelectedAppPreviewImg.Source = entry.PreviewBitmap;
        SelectedAppPreviewLabel.Text = entry.AppName;
    }

    private void OnMonitorPreviewSelected(object sender, SelectionChangedEventArgs e)
    {
        // Selection tracked directly on MonitorPreviewGrid.SelectedItem
    }

    private void OnConnectionMethodClick(object sender, RoutedEventArgs e)
    {
        if (sender is Button b && b.Tag is string tag && !_sessionActive)
        {
            _selectedTransport = tag;
            UpdateConnectionMethodVisuals();
            SaveSettings();
        }
    }

    private void OnModeCardClick(object sender, RoutedEventArgs e)
    {
        if (sender is Button b && b.Tag is string tag && !_sessionActive)
        {
            _selectedMode = tag;
            HideFriendlyError();
            UpdateModeVisuals();
            SaveSettings();
        }
    }

    private async void OnInstallDriverClick(object sender, RoutedEventArgs e)
    {
        string? infPath = FindDriverInfPath();
        if (infPath == null)
        {
            await ShowSimpleDialogAsync("Driver Package Not Found",
                "Could not locate DeskWingIdd.inf alongside the application. Re-run the DeskWing installer to restore driver files.");
            return;
        }

        try
        {
            AppendLog($"Installing virtual display driver from {infPath}...");
            var psi = new ProcessStartInfo
            {
                FileName = "pnputil.exe",
                Arguments = $"/add-driver \"{infPath}\" /install",
                UseShellExecute = true,
                Verb = "runas"
            };
            using var proc = Process.Start(psi);
            if (proc != null) await proc.WaitForExitAsync();

            await RefreshAllAsync();

            if (_sources?.ExtendAvailable == true)
            {
                await ShowSimpleDialogAsync("Driver Installed",
                    "DeskWing virtual display driver is active. Extended Display is now ready to use.");
            }
            else
            {
                await ShowSimpleDialogAsync("Driver Signature Required",
                    "Windows did not activate the virtual display driver because this PC enforces Microsoft WHQL/Attestation driver signing.\n\n" +
                    "Bundled package location:\n" + infPath + "\n\n" +
                    "For production installers, sign deskwingidd.cat via Microsoft Partner Center Hardware Dashboard. " +
                    "On a development/test PC, enable Test Signing (bcdedit /set testsigning on) or install in a test VM.\n\n" +
                    "Mirror Display and Share an App continue to work without any driver.");
            }
        }
        catch (System.ComponentModel.Win32Exception)
        {
            AppendLog("Driver installation cancelled by user (UAC prompt declined).");
        }
        catch (Exception ex)
        {
            await ShowSimpleDialogAsync("Driver Install Error", ex.Message);
        }
    }

    private static string? FindDriverInfPath()
    {
        string bundled = Path.Combine(AppContext.BaseDirectory, "driver", "DeskWingIdd.inf");
        if (File.Exists(bundled)) return bundled;
        string repoBuilt = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, @"..\..\..\..\..\build\driver\DeskWingIdd.inf"));
        return File.Exists(repoBuilt) ? repoBuilt : null;
    }

    private async Task ShowSimpleDialogAsync(string title, string message)
    {
        var dlg = new ContentDialog
        {
            XamlRoot = RootGrid.XamlRoot,
            Title = title,
            Content = new TextBlock { Text = message, TextWrapping = TextWrapping.Wrap, IsTextSelectionEnabled = true },
            CloseButtonText = "OK"
        };
        await dlg.ShowAsync();
    }

    private async void OnOpenExtendSetupGuideClick(object sender, RoutedEventArgs e)
    {
        var dlg = new ContentDialog
        {
            XamlRoot = RootGrid.XamlRoot,
            Title = "Extended Display Setup",
            Content = new TextBlock
            {
                Text = "Windows requires a signed virtual display driver to create an independent extended desktop.\n\n" +
                       "The DeskWing installer automatically installs DeskWingIdd when packaged with a Microsoft-signed driver catalog.\n\n" +
                       "On a development/test PC, click 'Install Driver' after enabling test-signing, or use Mirror Display and Share an App immediately without driver setup.",
                TextWrapping = TextWrapping.Wrap
            },
            CloseButtonText = "Got It"
        };
        await dlg.ShowAsync();
    }

    private void SetFriendlyStatus(string text, bool isConnected = false, bool isReady = false, bool isSearching = false, bool isInterrupted = false)
    {
        TitleStatusText.Text = text;
        HeroStateText.Text = text;

        var green = (Brush)Application.Current.Resources["DwSuccessBrush"];
        var amber = (Brush)Application.Current.Resources["DwWarningBrush"];
        var secondary = (Brush)Application.Current.Resources["DwTextSecondaryBrush"];
        var accent = (Brush)Application.Current.Resources["DwAccentBrush"];

        Brush dotBrush = secondary;
        if (isConnected) dotBrush = green;
        else if (isInterrupted) dotBrush = amber;
        else if (isSearching) dotBrush = accent;
        else if (isReady) dotBrush = green;

        TitleStatusDot.Fill = dotBrush;
        HeroStateDot.Fill = dotBrush;

        if (isSearching && ThemeManager.AnimationsEnabled)
        {
            if (!_pulseTimer.IsEnabled) _pulseTimer.Start();
        }
        else
        {
            _pulseTimer.Stop();
            LinkDot1.Opacity = isConnected ? 1.0 : 0.45;
            LinkDot2.Opacity = isConnected ? 1.0 : 0.7;
            LinkDot3.Opacity = isConnected ? 1.0 : 0.45;
            LinkDot1.Fill = isConnected ? green : secondary;
            LinkDot2.Fill = isConnected ? green : secondary;
            LinkDot3.Fill = isConnected ? green : secondary;
        }
    }

    private void AnimateConnectionDots()
    {
        _pulseBright = !_pulseBright;
        var accent = (Brush)Application.Current.Resources["DwAccentBrush"];
        LinkDot1.Fill = accent;
        LinkDot2.Fill = accent;
        LinkDot3.Fill = accent;
        LinkDot1.Opacity = _pulseBright ? 1.0 : 0.35;
        LinkDot2.Opacity = _pulseBright ? 0.5 : 1.0;
        LinkDot3.Opacity = _pulseBright ? 1.0 : 0.35;
    }

    private void OnPrimaryConnectClick(object sender, RoutedEventArgs e)
    {
        if (!_sessionActive)
        {
            StartSession(_selectedMode);
        }
    }

    private async void OnDisconnectClick(object sender, RoutedEventArgs e) => await StopSessionGracefullyAsync();

    private async void OnCancelClick(object sender, RoutedEventArgs e) => await StopSessionGracefullyAsync();

    private void OnLaunchDemoModeClick(object sender, RoutedEventArgs e)
    {
        if (_sessionActive) return;
        SwitchToNav("devices");
        StartSession("demo");
    }

    private void StartSession(string requestedMode)
    {
        HideFriendlyError();
        ApprovalBannerCard.Visibility = Visibility.Collapsed;
        _sessionControlApproved = false;
        _lastControlRequested = false;
        _lastState = "Preparing";
        _lastRawError = "";

        if (requestedMode == "extend" && (_sources == null || !_sources.ExtendAvailable))
        {
            ShowFriendlyError("Extended display requires a one-time setup.",
                "DeskWingIdd virtual display driver interface is not installed on this PC.");
            return;
        }

        string exe = HostIpcClient.FindHostExecutable();
        if (!File.Exists(exe))
        {
            ShowFriendlyError("DeskWing could not start its streaming service.",
                $"Expected host executable at: {exe}");
            return;
        }

        var argList = new List<string>
        {
            "--mode", requestedMode,
            "--fps", Math.Clamp(_settings.Fps, 30, 120).ToString(),
            "--bitrate", ((long)Math.Clamp(_settings.BitrateMbps, 10, 50) * 1_000_000L).ToString()
        };

        if (requestedMode is "extend" or "demo")
        {
            var (rw, rh) = ResolveTargetDimensions();
            argList.Add("--width"); argList.Add(rw.ToString());
            argList.Add("--height"); argList.Add(rh.ToString());
        }

        if (_selectedTransport == "lan-tls") argList.Add("--lan-tls");
        if (_settings.ForwardAudio) argList.Add("--audio");

        if (requestedMode != "demo" && !_settings.ViewOnly)
            argList.Add("--allow-control");
        else
            argList.Add("--view-only");

        if (requestedMode == "share-monitor")
        {
            var mon = MonitorPreviewGrid.SelectedItem as MonitorPreviewEntry ?? _monitorEntries.FirstOrDefault();
            if (mon == null)
            {
                ShowFriendlyError("No screen is currently selected to mirror.", "Monitor list is empty.");
                return;
            }
            argList.Add("--output");
            argList.Add(mon.Index.ToString());
        }
        else if (requestedMode == "share-window")
        {
            if (AppWindowList.SelectedItem is not AppWindowEntry app || app.Hwnd == 0)
            {
                ShowFriendlyError("Choose an open application to share on your tablet.", "No window selected.");
                return;
            }
            _settings.RecordRecentApp(app.AppName);
            _settings.Save();
            UpdateRecentAppsStrip();
            argList.Add("--hwnd");
            argList.Add(app.Hwnd.ToString());
        }

        if (_selectedTransport == "usb-adb")
        {
            if (!SetupAdbReverse(out string friendlyErr, out string techErr))
            {
                ShowFriendlyError(friendlyErr, techErr);
                SetFriendlyStatus("Connection interrupted", isInterrupted: true);
                return;
            }
        }

        try
        {
            var psi = new ProcessStartInfo
            {
                FileName = exe,
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                CreateNoWindow = true
            };
            foreach (var a in argList) psi.ArgumentList.Add(a);

            var proc = new Process { StartInfo = psi, EnableRaisingEvents = true };
            _hostProcess = proc;

            proc.OutputDataReceived += (_, a) =>
            {
                if (!string.IsNullOrEmpty(a.Data)) DispatcherQueue.TryEnqueue(() => AppendLog(a.Data));
            };
            proc.ErrorDataReceived += (_, a) =>
            {
                if (!string.IsNullOrEmpty(a.Data)) DispatcherQueue.TryEnqueue(() => AppendLog($"[ERR] {a.Data}"));
            };
            proc.Exited += (_, _) =>
            {
                if (!ReferenceEquals(proc, _hostProcess)) return;
                int exitCode = 0;
                try { exitCode = proc.ExitCode; } catch { }
                CleanupOwnedAdbReverse();

                DispatcherQueue.TryEnqueue(() =>
                {
                    _sessionActive = false;
                    _sessionControlApproved = false;
                    _lastControlRequested = false;
                    _sessionTimer.Stop();
                    ApprovalBannerCard.Visibility = Visibility.Collapsed;
                    if (!_isClosing)
                    {
                        bool failed = exitCode != 0 || _lastState == "Failed";
                        SetSessionViewActive(false);
                        ConnectingProgressPanel.Visibility = Visibility.Collapsed;
                        CancelConnectBtn.Visibility = Visibility.Collapsed;
                        PrimaryConnectBtn.IsEnabled = true;
                        UpdateModeVisuals();
                        if (failed)
                            SetFriendlyStatus("Connection interrupted", isInterrupted: true);
                        else
                            SetFriendlyStatus("Ready to connect", isReady: true);
                        _tray.UpdateTooltip("DeskWing · Ready to connect");
                    }
                });
            };

            proc.Start();
            proc.BeginOutputReadLine();
            proc.BeginErrorReadLine();
            _sessionActive = true;
            PrimaryConnectBtn.IsEnabled = false;
            CancelConnectBtn.Visibility = Visibility.Visible;
            ConnectingProgressPanel.Visibility = Visibility.Visible;
            ConnectingStatusLabel.Text = _selectedTransport == "lan-tls"
                ? "Waiting for your tablet over Wi-Fi..."
                : "Ready — tap Connect in DeskWing Viewer on your tablet.";
            SetFriendlyStatus("Connecting", isSearching: true);
            _tray.UpdateTooltip("DeskWing · Waiting for tablet");
        }
        catch (Exception ex)
        {
            CleanupOwnedAdbReverse();
            ShowFriendlyError("Unable to start sharing session.", ex.Message);
            SetFriendlyStatus("Connection interrupted", isInterrupted: true);
        }
    }

    private (int W, int H) ResolveTargetDimensions()
    {
        int w = 2560, h = 1600;
        if (_settings.ResolutionPreset == "1920x1200")
        {
            w = 1920; h = 1200;
        }
        if (_settings.Orientation == "Portrait")
        {
            (w, h) = (h, w);
        }
        return (w, h);
    }

    private void SetSessionViewActive(bool connected)
    {
        IdleSetupContainer.Visibility = connected ? Visibility.Collapsed : Visibility.Visible;
        ActiveSessionCard.Visibility = connected ? Visibility.Visible : Visibility.Collapsed;
        DevicesHeroTitle.Text = connected
            ? $"Sharing with {_detectedDeviceName}"
            : "Your workspace, extended.";
        DevicesHeroSubtitle.Text = connected
            ? "Your tablet is active as a second screen."
            : "Turn your tablet into another screen.";
        if (connected)
        {
            ActiveSessionDeviceText.Text = _selectedMode switch
            {
                "extend" => "Extend Display",
                "share-window" => "Share an App",
                _ => "Mirror Display"
            };
        }
        UpdateResponsiveWorkspaceLayout();
    }

    private void UpdateActiveSessionClock()
    {
        if (!_sessionActive || ActiveSessionCard.Visibility != Visibility.Visible) return;
        TimeSpan elapsed = DateTimeOffset.UtcNow - _streamingStartedAt;
        string dur = elapsed.TotalHours >= 1
            ? elapsed.ToString(@"hh\:mm\:ss")
            : elapsed.ToString(@"mm\:ss");
        ActiveSessionSummaryText.Text = $"Active for {dur} · {ComputeFriendlyQuality()}";
    }

    private string ComputeFriendlyQuality()
    {
        double fps = 0;
        if (double.TryParse(TechFpsText.Text.Replace(" fps", ""), out double parsed)) fps = parsed;
        if (fps <= 0) return "Connecting";
        if (fps >= 45) return "Excellent connection";
        if (fps >= 24) return "Good connection";
        return "Fair connection";
    }

    private void OnHostSnapshot(HostStatusSnapshot snap)
    {
        if (_isClosing) return;
        DispatcherQueue.TryEnqueue(() =>
        {
            bool enteringStreaming = _lastState != "Streaming" && snap.State == "Streaming";
            _lastState = snap.State;

            if (!string.IsNullOrWhiteSpace(snap.Peer))
            {
                _detectedDeviceName = snap.Peer;
                HeroDeviceNameText.Text = snap.Peer;
                if (_sessionActive)
                {
                    DevicesHeroTitle.Text = $"Sharing with {snap.Peer}";
                }
            }

            if (snap.Transport == "LanTls" && !string.IsNullOrEmpty(snap.HostFingerprint))
            {
                AdvLanInfoText.Text = $"Wi-Fi IP: {GetLocalLanIpHint()}:28260 · Fingerprint: {snap.HostFingerprint[..Math.Min(16, snap.HostFingerprint.Length)]}";
            }

            if (snap.State == "WaitingForApproval")
            {
                _pendingApprovalSessionId = snap.SessionId;
                _lastControlRequested = snap.ControlRequested;
                ApprovalBannerCard.Visibility = Visibility.Visible;
                ApprovalDeviceText.Text = $"{_detectedDeviceName} wants to connect";
                ApprovalDetailsText.Text = $"Verification code: {snap.VerificationCode} · Expires in {snap.ApprovalRemainingSec}s";
                ApproveControlBtn.IsEnabled = snap.ControlRequested && !_settings.ViewOnly;
                ConnectingStatusLabel.Text = "Confirm the connection on this screen.";
                SetFriendlyStatus("Connecting", isSearching: true);
                RestoreFromTray();
            }
            else
            {
                ApprovalBannerCard.Visibility = Visibility.Collapsed;
            }

            if (snap.State is "PreparingDisplay" or "WaitingForFirstFrame" or "Streaming")
            {
                if (snap.ControlAllowed) _sessionControlApproved = true;
                _suppressUiEvents = true;
                ActiveControlToggle.IsOn = snap.ControlAllowed;
                _suppressUiEvents = false;
            }

            if (!string.IsNullOrEmpty(snap.ErrorMessage) && snap.ErrorCode != "FIRST_FRAME_RETRY")
            {
                ShowFriendlyError(MapFriendlyError(snap.ErrorCode, snap.ErrorMessage), $"{snap.ErrorCode}: {snap.ErrorMessage}");
                SetFriendlyStatus("Connection interrupted", isInterrupted: true);
            }
            else if (snap.State == "Discovering")
            {
                ConnectingStatusLabel.Text = _selectedTransport == "lan-tls"
                    ? "Searching for your tablet over Wi-Fi..."
                    : "Ready — tap Connect in DeskWing Viewer on your tablet.";
                SetFriendlyStatus("Searching for devices", isSearching: true);
            }
            else if (snap.State is "PreparingDisplay" or "WaitingForFirstFrame")
            {
                ConnectingStatusLabel.Text = "Preparing your display...";
                SetFriendlyStatus("Connecting", isSearching: true);
            }
            else if (snap.State == "Streaming")
            {
                HideFriendlyError();
                ConnectingProgressPanel.Visibility = Visibility.Collapsed;
                CancelConnectBtn.Visibility = Visibility.Collapsed;
                if (enteringStreaming)
                {
                    _streamingStartedAt = DateTimeOffset.UtcNow;
                    _sessionTimer.Start();
                    SetSessionViewActive(true);
                    if (_settings.MinimizeToTrayOnStream) HideToTray();
                }
                SetFriendlyStatus("Connected", isConnected: true);
                TechFpsText.Text = $"{snap.Fps:0.0} fps";
                TechLatencyText.Text = $"{snap.CapOrGenUs / 1000.0:0.0} / {snap.EncodeUs / 1000.0:0.0} ms";
                TechEncoderText.Text = string.IsNullOrEmpty(snap.Encoder) ? snap.ActiveMode : $"{snap.Encoder} ({snap.ActiveMode})";
                UpdateActiveSessionClock();
                _tray.UpdateTooltip($"DeskWing · Connected to {_detectedDeviceName}");
            }
        });
    }

    private static string MapFriendlyError(string code, string fallback) => code switch
    {
        "DRIVER_MISSING" => "Extended display requires a one-time setup.",
        "APPROVAL_DENIED" => "Connection declined. Tap Connect on your tablet whenever you're ready.",
        "APPROVAL_TIMEOUT" => "Connection request timed out. Tap Connect on your tablet to try again.",
        "DECODER_TIMEOUT" => "Your tablet took too long to display the first frame. Check your cable or Wi-Fi and try again.",
        "TRUST_REVOKED" => "Session ended. Reconnect from your tablet when ready.",
        "SOURCE_LOST" or "INVALID_MONITOR" or "INVALID_WINDOW" => "The selected screen or app closed. Choose another and try again.",
        "PORT_BIND_FAILED" => "Another DeskWing session is already running. Close it and try again.",
        "DESKTOP_LOCKED" => "Sharing paused automatically because Windows was locked.",
        _ => fallback
    };

    private void ShowFriendlyError(string friendlyMessage, string technicalDetails)
    {
        FriendlyErrorText.Text = friendlyMessage;
        _lastRawError = technicalDetails;
        TechErrorDetailsText.Text = technicalDetails;
        TechErrorDetailsText.Visibility = Visibility.Collapsed;
        ToggleTechDetailsBtn.Content = "Technical details";
        FriendlyErrorCard.Visibility = Visibility.Visible;
    }

    private void HideFriendlyError()
    {
        FriendlyErrorCard.Visibility = Visibility.Collapsed;
        TechErrorDetailsText.Visibility = Visibility.Collapsed;
    }

    private void OnToggleTechDetailsClick(object sender, RoutedEventArgs e)
    {
        bool show = TechErrorDetailsText.Visibility == Visibility.Collapsed;
        TechErrorDetailsText.Visibility = show ? Visibility.Visible : Visibility.Collapsed;
        ToggleTechDetailsBtn.Content = show ? "Hide details" : "Technical details";
    }

    private async void OnApproveViewOnlyClick(object sender, RoutedEventArgs e) =>
        await _ipc.SendPayloadAsync(new { cmd = "approve", session_id = _pendingApprovalSessionId, allow_control = false });

    private async void OnApproveControlClick(object sender, RoutedEventArgs e) =>
        await _ipc.SendPayloadAsync(new { cmd = "approve", session_id = _pendingApprovalSessionId, allow_control = !_settings.ViewOnly });

    private async void OnDenyApprovalClick(object sender, RoutedEventArgs e) =>
        await _ipc.SendPayloadAsync(new { cmd = "deny", session_id = _pendingApprovalSessionId });

    private async void OnActiveControlToggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !_sessionActive) return;
        bool wantControl = ActiveControlToggle.IsOn;
        if (wantControl && !_sessionControlApproved)
        {
            _suppressUiEvents = true;
            ActiveControlToggle.IsOn = false;
            _suppressUiEvents = false;
            ShowFriendlyError("This session started in View Only mode. Reconnect and select Allow & Control to enable touch.",
                "Session approved without initial control capability.");
            return;
        }
        await _ipc.SendPayloadAsync(new { cmd = "set_control", allow_control = wantControl });
    }

    private void OnActiveAudioToggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents) return;
        _settings.ForwardAudio = ActiveAudioToggle.IsOn;
        SettingsAudioToggle.IsOn = ActiveAudioToggle.IsOn;
        _settings.Save();
    }

    private async Task StopSessionGracefullyAsync()
    {
        _sessionTimer.Stop();
        ApprovalBannerCard.Visibility = Visibility.Collapsed;
        await _ipc.SendCommandAsync("stop");
        if (_hostProcess != null && !_hostProcess.HasExited)
        {
            try
            {
                using var cts = new CancellationTokenSource(1200);
                await _hostProcess.WaitForExitAsync(cts.Token);
            }
            catch { }
        }
        ForceKillHostAndTunnel();
        _sessionActive = false;
        _sessionControlApproved = false;
        _lastControlRequested = false;

        if (!_isClosing)
        {
            SetSessionViewActive(false);
            ConnectingProgressPanel.Visibility = Visibility.Collapsed;
            CancelConnectBtn.Visibility = Visibility.Collapsed;
            PrimaryConnectBtn.IsEnabled = true;
            UpdateModeVisuals();
            SetFriendlyStatus("Ready to connect", isReady: true);
            _tray.UpdateTooltip("DeskWing · Ready to connect");
        }
    }

    // ==================== DISPLAY ARRANGEMENT (Drag & Snap) ====================

    private void OnArrangeTabPointerPressed(object sender, PointerRoutedEventArgs e)
    {
        _isDraggingTablet = true;
        _dragStartPointer = e.GetCurrentPoint(ArrangementCanvas).Position;
        _dragStartLeft = Canvas.GetLeft(ArrangeTabBox);
        _dragStartTop = Canvas.GetTop(ArrangeTabBox);
        ArrangeTabBox.CapturePointer(e.Pointer);
    }

    private void OnArrangeTabPointerMoved(object sender, PointerRoutedEventArgs e)
    {
        if (!_isDraggingTablet) return;
        var cur = e.GetCurrentPoint(ArrangementCanvas).Position;
        double dx = cur.X - _dragStartPointer.X;
        double dy = cur.Y - _dragStartPointer.Y;
        double nx = Math.Clamp(_dragStartLeft + dx, 12, ArrangementCanvas.Width - ArrangeTabBox.Width - 12);
        double ny = Math.Clamp(_dragStartTop + dy, 8, ArrangementCanvas.Height - ArrangeTabBox.Height - 8);
        Canvas.SetLeft(ArrangeTabBox, nx);
        Canvas.SetTop(ArrangeTabBox, ny);
    }

    private void OnArrangeTabPointerReleased(object sender, PointerRoutedEventArgs e)
    {
        if (!_isDraggingTablet) return;
        _isDraggingTablet = false;
        ArrangeTabBox.ReleasePointerCapture(e.Pointer);

        double pcCx = Canvas.GetLeft(ArrangePcBox) + ArrangePcBox.Width / 2;
        double pcCy = Canvas.GetTop(ArrangePcBox) + ArrangePcBox.Height / 2;
        double tabCx = Canvas.GetLeft(ArrangeTabBox) + ArrangeTabBox.Width / 2;
        double tabCy = Canvas.GetTop(ArrangeTabBox) + ArrangeTabBox.Height / 2;

        double dx = tabCx - pcCx;
        double dy = tabCy - pcCy;
        string pos = Math.Abs(dx) >= Math.Abs(dy)
            ? (dx >= 0 ? "Right" : "Left")
            : (dy >= 0 ? "Bottom" : "Top");

        _settings.TabletPosition = pos;
        _settings.Save();
        SnapTabletToPosition(pos);
    }

    private void SnapTabletToPosition(string pos)
    {
        double pcL = Canvas.GetLeft(ArrangePcBox);
        double pcT = Canvas.GetTop(ArrangePcBox);
        double pcW = ArrangePcBox.Width;
        double pcH = ArrangePcBox.Height;
        bool portrait = _settings.Orientation == "Portrait";
        ArrangeTabBox.Width = portrait ? 74 : 116;
        ArrangeTabBox.Height = portrait ? 112 : 74;

        double tabW = ArrangeTabBox.Width;
        double tabH = ArrangeTabBox.Height;
        const double gap = 12;

        switch (pos)
        {
            case "Left":
                Canvas.SetLeft(ArrangeTabBox, pcL - tabW - gap);
                Canvas.SetTop(ArrangeTabBox, pcT + (pcH - tabH) / 2);
                break;
            case "Top":
                Canvas.SetLeft(ArrangeTabBox, pcL + (pcW - tabW) / 2);
                Canvas.SetTop(ArrangeTabBox, Math.Max(6, pcT - tabH - gap));
                break;
            case "Bottom":
                Canvas.SetLeft(ArrangeTabBox, pcL + (pcW - tabW) / 2);
                Canvas.SetTop(ArrangeTabBox, Math.Min(ArrangementCanvas.Height - tabH - 6, pcT + pcH + gap));
                break;
            default:
                Canvas.SetLeft(ArrangeTabBox, pcL + pcW + gap);
                Canvas.SetTop(ArrangeTabBox, pcT + (pcH - tabH) / 2);
                pos = "Right";
                break;
        }
        ArrangeTabPosText.Text = pos;
    }

    private void OnDisplayOptionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_uiReady || _suppressUiEvents) return;
        _settings.ResolutionPreset = GetSelectedComboTag(DisplayResolutionCombo, "Native");
        if (int.TryParse(GetSelectedComboTag(DisplayFpsCombo, "60"), out int fps)) _settings.Fps = fps;
        _settings.Orientation = GetSelectedComboTag(DisplayOrientationCombo, "Landscape");
        if (int.TryParse(GetSelectedComboTag(DisplayScaleCombo, "150"), out int sc)) _settings.DisplayScalePercent = sc;
        _settings.Save();
        SnapTabletToPosition(_settings.TabletPosition);
    }

    private void OnQualityPresetClick(object sender, RoutedEventArgs e)
    {
        if (sender is not Button btn || btn.Tag is not string preset) return;
        _settings.QualityPreset = preset;
        _settings.BitrateMbps = preset switch
        {
            "Best" => 45,
            "Smooth" => 25,
            "Battery" => 15,
            _ => 30
        };
        _suppressUiEvents = true;
        AdvBitrateSlider.Value = _settings.BitrateMbps;
        AdvBitrateText.Text = $"Manual Bitrate: {_settings.BitrateMbps} Mbps";
        _suppressUiEvents = false;
        _settings.Save();
        UpdateQualityPresetVisuals();
    }

    // ==================== SETTINGS CATEGORIES ====================

    private void OnSettingsTabClick(object sender, RoutedEventArgs e)
    {
        if (sender is Button b && b.Tag is string tag)
        {
            _currentSettingsTab = tag;
            UpdateSettingsTabVisuals();
        }
    }

    private void UpdateSettingsTabVisuals()
    {
        SetPaneGeneral.Visibility = _currentSettingsTab == "general" ? Visibility.Visible : Visibility.Collapsed;
        SetPaneAppearance.Visibility = _currentSettingsTab == "appearance" ? Visibility.Visible : Visibility.Collapsed;
        SetPaneConnection.Visibility = _currentSettingsTab == "connection" ? Visibility.Visible : Visibility.Collapsed;
        SetPaneDisplayQ.Visibility = _currentSettingsTab == "displayq" ? Visibility.Visible : Visibility.Collapsed;
        SetPaneAdvanced.Visibility = _currentSettingsTab == "advanced" ? Visibility.Visible : Visibility.Collapsed;
        SetPaneAbout.Visibility = _currentSettingsTab == "about" ? Visibility.Visible : Visibility.Collapsed;

        var selBg = (Brush)Application.Current.Resources["DwAccentBrush"];
        var idleBg = (Brush)Application.Current.Resources["DwControlFillBrush"];
        var white = new SolidColorBrush(Windows.UI.Color.FromArgb(255, 255, 255, 255));
        var primary = (Brush)Application.Current.Resources["DwTextPrimaryBrush"];

        void StylePill(Button b, string t)
        {
            bool active = _currentSettingsTab == t;
            b.Background = active ? selBg : idleBg;
            b.Foreground = active ? white : primary;
        }

        StylePill(SetTabGeneral, "general");
        StylePill(SetTabAppearance, "appearance");
        StylePill(SetTabConnection, "connection");
        StylePill(SetTabDisplay, "displayq");
        StylePill(SetTabAdvanced, "advanced");
        StylePill(SetTabAbout, "about");
    }

    private void OnSettingsGeneralToggled(object sender, RoutedEventArgs e)
    {
        if (!_uiReady || _suppressUiEvents) return;
        _settings.MinimizeToTrayOnStream = SettingsMinimizeTrayToggle.IsOn;
        _settings.RememberRecentApps = SettingsRecentAppsToggle.IsOn;
        _settings.Save();
        UpdateRecentAppsStrip();
    }

    private void OnThemeComboChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_uiReady || _suppressUiEvents) return;
        _settings.ThemeMode = GetSelectedComboTag(ThemeCombo, "System");
        _settings.Save();
        ThemeManager.ApplyTheme(RootGrid, _settings.ThemeMode, AppWindow);
        UpdateConnectionMethodVisuals();
        UpdateModeVisuals();
        UpdateQualityPresetVisuals();
        UpdateSettingsTabVisuals();
        SwitchToNav(_currentNav);
    }

    private void OnDefaultConnChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_uiReady || _suppressUiEvents) return;
        _settings.DefaultConnectionPreference = GetSelectedComboTag(DefaultConnCombo, "auto");
        if (_settings.DefaultConnectionPreference is "usb-adb" or "lan-tls")
        {
            _selectedTransport = _settings.DefaultConnectionPreference;
            UpdateConnectionMethodVisuals();
        }
        _settings.Save();
    }

    private void OnSettingsConnToggled(object sender, RoutedEventArgs e)
    {
        if (!_uiReady || _suppressUiEvents) return;
        _settings.ViewOnly = SettingsViewOnlyToggle.IsOn;
        _settings.ForwardAudio = SettingsAudioToggle.IsOn;
        ActiveAudioToggle.IsOn = _settings.ForwardAudio;
        _settings.Save();
    }

    private void OnAdvBitrateChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        int val = (int)e.NewValue;
        AdvBitrateText.Text = $"Manual Bitrate: {val} Mbps";
        if (!_uiReady || _suppressUiEvents) return;
        _settings.BitrateMbps = val;
        _settings.QualityPreset = "Custom";
        _settings.Save();
        UpdateQualityPresetVisuals();
    }

    private void OnJumpToDisplayClick(object sender, RoutedEventArgs e) => SwitchToNav("display");

    private void OnOpenAdvancedFromHelpClick(object sender, RoutedEventArgs e)
    {
        SwitchToNav("settings");
        _currentSettingsTab = "advanced";
        UpdateSettingsTabVisuals();
    }

    // ==================== TRAY & ADB TUNNEL HELPERS ====================

    private void HideToTray()
    {
        try { ShowWindow(WindowNative.GetWindowHandle(this), SW_HIDE); } catch { }
    }

    private void RestoreFromTray()
    {
        try
        {
            IntPtr hwnd = WindowNative.GetWindowHandle(this);
            if (!IsWindowVisible(hwnd) || IsIconic(hwnd))
            {
                ShowWindow(hwnd, SW_RESTORE);
            }
            SetForegroundWindow(hwnd);
        }
        catch { }
    }

    private void OnMinimizeToTrayClick(object sender, RoutedEventArgs e) => HideToTray();

    private static string GetLocalLanIpHint()
    {
        try
        {
            foreach (var ip in Dns.GetHostAddresses(Dns.GetHostName()))
            {
                if (ip.AddressFamily == AddressFamily.InterNetwork && !IPAddress.IsLoopback(ip))
                    return ip.ToString();
            }
        }
        catch { }
        return "local network";
    }

    private static string FindAdbPath() =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                     @"Android\Sdk\platform-tools\adb.exe");

    private static (int ExitCode, string Output) RunAdbArgs(string adbPath, params string[] args)
    {
        var psi = new ProcessStartInfo(adbPath)
        {
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            CreateNoWindow = true
        };
        foreach (var a in args) psi.ArgumentList.Add(a);
        using var p = Process.Start(psi);
        if (p == null) return (-1, "Failed to start adb.exe");
        string stdout = p.StandardOutput.ReadToEnd();
        string stderr = p.StandardError.ReadToEnd();
        p.WaitForExit(5000);
        return (p.ExitCode, (stdout + "\n" + stderr).Trim());
    }

    private void OnScanAdbClick(object sender, RoutedEventArgs e)
    {
        RefreshAdbDeviceList();
        _ = QueryFriendlyAdbDeviceNameAsync();
    }

    private void OnAdbComboChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_uiReady || _suppressUiEvents) return;
        if (AdbDeviceCombo.SelectedItem is ComboBoxItem item && item.Tag is string serial && !string.IsNullOrEmpty(serial))
        {
            AdbSerialBox.Text = serial;
            _settings.PreferredAdbSerial = serial;
            _settings.Save();
        }
    }

    private void OnAdbSerialTextChanged(object sender, TextChangedEventArgs e)
    {
        if (!_uiReady || _suppressUiEvents) return;
        _settings.PreferredAdbSerial = AdbSerialBox.Text.Trim();
        _settings.Save();
    }

    private void RefreshAdbDeviceList()
    {
        if (AdbDeviceCombo == null) return;
        AdbDeviceCombo.Items.Clear();
        string adb = FindAdbPath();
        if (!File.Exists(adb))
        {
            AdbDeviceCombo.Items.Add(new ComboBoxItem { Content = "USB bridge tool not found", Tag = "" });
            AdbDeviceCombo.SelectedIndex = 0;
            return;
        }
        var (code, output) = RunAdbArgs(adb, "devices", "-l");
        if (code != 0)
        {
            AdbDeviceCombo.Items.Add(new ComboBoxItem { Content = "Device scan unavailable", Tag = "" });
            AdbDeviceCombo.SelectedIndex = 0;
            return;
        }

        int selectIdx = -1;
        string saved = AdbSerialBox.Text.Trim();
        foreach (var rawLine in output.Split('\n'))
        {
            var line = rawLine.Trim();
            if (string.IsNullOrEmpty(line) || line.StartsWith("List of devices")) continue;
            var parts = line.Split(new[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
            if (parts.Length < 2) continue;
            string devId = parts[0];
            string state = parts[1];
            string model = "";
            foreach (var part in parts)
            {
                if (part.StartsWith("model:", StringComparison.OrdinalIgnoreCase))
                {
                    model = " · " + MapModelFriendlyName(part[6..].Replace('_', ' '));
                    break;
                }
            }
            AdbDeviceCombo.Items.Add(new ComboBoxItem { Content = $"{devId}{model} ({state})", Tag = devId });
            if (devId == saved) selectIdx = AdbDeviceCombo.Items.Count - 1;
        }

        if (AdbDeviceCombo.Items.Count == 0)
        {
            AdbDeviceCombo.Items.Add(new ComboBoxItem { Content = "No USB devices connected", Tag = "" });
            AdbDeviceCombo.SelectedIndex = 0;
        }
        else
        {
            AdbDeviceCombo.SelectedIndex = selectIdx >= 0 ? selectIdx : 0;
        }
    }

    private static bool ContainsExactReverseMapping(string revListOut)
    {
        foreach (var rawLine in revListOut.Split('\n'))
        {
            var parts = rawLine.Trim().Split(new[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
            if (parts.Length >= 3 && parts[1] == "tcp:28260" && parts[2] == "tcp:28260") return true;
        }
        return false;
    }

    private bool SetupAdbReverse(out string friendlyError, out string technicalError)
    {
        friendlyError = "";
        technicalError = "";
        _ownedAdbReverse = false;
        string adb = FindAdbPath();
        if (!File.Exists(adb))
        {
            friendlyError = "USB connection tools are not installed on this PC.";
            technicalError = "adb.exe missing from %LOCALAPPDATA%\\Android\\Sdk\\platform-tools.";
            return false;
        }

        string serial = AdbSerialBox.Text.Trim();
        if (!string.IsNullOrEmpty(serial) && !SafeSerialRegex.IsMatch(serial))
        {
            friendlyError = "The device identifier in Advanced Settings is invalid.";
            technicalError = "Invalid ADB serial format.";
            return false;
        }

        var (devCode, devOut) = RunAdbArgs(adb, "devices", "-l");
        if (devCode != 0)
        {
            friendlyError = "Could not detect your tablet over USB. Try unplugging and reconnecting the cable.";
            technicalError = $"adb devices exit {devCode}: {devOut}";
            return false;
        }

        var unauthorized = new List<string>();
        var offline = new List<string>();
        var online = new List<string>();

        foreach (var rawLine in devOut.Split('\n'))
        {
            var line = rawLine.Trim();
            if (string.IsNullOrEmpty(line) || line.StartsWith("List of devices")) continue;
            var parts = line.Split(new[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
            if (parts.Length < 2) continue;
            if (parts[1] == "device") online.Add(parts[0]);
            else if (parts[1] == "unauthorized") unauthorized.Add(parts[0]);
            else if (parts[1] == "offline") offline.Add(parts[0]);
        }

        if (string.IsNullOrEmpty(serial))
        {
            if (online.Count == 1) serial = online[0];
            else if (online.Count > 1)
            {
                friendlyError = "Multiple USB devices are connected. Choose your tablet under Advanced Settings.";
                technicalError = $"Multiple ADB targets: {string.Join(", ", online)}";
                return false;
            }
        }

        if (string.IsNullOrEmpty(serial))
        {
            if (unauthorized.Count > 0)
            {
                friendlyError = "Unlock your tablet and accept the USB permission prompt.";
                technicalError = $"Unauthorized device(s): {string.Join(", ", unauthorized)}";
            }
            else if (offline.Count > 0)
            {
                friendlyError = "Your tablet USB connection is offline. Unplug and reconnect a data-capable cable.";
                technicalError = $"Offline device(s): {string.Join(", ", offline)}";
            }
            else
            {
                friendlyError = "No tablet detected over USB. Connect a data cable or switch to Wi-Fi.";
                technicalError = "No authorized ADB device found.";
            }
            return false;
        }

        var (revListCode, revListOut) = RunAdbArgs(adb, "-s", serial, "reverse", "--list");
        bool alreadyMapped = revListCode == 0 && ContainsExactReverseMapping(revListOut);
        if (!alreadyMapped)
        {
            var (revCode, revOut) = RunAdbArgs(adb, "-s", serial, "reverse", "--no-rebind", "tcp:28260", "tcp:28260");
            if (revCode != 0)
            {
                friendlyError = "Could not establish the USB data link. Reconnect your cable and try again.";
                technicalError = $"adb reverse failed ({serial}): {revOut}";
                return false;
            }
            _ownedAdbReverse = true;
        }

        _activeAdbSerial = serial;
        AppendLog($"USB tunnel active for {serial} (tcp:28260)");
        return true;
    }

    private void CleanupOwnedAdbReverse()
    {
        try
        {
            string adb = FindAdbPath();
            if (File.Exists(adb) && _ownedAdbReverse && !string.IsNullOrEmpty(_activeAdbSerial))
            {
                var (code, outList) = RunAdbArgs(adb, "-s", _activeAdbSerial, "reverse", "--list");
                if (code == 0 && ContainsExactReverseMapping(outList))
                    RunAdbArgs(adb, "-s", _activeAdbSerial, "reverse", "--remove", "tcp:28260");
            }
        }
        catch { }
        _ownedAdbReverse = false;
        _activeAdbSerial = null;
    }

    private void ForceKillHostAndTunnel()
    {
        try
        {
            if (_hostProcess is { HasExited: false }) _hostProcess.Kill(entireProcessTree: true);
        }
        catch { }
        _hostProcess?.Dispose();
        _hostProcess = null;
        CleanupOwnedAdbReverse();
    }

    private async void OnRevokeClick(object sender, RoutedEventArgs e)
    {
        if (_sessionActive)
        {
            await _ipc.SendCommandAsync("revoke");
            await StopSessionGracefullyAsync();
        }
        else
        {
            await HostIpcClient.RevokeAllPersistedAsync();
        }
        AppendLog("Active trust cleared.");
    }

    private void OnExportLogClick(object sender, RoutedEventArgs e)
    {
        string outPath = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                                      "DeskWing-diagnostics-redacted.log");
        File.WriteAllLines(outPath, _logLines);
        AppendLog($"Exported diagnostics log to {outPath}");
    }

    private void AppendLog(string line)
    {
        string entry = $"[{DateTime.Now:HH:mm:ss}] {line}";
        _logLines.Add(entry);
        if (_logLines.Count > 250) _logLines.RemoveAt(0);
        if (!_isClosing && DiagnosticsLog != null)
        {
            DiagnosticsLog.Text = string.Join(Environment.NewLine, _logLines);
        }
    }
}
