param(
    [ValidateSet('companion', 'host')][string]$Play = 'companion',   # the role this script plays (the game has the other one)
    [int]$ListenPort = 47601, [int]$SendPort = 47602, [int]$Seconds = 5,
    [string]$Name = '',            # NPC script name for the report/fake entry
    [int]$Health = -1,             # companion: report this health for $Name; host: health of the fake entry
    [switch]$Kill,                 # companion: report $Name killed; host: send $Name as dead
    [string]$Pos = ''              # host: 'x,y,z' of the fake entry
)
# Stand-in for the other PC's world traffic (packet v5). As 'companion' it prints the host's NPC stream and can
# report a kill/damage; as 'host' it streams one fake NPC entry to a game running with "world companion".
$ErrorActionPreference = 'Stop'
function Sid([string]$s) {
    $m = [Numerics.BigInteger]::Pow(2, 64); $x = [Numerics.BigInteger]::Parse('14695981039346656037')
    foreach ($c in [Text.Encoding]::ASCII.GetBytes($s)) { $x = (($x -bxor $c) * 1099511628211) % $m }
    [uint64]$x
}
$udp = New-Object System.Net.Sockets.UdpClient($ListenPort, [Net.Sockets.AddressFamily]::InterNetwork)
$udp.Client.ReceiveTimeout = 200
$dst = New-Object System.Net.IPEndPoint([Net.IPAddress]::Loopback, $SendPort)
$sw = [Diagnostics.Stopwatch]::StartNew(); $seq = 0; $pkts = 0; $last = $null; $sentRep = 0
while ($sw.Elapsed.TotalSeconds -lt $Seconds) {
    if ($Play -eq 'host' -and $Name) {
        $p = $Pos -split ','
        $b = New-Object byte[] (16 + 40)
        [BitConverter]::GetBytes([uint32]0x4F434C54).CopyTo($b, 0); [BitConverter]::GetBytes([uint16]6).CopyTo($b, 4)
        [BitConverter]::GetBytes([uint16]2).CopyTo($b, 6); $seq++; [BitConverter]::GetBytes([uint32]$seq).CopyTo($b, 8)
        [BitConverter]::GetBytes([uint16]1).CopyTo($b, 12)
        [BitConverter]::GetBytes((Sid $Name)).CopyTo($b, 16)
        for ($k = 0; $k -lt 3; $k++) { [BitConverter]::GetBytes([single][double]::Parse($p[$k], [Globalization.CultureInfo]::InvariantCulture)).CopyTo($b, 24 + 4 * $k) }
        [BitConverter]::GetBytes([single]1).CopyTo($b, 48)   # quaternion (0,0,0,1)
        [BitConverter]::GetBytes([int16]$Health).CopyTo($b, 52); $b[54] = if ($Kill) { 1 } else { 0 }
        [void]$udp.Send($b, $b.Length, $dst)
    }
    try {
        $ep = New-Object System.Net.IPEndPoint([Net.IPAddress]::Any, 0)
        $d = $udp.Receive([ref]$ep)
        if ($d.Length -ge 16 -and [BitConverter]::ToUInt32($d, 0) -eq 0x4F434C54 -and [BitConverter]::ToUInt16($d, 6) -eq 2) {
            $pkts++; $n = [BitConverter]::ToUInt16($d, 12); $last = @()
            for ($i = 0; $i -lt $n; $i++) {
                $o = 16 + 40 * $i
                $last += '{0:x16} pos={1:F1},{2:F1},{3:F1} hp={4} flags={5}' -f [BitConverter]::ToUInt64($d, $o), [BitConverter]::ToSingle($d, $o + 8), [BitConverter]::ToSingle($d, $o + 12), [BitConverter]::ToSingle($d, $o + 16), [BitConverter]::ToInt16($d, $o + 36), $d[$o + 38]
            }
            if ($Play -eq 'companion' -and $Name -and $sentRep -lt 3) {
                $r = New-Object byte[] 28
                [BitConverter]::GetBytes([uint32]0x4F434C54).CopyTo($r, 0); [BitConverter]::GetBytes([uint16]6).CopyTo($r, 4)
                [BitConverter]::GetBytes([uint16]3).CopyTo($r, 6); $seq++; [BitConverter]::GetBytes([uint32]$seq).CopyTo($r, 8)
                [BitConverter]::GetBytes((Sid $Name)).CopyTo($r, 12)
                [BitConverter]::GetBytes([int32]$(if ($Kill) { 0 } else { $Health })).CopyTo($r, 20)
                [BitConverter]::GetBytes([uint32]$(if ($Kill) { 1 } else { 0 })).CopyTo($r, 24)
                [void]$udp.Send($r, 28, $dst); $sentRep++
            }
        }
    } catch [System.Net.Sockets.SocketException] { }
    Start-Sleep -Milliseconds 50
}
$udp.Close()
"fakeworld($Play): enemyPackets=$pkts reportsSent=$sentRep sid($Name)=$(if ($Name) { '{0:x16}' -f (Sid $Name) })"
$last
