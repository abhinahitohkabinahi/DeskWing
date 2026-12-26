param([string]$HostExe = "$PSScriptRoot\..\build\host\Release\deskwing-host.exe")
$ErrorActionPreference = 'Stop'
$HostExe = (Resolve-Path -LiteralPath $HostExe).Path
function Get-MonitorCount {
    $snapshot = & $HostExe --list-sources | ConvertFrom-Json
    if (!$snapshot.extend_available) { throw $snapshot.extend_blocker }
    return $snapshot.monitors.Count
}
$before = Get-MonitorCount
$token = [guid]::NewGuid().ToString('N')
$webPort = Get-Random -Minimum 32000 -Maximum 45000
$arguments = "--mode extend --port $($webPort-1) --web-port $webPort --web-token $token --view-only --fps 30"
$process = Start-Process -FilePath $HostExe -ArgumentList $arguments -PassThru -WindowStyle Hidden
$client = [Net.WebSockets.ClientWebSocket]::new()
$cancel = [Threading.CancellationTokenSource]::new(35000)
try {
    Start-Sleep -Seconds 2
    if ($process.HasExited) { throw "Host failed with $($process.ExitCode)" }
    $client.Options.Proxy = $null
    $client.ConnectAsync([Uri]"ws://127.0.0.1:$webPort/ws?t=$token",$cancel.Token).GetAwaiter().GetResult() | Out-Null
    $bytes = [byte[]]::new(4194304)
    $frames = 0
    $mode = ''
    while ($frames -lt 10) {
        $offset = 0
        do {
            $buffer = [ArraySegment[byte]]::new($bytes,$offset,$bytes.Length-$offset)
            $part = $client.ReceiveAsync($buffer,$cancel.Token).GetAwaiter().GetResult()
            if ($part.MessageType -ne 'Binary') { throw "Unexpected message $($part.MessageType)" }
            $offset += $part.Count
        } until ($part.EndOfMessage)
        if ($offset -lt 24) { throw 'Incomplete DeskWing packet' }
        if ($bytes[3] -eq 4 -and $offset -ge 32) {
            $mode = "$($bytes[24]*256+$bytes[25])x$($bytes[26]*256+$bytes[27])"
        }
        if ($bytes[3] -eq 6 -and $offset -gt 29) { $frames++ }
    }
    if (!$mode -or (Get-MonitorCount) -ne ($before + 1)) { throw 'Missing independent display or mode' }
    Write-Output "$mode, received $frames video packets over loopback"
} finally {
    $client.Dispose()
    $cancel.Dispose()
    Start-Sleep -Seconds 2
    for ($i=0; $i -lt 12 -and (Get-MonitorCount) -ne $before; ++$i) { Start-Sleep -Seconds 1 }
    if ((Get-MonitorCount) -ne $before) { throw 'Virtual display still present after viewer disconnect' }
    if (!$process.HasExited) { Stop-Process -InputObject $process }
    Write-Output "Original monitor count restored ($before)"
}
