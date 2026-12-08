# Build and run portable protocol and NCI tests with MSVC.
$ErrorActionPreference = 'Stop'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products '*' -property installationPath
if (-not $vs) { throw 'Visual Studio with C++ tools was not found.' }
$devcmd = Join-Path $vs 'Common7\Tools\VsDevCmd.bat'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$out = Join-Path $env:RUNNER_TEMP 'nfc-protocol-tests.exe'
$source = Join-Path $PSScriptRoot 'ProtocolTests.cpp'
$command = 'call "' + $devcmd + '" -no_logo -arch=x64 && cl.exe /nologo /std:c++20 /EHsc /W4 /WX /I"' +
    (Join-Path $root 'pc-host') + '" /I"' + (Join-Path $root 'android\nfc-hal') + '" "' + $source + '" /Fe:"' + $out + '" && "' + $out + '"'
& cmd.exe /d /s /c $command
if ($LASTEXITCODE -ne 0) { throw "NFC protocol tests failed ($LASTEXITCODE)." }
