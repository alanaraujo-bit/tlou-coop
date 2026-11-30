param(
    [ValidateSet('record', 'play')][string]$Mode = 'record',
    [string]$File = "$env:TEMP\coop-joel.pkts",
    [int]$Seconds = 10,
    [int]$ListenPort = 47601, [int]$SendPort = 47602
)
# Stand-in for the partner in two-Joels mode. record: captures what the game sends (state + pad packets) with
# timestamps. play: sends them back to the game with the same timing, so the second Joel replays the moves.
$ErrorActionPreference = 'Stop'
$udp = New-Object System.Net.Sockets.UdpClient($ListenPort, [Net.Sockets.AddressFamily]::InterNetwork)
$udp.Client.ReceiveTimeout = 50
$dst = New-Object System.Net.IPEndPoint([Net.IPAddress]::Loopback, $SendPort)
$sw = [Diagnostics.Stopwatch]::StartNew()
if ($Mode -eq 'record') {
    $fs = [IO.File]::Create($File); $bw = New-Object IO.BinaryWriter($fs); $n = 0
    while ($sw.Elapsed.TotalSeconds -lt $Seconds) {
        try {
            $ep = New-Object System.Net.IPEndPoint([Net.IPAddress]::Any, 0)
            $d = $udp.Receive([ref]$ep)
            $kind = [BitConverter]::ToUInt16($d, 6)
            if ($kind -eq 1 -or $kind -eq 4) { $bw.Write([uint32]$sw.ElapsedMilliseconds); $bw.Write([uint16]$d.Length); $bw.Write($d); $n++ }
        } catch [System.Net.Sockets.SocketException] { }
    }
    $bw.Close(); "recorded $n packets to $File"
} else {
    $br = New-Object IO.BinaryReader([IO.File]::OpenRead($File)); $n = 0
    while ($br.BaseStream.Position -lt $br.BaseStream.Length) {
        $t = $br.ReadUInt32(); $len = $br.ReadUInt16(); $d = $br.ReadBytes($len)
        while ($sw.ElapsedMilliseconds -lt $t) { Start-Sleep -Milliseconds 1 }
        [void]$udp.Send($d, $d.Length, $dst); $n++
        while ($udp.Available -gt 0) { $ep = New-Object System.Net.IPEndPoint([Net.IPAddress]::Any, 0); [void]$udp.Receive([ref]$ep) }
    }
    $br.Close(); "played $n packets"
}
$udp.Close()
