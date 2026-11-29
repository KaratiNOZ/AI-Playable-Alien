$p = (Get-Process AI.exe -ErrorAction SilentlyContinue | Select-Object -First 1).Path
if (-not $p) { Write-Output 'AI.exe not running'; exit }
Write-Output $p
$b = [IO.File]::ReadAllBytes($p)
$pe = [BitConverter]::ToInt32($b, 0x3c)
$stamp = [BitConverter]::ToUInt32($b, $pe + 8)
$size = [BitConverter]::ToUInt32($b, $pe + 24 + 56)
Write-Output ('stamp={0:X8} size={1:X8}' -f $stamp, $size)
Copy-Item $p (Join-Path $PSScriptRoot '..\..\build-ghidra\AI-alt.exe') -Force
Write-Output 'copied to build-ghidra/AI-alt.exe'
