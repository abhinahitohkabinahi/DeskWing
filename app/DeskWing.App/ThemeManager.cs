using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Media;
using Microsoft.Win32;
using System;
using Windows.UI;
using Windows.UI.ViewManagement;

namespace DeskWing.App;

public static class ThemeManager
{
    private static readonly UISettings UiSettings = new();

    public static bool AnimationsEnabled
    {
        get
        {
            try { return UiSettings.AnimationsEnabled; }
            catch { return true; }
        }
    }

    public static bool ResolveIsDark(string themeMode)
    {
        if (string.Equals(themeMode, "Dark", StringComparison.OrdinalIgnoreCase)) return true;
        if (string.Equals(themeMode, "Light", StringComparison.OrdinalIgnoreCase)) return false;

        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Themes\Personalize");
            object? val = key?.GetValue("AppsUseLightTheme");
            if (val is int i) return i == 0;
        }
        catch { }
        return true;
    }

    public static void ApplyTheme(FrameworkElement root, string themeMode, AppWindow? appWindow = null)
    {
        bool isDark = ResolveIsDark(themeMode);
        root.RequestedTheme = isDark ? ElementTheme.Dark : ElementTheme.Light;

        var res = Application.Current.Resources;
        SetBrush(res, "DwCanvasBrush", isDark ? Color.FromArgb(255, 17, 17, 19) : Color.FromArgb(255, 245, 245, 247));
        SetBrush(res, "DwSidebarBrush", isDark ? Color.FromArgb(255, 28, 28, 30) : Color.FromArgb(255, 236, 236, 238));
        SetBrush(res, "DwSurfaceBrush", isDark ? Color.FromArgb(255, 36, 36, 38) : Color.FromArgb(255, 255, 255, 255));
        SetBrush(res, "DwSurfaceSubtleBrush", isDark ? Color.FromArgb(255, 44, 44, 46) : Color.FromArgb(255, 242, 242, 247));
        SetBrush(res, "DwSurfaceSelectedBrush", isDark ? Color.FromArgb(255, 24, 39, 60) : Color.FromArgb(255, 232, 241, 255));
        SetBrush(res, "DwBorderBrush", isDark ? Color.FromArgb(32, 255, 255, 255) : Color.FromArgb(24, 0, 0, 0));
        SetBrush(res, "DwTextPrimaryBrush", isDark ? Color.FromArgb(255, 245, 245, 247) : Color.FromArgb(255, 29, 29, 31));
        SetBrush(res, "DwTextSecondaryBrush", isDark ? Color.FromArgb(255, 152, 152, 159) : Color.FromArgb(255, 110, 110, 115));
        SetBrush(res, "DwAccentBrush", Color.FromArgb(255, 0, 122, 255));
        SetBrush(res, "DwAccentBorderBrush", isDark ? Color.FromArgb(128, 0, 122, 255) : Color.FromArgb(145, 0, 122, 255));
        SetBrush(res, "DwSuccessBrush", isDark ? Color.FromArgb(255, 52, 199, 89) : Color.FromArgb(255, 40, 205, 65));
        SetBrush(res, "DwWarningBrush", Color.FromArgb(255, 255, 159, 10));
        SetBrush(res, "DwDangerBrush", isDark ? Color.FromArgb(255, 255, 69, 58) : Color.FromArgb(255, 255, 59, 48));
        SetBrush(res, "DwControlFillBrush", isDark ? Color.FromArgb(255, 44, 44, 46) : Color.FromArgb(255, 229, 229, 234));
        SetBrush(res, "DwWallpaperTopBrush", isDark ? Color.FromArgb(255, 24, 38, 66) : Color.FromArgb(255, 207, 226, 255));
        SetBrush(res, "DwWallpaperBottomBrush", isDark ? Color.FromArgb(255, 18, 22, 34) : Color.FromArgb(255, 233, 240, 252));

        if (appWindow != null && AppWindowTitleBar.IsCustomizationSupported())
        {
            var tb = appWindow.TitleBar;
            tb.ButtonBackgroundColor = Microsoft.UI.Colors.Transparent;
            tb.ButtonInactiveBackgroundColor = Microsoft.UI.Colors.Transparent;
            tb.ButtonForegroundColor = isDark ? Color.FromArgb(255, 245, 245, 247) : Color.FromArgb(255, 29, 29, 31);
            tb.ButtonInactiveForegroundColor = isDark ? Color.FromArgb(255, 152, 152, 159) : Color.FromArgb(255, 110, 110, 115);
            tb.ButtonHoverForegroundColor = tb.ButtonForegroundColor;
            tb.ButtonHoverBackgroundColor = isDark ? Color.FromArgb(26, 255, 255, 255) : Color.FromArgb(16, 0, 0, 0);
            tb.ButtonPressedBackgroundColor = isDark ? Color.FromArgb(40, 255, 255, 255) : Color.FromArgb(28, 0, 0, 0);
        }
    }

    private static void SetBrush(ResourceDictionary res, string key, Color c)
    {
        if (res.TryGetValue(key, out object? obj) && obj is SolidColorBrush b)
        {
            b.Color = c;
        }
        else
        {
            res[key] = new SolidColorBrush(c);
        }
    }
}
