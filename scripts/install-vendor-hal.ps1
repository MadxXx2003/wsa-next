[CmdletBinding()]
param(
    [string]$Adb = ".\\adb",
    [string]$Serial
)

$ErrorActionPreference = "Stop"
$HalName = "android.hardware.nfc@1.2-service.pcsc"
$ModuleDir = "/data/adb/modules/nfc-pcsc-adb"
$Payload = Join-Path $PSScriptRoot "payload"

if (Test-Path -LiteralPath $Adb) {
    $AdbExe = (Resolve-Path -LiteralPath $Adb).Path
} else {
    $cmd = Get-Command $Adb -ErrorAction SilentlyContinue
    if (-not $cmd) { throw "ADB executable not found: $Adb" }
    $AdbExe = $cmd.Source
}

function Invoke-Adb {
    param([string[]]$Arguments)
    $all = @()
    if ($Serial) { $all += @("-s", $Serial) }
    $all += $Arguments

    # Start-Process avoids PowerShell 5.1 converting native stderr output
    # (including successful adb push progress) into terminating errors.
    $stdoutFile = [System.IO.Path]::GetTempFileName()
    $stderrFile = [System.IO.Path]::GetTempFileName()
    try {
        $quotedArgs = @($all | ForEach-Object {
            '"' + ([string]$_).Replace('"', '\"') + '"'
        })
        $argumentLine = $quotedArgs -join ' '
        $process = Start-Process -FilePath $AdbExe -ArgumentList $argumentLine -NoNewWindow -Wait -PassThru -RedirectStandardOutput $stdoutFile -RedirectStandardError $stderrFile
        $exitCode = $process.ExitCode
        $stdout = @(Get-Content -LiteralPath $stdoutFile -ErrorAction SilentlyContinue)
        $stderr = @(Get-Content -LiteralPath $stderrFile -ErrorAction SilentlyContinue)
        $output = @($stdout) + $stderr
    } finally {
        Remove-Item -LiteralPath $stdoutFile, $stderrFile -Force -ErrorAction SilentlyContinue
    }
    if ($exitCode -ne 0) {
        throw "adb $($Arguments -join ' ') failed (exit $exitCode): $($output -join [Environment]::NewLine)"
    }
    return $output
}

$Hal = Join-Path $Payload "vendor/bin/hw/$HalName"
$InitRc = Join-Path $Payload "vendor/etc/init/nfc-pcsc.rc"
$Manifest = Join-Path $Payload "vendor/etc/vintf/manifest/manifest_nfc_pcsc.xml"
foreach ($file in @($Hal, $InitRc, $Manifest)) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) {
        throw "Required payload file is missing: $file"
    }
}

Write-Host "[1/6] Restarting adbd as root..."
Invoke-Adb @("root") | Write-Host
Invoke-Adb @("wait-for-device") | Out-Null
$policyState = Invoke-Adb @("shell", "test -s $ModuleDir/sepolicy.rule && test ! -f $ModuleDir/disable && echo READY || echo MISSING")
if (($policyState -join "").Trim() -ne "READY") {
    throw "The nfc-pcsc-adb Magisk policy module is missing or disabled. Install/enable it before installing the vendor service."
}
# The current experimental module bind-mounts /vendor after init parsed it.
# Remove those overlays first, then reboot once so the next run writes to the
# real vendor mount rather than through a still-mounted Magisk overlay.
$overlayState = Invoke-Adb @("shell", "( test -d $ModuleDir/system/vendor || test -f $ModuleDir/service.sh ) && echo PRESENT || echo ABSENT")
if (($overlayState -join "").Trim() -eq "PRESENT") {
    Write-Host "Removing the old Magisk vendor overlay and late-start launcher..."
    Invoke-Adb @("shell", "rm -f $ModuleDir/service.sh; rm -rf $ModuleDir/system/vendor; rm -f /data/adb/nfc-pcsc-hal.pid") | Out-Null
    Write-Warning "Reboot once to unmount the old Magisk overlay, then run this script again. The sepolicy.rule and module remain installed."
    exit 0
}

Write-Host "[2/6] Enabling persistent writable vendor overlay..."
Invoke-Adb @("remount") | Write-Host
$uid = (Invoke-Adb @("shell", "id", "-u") | Select-Object -Last 1).Trim()
if ($uid -ne "0") { throw "ADB shell is not root after adb root (uid=$uid)." }

Write-Host "[3/6] Installing the HAL and init/VINTF declarations into /vendor..."
Invoke-Adb @("shell", "mkdir", "-p", "/vendor/bin/hw", "/vendor/etc/init", "/vendor/etc/vintf/manifest") | Out-Null
Invoke-Adb @("push", $Hal, "/vendor/bin/hw/$HalName") | Write-Host
Invoke-Adb @("push", $InitRc, "/vendor/etc/init/nfc-pcsc.rc") | Write-Host
Invoke-Adb @("push", $Manifest, "/vendor/etc/vintf/manifest/manifest_nfc_pcsc.xml") | Write-Host
Invoke-Adb @("shell", "chown", "root:root", "/vendor/bin/hw/$HalName", "/vendor/etc/init/nfc-pcsc.rc", "/vendor/etc/vintf/manifest/manifest_nfc_pcsc.xml") | Out-Null
Invoke-Adb @("shell", "chmod", "0755", "/vendor/bin/hw/$HalName") | Out-Null
Invoke-Adb @("shell", "chmod", "0644", "/vendor/etc/init/nfc-pcsc.rc", "/vendor/etc/vintf/manifest/manifest_nfc_pcsc.xml") | Out-Null

# Use the ROM's file-context database for configuration files, then apply the
# HAL entrypoint type expected by the existing hal_nfc_default domain.
Invoke-Adb @("shell", "restorecon", "-F", "/vendor/etc/init/nfc-pcsc.rc", "/vendor/etc/vintf/manifest/manifest_nfc_pcsc.xml") | Out-Null
Invoke-Adb @("shell", "chcon", "u:object_r:hal_nfc_default_exec:s0", "/vendor/bin/hw/$HalName") | Out-Null

Write-Host "[4/6] Removing only the obsolete late-start launcher and its vendor overlays..."
# Keep module.prop and sepolicy.rule: the module still supplies the supplemental
# SELinux rules, but it must not launch a second HAL or shadow the real vendor files.
Invoke-Adb @("shell", "rm", "-f", "$ModuleDir/service.sh") | Out-Null
Invoke-Adb @("shell", "rm", "-rf", "$ModuleDir/system/vendor") | Out-Null
Invoke-Adb @("shell", "rm", "-f", "/data/adb/nfc-pcsc-hal.pid") | Out-Null

Write-Host "[5/6] Verifying installed files and labels..."
$checks = Invoke-Adb @("shell", "ls -lZ /vendor/bin/hw/$HalName /vendor/etc/init/nfc-pcsc.rc /vendor/etc/vintf/manifest/manifest_nfc_pcsc.xml; echo --- init rc ---; cat /vendor/etc/init/nfc-pcsc.rc")
$checks | Write-Host
$labelLine = $checks | Where-Object { $_ -match $HalName }
if (-not ($labelLine -match "u:object_r:hal_nfc_default_exec:s0")) {
    throw "HAL executable does not have hal_nfc_default_exec label. Do not reboot; inspect restorecon/chcon and SELinux policy."
}
if (-not (($checks -join "`n") -match 'interface android\.hardware\.nfc@1\.2::INfc default')) {
    throw "Installed init file does not contain the expected HIDL interface declaration."
}

Write-Host "[6/6] Installation staged. Reboot to let init parse /vendor/etc/init/nfc-pcsc.rc."
Write-Host "After reboot, check: .\\adb shell getprop init.svc.nfc-pcsc"
Write-Host "Then check registration: .\\adb shell lshal | Select-String 'android.hardware.nfc@1.2::INfc'"
Write-Warning "This script does not reboot automatically. Confirm the target device and reboot manually."
