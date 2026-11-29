param([Parameter(Mandatory)][string]$Command, [int]$Port = 47600, [int]$TimeoutMs = 2000)
# Sends one text command to the mod's localhost control server and prints the reply.
$udp = New-Object System.Net.Sockets.UdpClient
$udp.Client.ReceiveTimeout = $TimeoutMs; $udp.Client.ReceiveBufferSize = 65536
try {
    $bytes = [Text.Encoding]::ASCII.GetBytes($Command)
    [void]$udp.Send($bytes, $bytes.Length, '127.0.0.1', $Port)
    $ep = New-Object System.Net.IPEndPoint([Net.IPAddress]::Any, 0)
    [Text.Encoding]::ASCII.GetString($udp.Receive([ref]$ep))
} catch {
    "no reply ($($_.Exception.InnerException.Message))"
} finally { $udp.Close() }

