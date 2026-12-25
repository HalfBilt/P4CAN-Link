[CmdletBinding()]
param(
    [string]$ArduinoCli = '',
    [string]$Hosted = 'C6',
    [string[]]$Languages = @('zh-CN', 'en')
)
# P4CAN-Fusion 一键构建入口（默认构建 P4+C6 v3.2 中文版与英文版到 Final-Build/）
$ErrorActionPreference = 'Stop'
$sketch = $PSScriptRoot
$python = (Get-Command python -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
if ([string]::IsNullOrWhiteSpace($ArduinoCli)) {
    $cmd = Get-Command arduino-cli -CommandType Application -ErrorAction SilentlyContinue
    if ($cmd) { $ArduinoCli = $cmd.Source }
}
$argsList = @((Join-Path $sketch 'tools/build_release.py'), '--hosted', $Hosted, '--languages') + $Languages
if (-not [string]::IsNullOrWhiteSpace($ArduinoCli)) {
    $argsList += @('--cli', $ArduinoCli)
}
& $python @argsList
