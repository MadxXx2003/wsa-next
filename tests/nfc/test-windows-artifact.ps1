# Validate the compiled Windows NFC bridge before MSI packaging.
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [ValidateSet('x64', 'ARM64')] [string] $Platform,
    [Parameter(Mandatory)] [string] $BinaryPath
)
$ErrorActionPreference = 'Stop'

if (-not (Test-Path -LiteralPath $BinaryPath -PathType Leaf)) {
    throw "Compiled WSA-Next executable not found: $BinaryPath"
}
$item = Get-Item -LiteralPath $BinaryPath
if ($item.Length -lt 65536) {
    throw "Compiled executable is unexpectedly small ($($item.Length) bytes)."
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) { throw "vswhere.exe not found: $vswhere" }
$vs = & $vswhere -latest -products '*' -property installationPath
if (-not $vs) { throw 'Visual Studio installation was not found.' }
$dumpbin = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Filter dumpbin.exe -Recurse |
    Where-Object { $_.FullName -match '\\Hostx64\\x64\\dumpbin\.exe$' } |
    Sort-Object FullName -Descending | Select-Object -First 1
if (-not $dumpbin) { throw 'Visual Studio dumpbin.exe was not found.' }

$headers = & $dumpbin.FullName /nologo /headers $BinaryPath 2>&1 | Out-String
if ($LASTEXITCODE -ne 0) { throw "dumpbin /headers failed: $headers" }
$expected = if ($Platform -eq 'x64') { '8664 machine (x64)' } else { 'AA64 machine (ARM64)' }
if ($headers -notmatch [regex]::Escape($expected)) {
    throw "Expected $Platform PE machine ($expected) was not found."
}

$imports = & $dumpbin.FullName /nologo /imports $BinaryPath 2>&1 | Out-String
if ($LASTEXITCODE -ne 0) { throw "dumpbin /imports failed: $imports" }
foreach ($dll in 'WINSCARD.dll', 'WS2_32.dll') {
    if ($imports -notmatch [regex]::Escape($dll)) {
        throw "Expected NFC bridge dependency $dll is missing from the executable imports."
    }
}

Write-Host "[nfc-artifact-test] PASS: $Platform PE machine"
Write-Host "[nfc-artifact-test] PASS: PC/SC and socket imports"
Write-Host "[nfc-artifact-test] PASS: compiled executable ($($item.Length) bytes)"
