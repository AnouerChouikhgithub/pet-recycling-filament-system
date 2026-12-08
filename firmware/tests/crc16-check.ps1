# crc16-check.ps1 - independent CRC-16/CCITT-FALSE reference (no hardware).
# poly 0x1021, init 0xFFFF, no reflection, xor-out 0.
# Run: powershell -ExecutionPolicy Bypass -File firmware\tests\crc16-check.ps1

function Get-Crc16CCITTFalse([byte[]]$bytes) {
    $crc = 0xFFFF
    foreach ($b in $bytes) {
        # NOTE: PowerShell -shl preserves the left operand's type; a Byte
        # shifted left by 8 wraps to 0.  Cast to Int before shifting.
        $crc = $crc -bxor (([int]$b) -shl 8)
        $crc = $crc -band 0xFFFF
        for ($i = 0; $i -lt 8; $i++) {
            if ($crc -band 0x8000) {
                $crc = (($crc -shl 1) -bxor 0x1021) -band 0xFFFF
            } else {
                $crc = ($crc -shl 1) -band 0xFFFF
            }
        }
    }
    return $crc
}

function Show-Vector([string]$label, [string]$text) {
    $bytes = [System.Text.Encoding]::ASCII.GetBytes($text)
    $crc = Get-Crc16CCITTFalse $bytes
    "{0,-58} -> 0x{1:X4}" -f $label, $crc
}

"=== CRC-16/CCITT-FALSE reference vectors ==="
Show-Vector '"" (empty)' ""
Show-Vector '"A"' "A"
Show-Vector '"12345678"' "12345678"
Show-Vector '"123456789" (canonical check value)' "123456789"
Show-Vector '"$3W" ' '$3W'
Show-Vector 'T-frame body (no CRC): "$3W,1,T,0,2450,245,20,3,500,0,0,1000"' '$3W,1,T,0,2450,245,20,3,500,0,0,1000'
Show-Vector 'C-frame body: "$3W,1,C,1,testcmd,setTargetTemperature,2450,4294967295"' '$3W,1,C,1,testcmd,setTargetTemperature,2450,4294967295'
Show-Vector 'H-frame body: "$3W,1,H,0"' '$3W,1,H,0'
Show-Vector 'T-frame body with fanPct: "$3W,1,T,0,2450,245,20,3,500,0,0,1000,100"' '$3W,1,T,0,2450,245,20,3,500,0,0,1000,100'
Show-Vector 'T-frame body with fanPct+fanAPct+fanBPct (A/B, current): "$3W,1,T,0,2450,245,20,3,500,0,0,1000,100,100,60"' '$3W,1,T,0,2450,245,20,3,500,0,0,1000,100,100,60'
Show-Vector 'T-frame body, longer values (uptime 10 digits): "$3W,1,T,7,2510,245,55,3,1250,0,0,4294967295,40,40,20"' '$3W,1,T,7,2510,245,55,3,1250,0,0,4294967295,40,40,20'
Show-Vector 'C-frame body, 36-char UUID id, 3-digit seq: "$3W,1,C,255,12345678-1234-1234-1234-123456789012,setTargetTemperature,2450,4294967295"' '$3W,1,C,255,12345678-1234-1234-1234-123456789012,setTargetTemperature,2450,4294967295'
