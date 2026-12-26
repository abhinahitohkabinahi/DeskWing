using System;
using System.Threading.Tasks;
using Windows.Networking.Connectivity;
using Windows.Networking.NetworkOperators;

namespace DeskWing.App;

public sealed record HotspotStatus(
    bool Supported,
    bool IsActive,
    string Ssid,
    string Passphrase,
    string HostIp,
    string Message)
{
    public string WifiQrPayload =>
        string.IsNullOrEmpty(Ssid)
            ? ""
            : $"WIFI:T:WPA;S:{EscapeWifiField(Ssid)};P:{EscapeWifiField(Passphrase)};;";

    private static string EscapeWifiField(string s) =>
        s.Replace("\\", "\\\\").Replace(";", "\\;").Replace(",", "\\,").Replace(":", "\\:");
}

public static class HotspotHelper
{
    private const string DefaultHotspotIp = "192.168.137.1";

    private static NetworkOperatorTetheringManager? TryGetManager()
    {
        try
        {
            var profile = NetworkInformation.GetInternetConnectionProfile();
            if (profile != null)
                return NetworkOperatorTetheringManager.CreateFromConnectionProfile(profile);
        }
        catch { }

        try
        {
            var profiles = NetworkInformation.GetConnectionProfiles();
            foreach (var p in profiles)
            {
                if (p.GetNetworkConnectivityLevel() != NetworkConnectivityLevel.None)
                {
                    try { return NetworkOperatorTetheringManager.CreateFromConnectionProfile(p); }
                    catch { }
                }
            }
        }
        catch { }
        return null;
    }

    public static HotspotStatus GetStatus()
    {
        var mgr = TryGetManager();
        if (mgr == null)
            return new HotspotStatus(false, false, "", "", DefaultHotspotIp, "Hotspot unavailable on this PC.");

        try
        {
            var cfg = mgr.GetCurrentAccessPointConfiguration();
            bool on = mgr.TetheringOperationalState == TetheringOperationalState.On;
            return new HotspotStatus(
                true,
                on,
                cfg.Ssid ?? "",
                cfg.Passphrase ?? "",
                DefaultHotspotIp,
                on ? $"Direct Wi-Fi active ({cfg.Ssid})" : "Ready to start Direct Hotspot.");
        }
        catch (Exception ex)
        {
            return new HotspotStatus(false, false, "", "", DefaultHotspotIp, ex.Message);
        }
    }

    public static async Task<HotspotStatus> StartAsync()
    {
        var mgr = TryGetManager();
        if (mgr == null)
            return new HotspotStatus(false, false, "", "", DefaultHotspotIp, "No active network profile for Windows Mobile Hotspot.");

        try
        {
            if (mgr.TetheringOperationalState != TetheringOperationalState.On)
            {
                var res = await mgr.StartTetheringAsync();
                if (res.Status != TetheringOperationStatus.Success)
                {
                    return new HotspotStatus(true, false, "", "", DefaultHotspotIp,
                        $"Could not start hotspot ({res.Status}). Try Settings → Mobile hotspot.");
                }
            }
            return GetStatus();
        }
        catch (Exception ex)
        {
            return new HotspotStatus(true, false, "", "", DefaultHotspotIp, ex.Message);
        }
    }

    public static async Task<HotspotStatus> StopAsync()
    {
        var mgr = TryGetManager();
        if (mgr == null)
            return new HotspotStatus(false, false, "", "", DefaultHotspotIp, "Hotspot unavailable.");

        try
        {
            if (mgr.TetheringOperationalState == TetheringOperationalState.On)
                await mgr.StopTetheringAsync();
            return GetStatus();
        }
        catch (Exception ex)
        {
            return new HotspotStatus(true, false, "", "", DefaultHotspotIp, ex.Message);
        }
    }
}
