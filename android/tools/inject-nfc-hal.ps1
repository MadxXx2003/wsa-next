[CmdletBinding()]
param(
    [Parameter(Mandatory, Position = 0)][string]$InputVhdx,
    [Parameter(Mandatory, Position = 1)][string]$HalBinary,
    [Parameter(Mandatory, Position = 2)][string]$OutputVhdx,
    [string]$Msys2Root = $env:MSYS2_ROOT
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
function Resolve-MsysPath([string]$Path) {
    $resolved = (Resolve-Path -LiteralPath $Path).Path
    $converted = & $script:Cygpath -u $resolved
    if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($converted)) { throw "Could not convert path: $resolved" }
    return $converted.Trim()
}
if (-not $Msys2Root) {
    foreach ($candidate in @('C:\msys64', 'C:\tools\msys64', "$env:ProgramFiles\MSYS2")) {
        if (Test-Path (Join-Path $candidate 'usr\bin\bash.exe')) { $Msys2Root = $candidate; break }
    }
}
if (-not $Msys2Root) { throw 'MSYS2 not found. Set -Msys2Root or MSYS2_ROOT.' }
$bash = Join-Path $Msys2Root 'usr\bin\bash.exe'
$script:Cygpath = Join-Path $Msys2Root 'usr\bin\cygpath.exe'
$injector = Join-Path $PSScriptRoot 'inject-nfc-hal.sh'
foreach ($path in @($bash, $script:Cygpath, $injector)) {
    if (-not (Test-Path -LiteralPath $path)) { throw "Required file not found: $path" }
}
foreach ($path in @($InputVhdx, $HalBinary)) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Input file not found: $path" }
}
$inputFull = (Resolve-Path -LiteralPath $InputVhdx).Path
$outputFull = [IO.Path]::GetFullPath($OutputVhdx)
if ($inputFull -ieq $outputFull) { throw 'Output VHDX must differ from input; in-place modification is refused.' }
New-Item -ItemType Directory -Path (Split-Path -Parent $outputFull) -Force | Out-Null
$env:MSYSTEM = 'UCRT64'
$env:CHERE_INVOKING = '1'
$env:NFC_INJECT_SCRIPT = Resolve-MsysPath $injector
$env:NFC_INPUT_VHDX = Resolve-MsysPath $inputFull
$env:NFC_HAL_BINARY = Resolve-MsysPath $HalBinary
$env:NFC_OUTPUT_VHDX = (& $script:Cygpath -u $outputFull).Trim()
if ($LASTEXITCODE -ne 0 -or -not $env:NFC_OUTPUT_VHDX) { throw 'Could not convert output path for MSYS2.' }
$preflight = @'
set -e
for tool in qemu-img debugfs e2fsck dumpe2fs resize2fs python3; do
    command -v "$tool" >/dev/null || {
        echo "Missing MSYS2 tool: $tool" >&2
        echo "Install: pacman -S --needed e2fsprogs mingw-w64-ucrt-x86_64-qemu-image-util mingw-w64-ucrt-x86_64-python" >&2
        exit 2
    }
done
exec bash "$NFC_INJECT_SCRIPT" "$NFC_INPUT_VHDX" "$NFC_HAL_BINARY" "$NFC_OUTPUT_VHDX"
'@
& $bash -lc $preflight
if ($LASTEXITCODE -ne 0) { throw "NFC HAL injection failed (MSYS2 exit code $LASTEXITCODE)." }
Write-Host "Created patched image: $outputFull"
