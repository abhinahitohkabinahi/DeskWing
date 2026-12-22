using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Pipes;
using System.Security.Principal;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Threading;
using System.Threading.Tasks;

namespace DeskWing.App;

public sealed class HostStatusSnapshot
{
    [JsonPropertyName("ipc_version")] public int IpcVersion { get; set; }
    [JsonPropertyName("session_id")] public long SessionId { get; set; }
    [JsonPropertyName("seq")] public long Seq { get; set; }
    [JsonPropertyName("state")] public string State { get; set; } = "Idle";
    [JsonPropertyName("transport")] public string Transport { get; set; } = "None";
    [JsonPropertyName("mode")] public string Mode { get; set; } = "Extend";
    [JsonPropertyName("peer")] public string Peer { get; set; } = "";
    [JsonPropertyName("peer_id")] public string PeerId { get; set; } = "";
    [JsonPropertyName("trust_state")] public string TrustState { get; set; } = "Untrusted";
    [JsonPropertyName("display_id")] public string DisplayId { get; set; } = "";
    [JsonPropertyName("requested_mode")] public string RequestedMode { get; set; } = "";
    [JsonPropertyName("active_mode")] public string ActiveMode { get; set; } = "";
    [JsonPropertyName("encoder")] public string Encoder { get; set; } = "";
    [JsonPropertyName("extend_available")] public bool ExtendAvailable { get; set; }
    [JsonPropertyName("extend_blocker")] public string ExtendBlocker { get; set; } = "";
    [JsonPropertyName("frames_captured")] public long FramesCaptured { get; set; }
    [JsonPropertyName("frames_encoded")] public long FramesEncoded { get; set; }
    [JsonPropertyName("frames_sent")] public long FramesSent { get; set; }
    [JsonPropertyName("fps")] public double Fps { get; set; }
    [JsonPropertyName("encode_us")] public long EncodeUs { get; set; }
    [JsonPropertyName("cap_or_gen_us")] public long CapOrGenUs { get; set; }
    [JsonPropertyName("error_code")] public string ErrorCode { get; set; } = "";
    [JsonPropertyName("error_message")] public string ErrorMessage { get; set; } = "";
    [JsonPropertyName("stop_ack")] public bool StopAck { get; set; }
    [JsonPropertyName("pairing_pin")] public string PairingPin { get; set; } = "";
    [JsonPropertyName("pairing_qr_uri")] public string PairingQrUri { get; set; } = "";
    [JsonPropertyName("verification_code")] public string VerificationCode { get; set; } = "";
    [JsonPropertyName("control_requested")] public bool ControlRequested { get; set; }
    [JsonPropertyName("control_allowed")] public bool ControlAllowed { get; set; }
    [JsonPropertyName("approval_remaining_sec")] public long ApprovalRemainingSec { get; set; }
    [JsonPropertyName("host_fingerprint")] public string HostFingerprint { get; set; } = "";
}

public sealed class SourceItem
{
    [JsonPropertyName("id")] public string Id { get; set; } = "";
    [JsonPropertyName("index")] public int Index { get; set; }
    [JsonPropertyName("hwnd")] public ulong Hwnd { get; set; }
    [JsonPropertyName("primary")] public bool Primary { get; set; }
    [JsonPropertyName("label")] public string Label { get; set; } = "";
    public override string ToString() => Label;
}

public sealed class HostSourcesInfo
{
    [JsonPropertyName("extend_available")] public bool ExtendAvailable { get; set; }
    [JsonPropertyName("extend_blocker")] public string ExtendBlocker { get; set; } = "";
    [JsonPropertyName("usb_present")] public bool UsbPresent { get; set; }
    [JsonPropertyName("usb_blocked_spacedesk")] public bool UsbBlockedSpacedesk { get; set; }
    [JsonPropertyName("usb_message")] public string UsbMessage { get; set; } = "";
    [JsonPropertyName("monitors")] public List<SourceItem> Monitors { get; set; } = new();
    [JsonPropertyName("windows")] public List<SourceItem> Windows { get; set; } = new();
}

public sealed class HostIpcClient : IDisposable
{
    private NamedPipeClientStream? _pipe;
    private StreamWriter? _writer;
    private CancellationTokenSource? _cts;

    public static string PipeNameForCurrentUser()
    {
        string sid = WindowsIdentity.GetCurrent().User?.Value ?? "LOCAL";
        return $"DeskWingHost_{sid}";
    }

    public static string FindHostExecutable()
    {
        string local = Path.Combine(AppContext.BaseDirectory, "deskwing-host.exe");
        if (File.Exists(local)) return local;
        return Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, @"..\..\..\..\..\build\host\Release\deskwing-host.exe"));
    }

    public static async Task<HostSourcesInfo?> QuerySourcesAsync()
    {
        var (info, _) = await QuerySourcesDetailedAsync();
        return info;
    }

    public static async Task<(HostSourcesInfo? Info, string? Diagnostic)> QuerySourcesDetailedAsync()
    {
        string exe = FindHostExecutable();
        if (!File.Exists(exe)) return (null, $"Host executable missing at: {exe}");

        try
        {
            var psi = new ProcessStartInfo
            {
                FileName = exe,
                Arguments = "--list-sources",
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                StandardOutputEncoding = Encoding.UTF8,
                StandardErrorEncoding = Encoding.UTF8,
                CreateNoWindow = true
            };
            using var proc = Process.Start(psi);
            if (proc == null) return (null, $"Failed to start {exe}");
            var outTask = proc.StandardOutput.ReadToEndAsync();
            var errTask = proc.StandardError.ReadToEndAsync();
            await Task.WhenAll(outTask, errTask);
            await proc.WaitForExitAsync();
            string json = outTask.Result;
            string err = errTask.Result;
            if (string.IsNullOrWhiteSpace(json))
            {
                return (null, $"Empty --list-sources output (exit={proc.ExitCode}): {err}".Trim());
            }
            var info = JsonSerializer.Deserialize<HostSourcesInfo>(json);
            if (info == null)
            {
                return (null, $"Deserialized null HostSourcesInfo from len={json.Length}");
            }
            return (info, null);
        }
        catch (Exception ex)
        {
            return (null, $"QuerySources exception: {ex.GetType().Name}: {ex.Message}");
        }
    }

    public async Task ConnectLoopAsync(Action<HostStatusSnapshot> onSnapshot, CancellationToken ct)
    {
        _cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
        string pipeName = PipeNameForCurrentUser();

        while (!_cts.Token.IsCancellationRequested)
        {
            try
            {
                using var pipe = new NamedPipeClientStream(".", pipeName, PipeDirection.InOut, PipeOptions.Asynchronous);
                await pipe.ConnectAsync(1500, _cts.Token);
                _pipe = pipe;
                _writer = new StreamWriter(pipe, Encoding.UTF8, 1024, leaveOpen: true) { AutoFlush = true };
                using var reader = new StreamReader(pipe, Encoding.UTF8, false, 4096, leaveOpen: true);

                while (!_cts.Token.IsCancellationRequested && pipe.IsConnected)
                {
                    string? line = await reader.ReadLineAsync(_cts.Token);
                    if (line == null) break;
                    var snap = JsonSerializer.Deserialize<HostStatusSnapshot>(line);
                    if (snap != null) onSnapshot(snap);
                }
            }
            catch (OperationCanceledException)
            {
                break;
            }
            catch
            {
                try { await Task.Delay(400, _cts.Token); } catch { break; }
            }
            finally
            {
                _writer = null;
                _pipe = null;
            }
        }
    }

    public async Task<bool> SendCommandAsync(string cmd)
    {
        return await SendPayloadAsync(new { cmd });
    }

    public async Task<bool> SendPayloadAsync(object payload)
    {
        var w = _writer;
        if (w == null) return false;
        try
        {
            string json = JsonSerializer.Serialize(payload);
            await w.WriteLineAsync(json);
            return true;
        }
        catch
        {
            return false;
        }
    }

    public static async Task<bool> RevokeAllPersistedAsync()
    {
        string exe = FindHostExecutable();
        if (!File.Exists(exe)) return false;
        try
        {
            var psi = new ProcessStartInfo
            {
                FileName = exe,
                Arguments = "--revoke-all",
                UseShellExecute = false,
                RedirectStandardOutput = true,
                CreateNoWindow = true
            };
            using var proc = Process.Start(psi);
            if (proc == null) return false;
            await proc.WaitForExitAsync();
            return proc.ExitCode == 0;
        }
        catch
        {
            return false;
        }
    }

    public void Dispose()
    {
        _cts?.Cancel();
        _cts?.Dispose();
        _pipe?.Dispose();
    }
}
