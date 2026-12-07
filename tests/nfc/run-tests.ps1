# WSA-Next © 2026 Marek Wesołowski - wesmar
# Build and run portable NFC protocol tests with the Visual Studio compiler on Windows.
$ErrorActionPreference = 'Stop'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products '*' -property installationPath
if (-not $vs) { throw 'Visual Studio with C++ tools was not found.' }
$devcmd = Join-Path $vs 'Common7\Tools\VsDevCmd.bat'
if (-not (Test-Path -LiteralPath $devcmd)) { throw "VsDevCmd.bat not found: $devcmd" }

$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$out = Join-Path $env:RUNNER_TEMP 'wsa-nfc-protocol-tests.exe'
$source = Join-Path $PSScriptRoot 'ProtocolTests.cpp'
$include = Join-Path $root 'src'
$nfcInclude = Join-Path $root 'android\device\wsa\wsa_x86_64'
$command = 'call "' + $devcmd + '" -no_logo -arch=x64 && cl.exe /nologo /std:c++20 /EHsc /W4 /WX /I"' +
    $include + '" /I"' + $nfcInclude + '" "' + $source + '" /Fe:"' + $out + '" && "' + $out + '"'
& cmd.exe /d /s /c $command
if ($LASTEXITCODE -ne 0) { throw "NFC protocol tests failed ($LASTEXITCODE)." }
