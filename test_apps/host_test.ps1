# Host-side TDD: compile pure logic + a test file + the Unity shim with g++ and run it (no device needed).
# NOTE: keep this file ASCII-only. Windows PowerShell 5.1 parses BOM-less UTF-8 as GBK.
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File test_apps/host_test.ps1 <test_name_without_ext> <sources...>
# Example: ... -File test_apps/host_test.ps1 test_ir_level_stats main/ir_level_stats.cc
param(
    [Parameter(Mandatory = $true)][string]$Test,
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$Sources
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$out = Join-Path $env:TEMP 'lucky_host'
New-Item -ItemType Directory -Force $out | Out-Null
$exe = Join-Path $out "$Test.exe"
# The shim is force-included first and uses Unity's include guard, so the real unity.h is skipped.
$ccArgs = @('-std=gnu++17', '-O1', '-Wall', '-Wextra',
    "-include$root/test_apps/host_shim/unity.h",
    "-I$root/test_apps/main", "-I$root/test_apps/host_shim", "-I$root/main") +
    ($Sources | ForEach-Object { Join-Path $root $_ }) +
    @((Join-Path $root "test_apps/host_shim/host_main.cc"),
      (Join-Path $root "test_apps/main/$Test.cc"), '-o', $exe)
& g++ @ccArgs
if ($LASTEXITCODE -ne 0) { Write-Output "COMPILE FAILED (exit $LASTEXITCODE)"; exit 1 }
& $exe
exit $LASTEXITCODE
