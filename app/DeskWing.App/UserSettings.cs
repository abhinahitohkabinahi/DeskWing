using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;

namespace DeskWing.App;

public sealed class UserSettings
{
    public string Transport { get; set; } = "usb-adb";
    public string DefaultConnectionPreference { get; set; } = "auto"; // auto, usb-adb, lan-tls
    public string Mode { get; set; } = "share-monitor";
    public string ThemeMode { get; set; } = "System"; // System, Dark, Light
    public string QualityPreset { get; set; } = "Auto"; // Auto, Best, Smooth, Battery, Custom
    public int PresetIndex { get; set; } = 0;
    public int BitrateMbps { get; set; } = 30;
    public int Fps { get; set; } = 60;
    public string ResolutionPreset { get; set; } = "2560x1600";
    public string Orientation { get; set; } = "Landscape";
    public int DisplayScalePercent { get; set; } = 150;
    public string TabletPosition { get; set; } = "Right"; // Left, Right, Top, Bottom
    public bool ViewOnly { get; set; } = false;
    public bool ForwardAudio { get; set; } = true;
    public bool MinimizeToTrayOnStream { get; set; } = false;
    public bool RememberRecentApps { get; set; } = true;
    public List<string> RecentApps { get; set; } = new();
    public string PreferredAdbSerial { get; set; } = "";

    private static string SettingsPath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "DeskWing",
        "settings.json");

    public static UserSettings Load()
    {
        try
        {
            string p = SettingsPath;
            if (File.Exists(p))
            {
                string json = File.ReadAllText(p);
                var loaded = JsonSerializer.Deserialize<UserSettings>(json);
                if (loaded != null)
                {
                    loaded.RecentApps ??= new List<string>();
                    return loaded;
                }
            }
        }
        catch { }
        return new UserSettings();
    }

    public void RecordRecentApp(string appName)
    {
        if (!RememberRecentApps || string.IsNullOrWhiteSpace(appName)) return;
        RecentApps.RemoveAll(x => string.Equals(x, appName, StringComparison.OrdinalIgnoreCase));
        RecentApps.Insert(0, appName);
        if (RecentApps.Count > 5) RecentApps.RemoveRange(5, RecentApps.Count - 5);
    }

    public void Save()
    {
        try
        {
            string p = SettingsPath;
            Directory.CreateDirectory(Path.GetDirectoryName(p)!);
            File.WriteAllText(p, JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
        }
        catch { }
    }
}
