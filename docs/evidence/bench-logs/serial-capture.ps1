# serial-capture.ps1 - TEST-ONLY bench helper (created by the test session).
# Opens one serial port, optionally sends ONE line, captures for N seconds
# with a timestamp per line, saves to a log file, closes the port.
# Usage:
#   powershell.exe -NoProfile -File serial-capture.ps1 -Port COM9 -Baud 9600 `
#     -Seconds 20 -Log t1-mega.log
#   ... -Send "PING" [-SendDelaySec 2]   (sent 3 s after open + delay)
#   ... -Reset                           (RTS pulse after open, ESP32 reset)
param(
    [Parameter(Mandatory=$true)][string]$Port,
    [Parameter(Mandatory=$true)][int]$Baud,
    [Parameter(Mandatory=$true)][int]$Seconds,
    [Parameter(Mandatory=$true)][string]$Log,
    [string]$Send = "",
    [int]$SendDelaySec = 0,
    [switch]$Reset,
    [int]$SettleSec = 3
)
$ErrorActionPreference = 'Stop'

function Write-LogLine([System.IO.StreamWriter]$w, [string]$text) {
    $ts = (Get-Date).ToString('HH:mm:ss.fff')
    $w.WriteLine($ts + ' ' + $text)
}

$sp = New-Object System.IO.Ports.SerialPort
$sp.PortName  = $Port
$sp.BaudRate  = $Baud
$sp.Parity    = [System.IO.Ports.Parity]::None
$sp.DataBits  = 8
$sp.StopBits  = [System.IO.Ports.StopBits]::One
$sp.NewLine   = "`n"
$sp.WriteTimeout = 1000
try {
    $sp.Open()
} catch {
    Write-Output ("ERROR: cannot open port " + $Port + ": " + $_.Exception.Message)
    exit 2
}

$w = New-Object System.IO.StreamWriter($Log, $false, [System.Text.Encoding]::ASCII)
$w.AutoFlush = $true
$started = (Get-Date).ToString('yyyy-MM-dd HH:mm:ss.fff')
Write-LogLine $w ("### capture start " + $started + " port=" + $Port + " baud=" + $Baud + " seconds=" + $Seconds + " send='" + $Send + "' sendDelaySec=" + $SendDelaySec + " reset=" + $Reset)

try {
    if ($Reset) {
        # RTS pulse (EN line on typical ESP32 auto-reset circuits), DTR low.
        $sp.DtrEnable = $false
        $sp.RtsEnable = $true
        Start-Sleep -Milliseconds 150
        $sp.RtsEnable = $false
        Write-LogLine $w "### RTS reset pulse done"
    }
    # Opening the Mega port resets it (DTR): settle (default 3 s) before I/O.
    # NOTE: SettleSec=0 is only used for passive boot-line capture (no send).
    if ($SettleSec -gt 0) { Start-Sleep -Seconds $SettleSec }
    if ($Send -ne "") {
        if ($SendDelaySec -gt 0) { Start-Sleep -Seconds $SendDelaySec }
        $sp.Write($Send + "`n")
        Write-LogLine $w ("### SENT: '" + $Send + "'")
    }
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $deadline = $Seconds
    $partial = ""
    while ($sw.Elapsed.TotalSeconds -lt $deadline) {
        $chunk = $sp.ReadExisting()
        if ($chunk.Length -gt 0) {
            $partial += $chunk
            $parts = $partial -split "`n"
            $partial = $parts[$parts.Length - 1]
            for ($i = 0; $i -lt $parts.Length - 1; $i++) {
                $line = $parts[$i].TrimEnd("`r")
                if ($line.Length -gt 0) { Write-LogLine $w $line }
            }
        }
        Start-Sleep -Milliseconds 20
    }
    if ($partial.TrimEnd("`r").Length -gt 0) {
        Write-LogLine $w ($partial.TrimEnd("`r") + "   ### (no trailing newline at capture end)")
    }
    Write-LogLine $w "### capture end"
} finally {
    if ($sp.IsOpen) { $sp.Close() }
    $sp.Dispose()
    $w.Close()
}
Write-Output ("DONE " + $Log)
