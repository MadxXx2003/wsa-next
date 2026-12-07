[CmdletBinding()]
param(
    [Parameter(Mandatory, Position = 0)][string]$InputVhdx,
    [Parameter(Mandatory, Position = 1)][string]$HalBinary,
    [Parameter(Mandatory, Position = 2)][string]$OutputVhdx,
    [string]$WslDistro = 'Ubuntu',
    [switch]$Reinject
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

function ConvertTo-WslPath {
    param([Parameter(Mandatory)][string]$WindowsPath)

    $converted = & wsl.exe --distribution $WslDistro --exec /usr/bin/wslpath -a -u $WindowsPath
    if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace(($converted -join ''))) {
        throw "WSL could not convert Windows path: $WindowsPath"
    }
    return ($converted -join '').Trim()
}

# Resolve inputs before crossing the Windows/WSL boundary.
foreach ($path in @($InputVhdx, $HalBinary)) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "Required input file not found: $path"
    }
}

$inputFull = (Resolve-Path -LiteralPath $InputVhdx).Path
$halFull = (Resolve-Path -LiteralPath $HalBinary).Path
$outputFull = [IO.Path]::GetFullPath($OutputVhdx)

if ($inputFull -ieq $outputFull) {
    throw 'Output VHDX must differ from input; in-place modification is refused.'
}
if (Test-Path -LiteralPath $outputFull) {
    throw "Output already exists; refusing to overwrite it: $outputFull"
}

$outputDirectory = Split-Path -Parent $outputFull
if (-not $outputDirectory) { $outputDirectory = (Get-Location).Path }
New-Item -ItemType Directory -Path $outputDirectory -Force | Out-Null

$injector = Join-Path $PSScriptRoot 'inject-nfc-hal.sh'
if (-not (Test-Path -LiteralPath $injector -PathType Leaf)) {
    throw "Linux injector not found: $injector"
}

$inputWsl = ConvertTo-WslPath $inputFull
$halWsl = ConvertTo-WslPath $halFull
$outputWsl = ConvertTo-WslPath $outputFull
$injectorWsl = ConvertTo-WslPath $injector
$reinjectMode = if ($Reinject) { '--reinject' } else { '--no-reinject' }

Write-Host "WSL distribution : $WslDistro"
Write-Host "Input VHDX       : $inputFull"
Write-Host "NFC HAL          : $halFull"
Write-Host "Output VHDX      : $outputFull"
Write-Host ''
Write-Host 'Running the existing Linux image-injection workflow under WSL2...'
if ($Reinject) {
    Write-Host 'Reinjection : explicitly enabled; the Linux preflight will check existing NFC markers.'
} else {
    Write-Host 'Reinjection : disabled; an existing or partial NFC injection will stop the run.'
}

# Keep the original inject-nfc-hal.sh pipeline intact:
#   VHDX -> temporary raw ext4 image -> debugfs/e2fsck edits -> dynamic VHDX.
# The raw image lives in WSL's temporary directory, not beside the source VHDX.
# No wsl --mount is needed for this conversion-based workflow.
$wslCommand = @'
set -Eeuo pipefail

kernel=$(/bin/uname -r)
case "$kernel" in
    *microsoft-standard-WSL2*) ;;
    *)
        echo "The selected distribution is not running under WSL2 (kernel: $kernel)." >&2
        exit 2
        ;;
esac

for tool in qemu-img debugfs e2fsck dumpe2fs resize2fs python3 awk grep sed truncate mktemp; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "Missing WSL tool: $tool" >&2
        if [ "$tool" = qemu-img ]; then
            echo "On Ubuntu, install it with: apt-get update && apt-get install qemu-utils" >&2
        elif [ "$tool" = debugfs ] || [ "$tool" = e2fsck ] || [ "$tool" = dumpe2fs ] || [ "$tool" = resize2fs ]; then
            echo "On Ubuntu, install it with: apt-get install e2fsprogs" >&2
        fi
        exit 2
    fi
done

exec bash "$1" "$2" "$3" "$4" "$5"
'@

# bash -c assigns the first argument after the command string to $0;
# the script path, three file paths, and reinjection mode arrive as $1..$5.
& wsl.exe --distribution $WslDistro --exec /bin/bash -lc $wslCommand _ $injectorWsl $inputWsl $halWsl $outputWsl $reinjectMode
$exitCode = $LASTEXITCODE
if ($exitCode -ne 0) {
    throw "NFC HAL injection failed in WSL (exit code $exitCode). The source VHDX was not used as the output."
}

if (-not (Test-Path -LiteralPath $outputFull -PathType Leaf)) {
    throw "WSL returned success but the output VHDX was not created: $outputFull"
}

Write-Host ''
Write-Host "Created patched image: $outputFull"
