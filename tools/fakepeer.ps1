param(
    [Parameter(Mandatory)][string]$Track,          # coop-<name>.track recorded by the mod (36-byte samples)
    [int]$SendPort = 47602,                         # game's local port
    [int]$ListenPort = 47601,                       # our port (the game sends here)
    [string]$Task = '',                             # task name to advertise ('' = copy from first received packet)
    [int]$Seconds = 20,
    [switch]$Loop,
    [int]$Health = 100,
    [string]$Static = '',                          # 'x,y,z': hold this position instead of the track (screenshots)
    [switch]$Crouch                                 # force the crouched flag on every packet
)
# Separate-process stand-in for the remote player: replays a recorded track as StatePacket v3 over real UDP
# and counts the packets the game sends back. Exercises the same path a second PC would.
$ErrorActionPreference = 'Stop'
$bytes = [IO.File]::ReadAllBytes($Track)
$n = [int]($bytes.Length / 36)
if ($n -lt 2) { throw "track too short" }
$udp = New-Object System.Net.Sockets.UdpClient($ListenPort, [Net.Sockets.AddressFamily]::InterNetwork)
$udp.Client.ReceiveTimeout = 1
$dst = New-Object System.Net.IPEndPoint([Net.IPAddress]::Loopback, $SendPort)
$sw = [Diagnostics.Stopwatch]::StartNew()
$seq = 0; $sent = 0; $recv = 0; $i = 0; $t0 = [BitConverter]::ToUInt32($bytes, 0); $lastRemote = $null; $partnerTask = ''
while ($sw.Elapsed.TotalSeconds -lt $Seconds) {
    $tNow = [uint32]$sw.ElapsedMilliseconds
    while ($i + 1 -lt $n -and ([BitConverter]::ToUInt32($bytes, ($i + 1) * 36) - $t0) -le $tNow % ([BitConverter]::ToUInt32($bytes, ($n - 1) * 36) - $t0 + 1)) { $i++ }
    if ($Loop -and $i + 1 -ge $n) { $i = 0; $t0 = [BitConverter]::ToUInt32($bytes, 0) - $tNow }
    $off = $i * 36
    $pkt = New-Object byte[] 100
    [BitConverter]::GetBytes([uint32]0x4F434C54).CopyTo($pkt, 0)
    [BitConverter]::GetBytes([uint16]6).CopyTo($pkt, 4)
    [BitConverter]::GetBytes([uint16]1).CopyTo($pkt, 6)
    $seq++; [BitConverter]::GetBytes([uint32]$seq).CopyTo($pkt, 8)
    [Array]::Copy($bytes, $off + 4, $pkt, 12, 32)          # pos(3) rot(4) flags(1)
    if ($Static) { $sp = $Static -split ','; for ($k = 0; $k -lt 3; $k++) { [BitConverter]::GetBytes([single][double]::Parse($sp[$k], [Globalization.CultureInfo]::InvariantCulture)).CopyTo($pkt, 12 + 4 * $k) } }
    if ($Crouch) { $pkt[40] = $pkt[40] -bor 1 }
    if ($Health -le 0) { $pkt[40] = $pkt[40] -bor 2 }   # dead flag
    $name = if ($Task) { $Task } else { $partnerTask }
    $nb = [Text.Encoding]::ASCII.GetBytes($name); [Array]::Copy($nb, 0, $pkt, 44, [Math]::Min(47, $nb.Length))
    [BitConverter]::GetBytes([int32]$Health).CopyTo($pkt, 92)
    [void]$udp.Send($pkt, 96, $dst); $sent++
    # drain what the game sent us
    while ($udp.Available -gt 0) {
        $ep = New-Object System.Net.IPEndPoint([Net.IPAddress]::Any, 0)
        $d = $udp.Receive([ref]$ep)
        if ($d.Length -eq 96 -and [BitConverter]::ToUInt32($d, 0) -eq 0x4F434C54) {
            $recv++
            $lastRemote = '{0:F2},{1:F2},{2:F2}' -f [BitConverter]::ToSingle($d, 12), [BitConverter]::ToSingle($d, 16), [BitConverter]::ToSingle($d, 20)
            $partnerTask = [Text.Encoding]::ASCII.GetString($d, 44, 48).TrimEnd([char]0)
            $gameHealth = [BitConverter]::ToInt32($d, 92)
        }
    }
    Start-Sleep -Milliseconds 16
}
$udp.Close()
"fakepeer: sent=$sent received=$recv lastGamePos=$lastRemote gameTask=$partnerTask gameHealth=$gameHealth"


