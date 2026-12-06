$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$ProgressPreference = 'SilentlyContinue'

function Write-Step([string]$Message) {
    Write-Host ("[{0:HH:mm:ss}] {1}" -f [DateTime]::UtcNow, $Message)
}
foreach ($name in 'WSA_SIGNING_PFX_BASE64', 'WSA_SIGNING_PFX_PASSWORD', 'WSA_ROOT_CA_CER_BASE64') {
    if ([string]::IsNullOrWhiteSpace([Environment]::GetEnvironmentVariable($name))) { throw "Required Actions secret is missing: $name" }
}

$work = Join-Path $env:RUNNER_TEMP 'wsa-next-signing'
New-Item -ItemType Directory -Path $work -Force | Out-Null
$pfxPath = Join-Path $work 'signing.pfx'
$rootPath = Join-Path $work 'root-ca.cer'
$signMsiPath = Join-Path $work 'sign-msi.ps1'
$leafExistedBefore = $false
$leafStoreChecked = $false
$rootCert = $null
$pfxHelper = Join-Path $work 'import-pfx.ps1'

function Invoke-Native([string]$File, [string[]]$Arguments) {
    Write-Step ("Running {0} {1}" -f (Split-Path $File -Leaf), ($Arguments -join ' '))
    & $File @Arguments
    if ($LASTEXITCODE -ne 0) { throw "Command failed with exit code $LASTEXITCODE for $File" }
}

function Invoke-BoundedProcess([string]$FilePath, [string[]]$ArgumentList, [int]$TimeoutSeconds, [string]$Label) {
    $stdout = Join-Path $env:RUNNER_TEMP "$Label.stdout.txt"
    $stderr = Join-Path $env:RUNNER_TEMP "$Label.stderr.txt"
    Write-Step "Starting $Label (timeout: $TimeoutSeconds seconds)"
    $process = Start-Process -FilePath $FilePath -ArgumentList $ArgumentList -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
        Write-Step "$Label exceeded timeout; terminating process"
        $process.Kill()
        $process.WaitForExit()
        throw "$Label timed out after $TimeoutSeconds seconds"
    }
    if (Test-Path $stdout) { Get-Content $stdout | ForEach-Object { Write-Host $_ } }
    if (Test-Path $stderr) { Get-Content $stderr | ForEach-Object { Write-Host $_ } }
    if ($process.ExitCode -ne 0) { throw "$Label failed with exit code $($process.ExitCode)" }
    Write-Step "$Label completed successfully"
}

function Assert-AuthenticodeSignature([string]$FilePath, [string]$ExpectedThumbprint, $TrustedRoot) {
    Write-Step "Checking Authenticode signature: $FilePath"
    $signature = Get-AuthenticodeSignature -LiteralPath $FilePath
    if (-not $signature.SignerCertificate) { throw "No Authenticode signer certificate found for $FilePath (status: $($signature.Status))." }
    if ($signature.SignerCertificate.Thumbprint -ne $ExpectedThumbprint) {
        throw "Unexpected signer for $FilePath. Expected $ExpectedThumbprint, got $($signature.SignerCertificate.Thumbprint)."
    }
    $untrustedPrivateRoot = $signature.Status -eq 'UnknownError' -and $signature.StatusMessage -like '*root certificate which is not trusted by the trust provider*'
    if ($signature.Status -ne 'Valid' -and -not $untrustedPrivateRoot) {
        throw "Authenticode signature validation failed for $($FilePath): $($signature.Status) - $($signature.StatusMessage)"
    }

    $chain = [System.Security.Cryptography.X509Certificates.X509Chain]::new()
    try {
        $chain.ChainPolicy.TrustMode = [System.Security.Cryptography.X509Certificates.X509ChainTrustMode]::CustomRootTrust
        [void]$chain.ChainPolicy.CustomTrustStore.Add($TrustedRoot)
        $chain.ChainPolicy.RevocationMode = [System.Security.Cryptography.X509Certificates.X509RevocationMode]::NoCheck
        [void]$chain.ChainPolicy.ApplicationPolicy.Add([System.Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3'))
        if (-not $chain.Build($signature.SignerCertificate)) {
            $status = ($chain.ChainStatus | ForEach-Object { "$($_.Status): $($_.StatusInformation.Trim())" }) -join '; '
            throw "Custom-root signer chain validation failed for $($FilePath): $status"
        }
    } finally {
        $chain.Dispose()
    }
    Write-Step "Authenticode signature and custom-root chain validated: $FilePath"
}

function Assert-CatalogMember([string]$CatalogPath, [string]$MemberPath) {
    $lines = @(& $signtool verify /pa /v /c $CatalogPath $MemberPath 2>&1)
    $exitCode = $LASTEXITCODE
    $output = $lines -join [Environment]::NewLine
    $memberFound = $output -match '(?im)^\s*File is signed in catalog:'
    $memberMissing = $output -match '(?im)^\s*SignTool Error:\s*(File not found in specified catalog|No signature found):?'
    $untrustedRoot = (
        $output -match '(?is)A certificate chain processed' -and
        $output -match '(?is)terminated in\s+a root' -and
        $output -match '(?is)certificate\s+which is not trusted by the trust provider\.'
    )
    $fileInvalid = $output -match '(?im)^\s*SignTool Error:\s*File not valid:'
    $signToolErrorCount = [regex]::Matches($output, '(?im)^\s*SignTool Error:').Count
    $singleVerificationError = $output -match '(?im)Number of errors:\s*1\b'
    if ($memberMissing -or -not $memberFound) {
        throw "Catalog membership verification failed for $MemberPath against $CatalogPath (SignTool exit $exitCode): $output"
    }
    if ($exitCode -eq 0) {
        Write-Step "Catalog membership verified by SignTool: $MemberPath"
        return
    }
    # An untrusted private root produces a trust-chain error plus a secondary
    # "File not valid" line, even though SignTool confirms catalog membership.
    # Accept only that exact two-line failure pattern; custom-root validation ran above.
    if ($exitCode -eq 1 -and $untrustedRoot -and $fileInvalid -and $signToolErrorCount -eq 2 -and $singleVerificationError) {
        Write-Step "Catalog membership verified; SignTool's only verification error is the private-root trust failure, checked separately: $MemberPath"
        # This exit code is an expected consequence of the runner not trusting
        # our private root. Do not let it become the PowerShell script's exit code.
        $global:LASTEXITCODE = 0
        return
    }
    throw "Catalog verification failed for $MemberPath against $CatalogPath (SignTool exit $exitCode): $output"
}

function Get-Sha256([string]$Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}

function Assert-PortableZip([string]$ZipPath, [string]$ExePath, [string]$LicensePath, [string]$LanguageDirectory) {
    $expected = @{
        'WSA-Next.exe' = $ExePath
        'LICENSE.md' = $LicensePath
    }
    foreach ($languageFile in (Get-ChildItem -LiteralPath $LanguageDirectory -Filter '*.lng' -File | Sort-Object Name)) {
        $expected["language/$($languageFile.Name)"] = $languageFile.FullName
    }
    $archive = [IO.Compression.ZipFile]::OpenRead($ZipPath)
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $entries = @($archive.Entries | Where-Object { -not $_.FullName.EndsWith('/') })
        if ($entries.Count -ne $expected.Count) {
            throw "Portable ZIP entry count mismatch for $ZipPath. Expected $($expected.Count), got $($entries.Count)."
        }
        $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        foreach ($entry in $entries) {
            if (-not $expected.ContainsKey($entry.FullName)) { throw "Unexpected portable ZIP entry: $($entry.FullName)" }
            if (-not $seen.Add($entry.FullName)) { throw "Duplicate portable ZIP entry: $($entry.FullName)" }
            $stream = $entry.Open()
            try { $entryHash = [Convert]::ToHexString($sha.ComputeHash($stream)) } finally { $stream.Dispose() }
            $sourceHash = Get-Sha256 $expected[$entry.FullName]
            if ($entryHash -ne $sourceHash) {
                throw "Portable ZIP content hash mismatch for $($entry.FullName) in $ZipPath."
            }
        }
        if ($seen.Count -ne $expected.Count) { throw "Portable ZIP is missing one or more expected files: $ZipPath" }
    } finally {
        $sha.Dispose()
        $archive.Dispose()
    }
    Write-Step "Portable ZIP contents and SHA-256 hashes validated: $ZipPath"
}

try {
    Write-Step 'Decoding signing certificate secrets'
    [IO.File]::WriteAllBytes($pfxPath, [Convert]::FromBase64String($env:WSA_SIGNING_PFX_BASE64))
    [IO.File]::WriteAllBytes($rootPath, [Convert]::FromBase64String($env:WSA_ROOT_CA_CER_BASE64))
    $password = ConvertTo-SecureString -String $env:WSA_SIGNING_PFX_PASSWORD -AsPlainText -Force

    Write-Step 'Loading and validating decoded root certificate'
    $expectedRootThumbprint = '7AD38E0B54D1DA5873A2A295A9D542F0B781FDF2'
    $rootCert = [System.Security.Cryptography.X509Certificates.X509Certificate2]::new([IO.File]::ReadAllBytes($rootPath))
    Write-Step ("Decoded root certificate: Subject='{0}', Thumbprint={1}, NotAfter={2:u}" -f $rootCert.Subject, $rootCert.Thumbprint, $rootCert.NotAfter.ToUniversalTime())
    if ($rootCert.Thumbprint -ne $expectedRootThumbprint) {
        throw "Decoded root certificate thumbprint mismatch. Expected $expectedRootThumbprint, got $($rootCert.Thumbprint)."
    }
    if ($rootCert.Subject -notlike '*CN=WSA-Next Local Code Signing Root CA*') {
        throw "Unexpected root certificate subject: $($rootCert.Subject)"
    }
    $now = [DateTime]::Now
    if ($now -lt $rootCert.NotBefore -or $now -gt $rootCert.NotAfter) {
        throw "Root certificate is outside its validity period ($($rootCert.NotBefore) to $($rootCert.NotAfter))."
    }

    Write-Step 'Importing private code-signing PFX into CurrentUser My'
    $expectedLeafThumbprint = '4F8AB2C9BD6D3B91607A26D309EAD5E8B8804E53'
    $leafExistedBefore = @(Get-ChildItem Cert:\CurrentUser\My | Where-Object Thumbprint -eq $expectedLeafThumbprint).Count -gt 0
    $leafStoreChecked = $true
    $env:WSA_SIGNING_PFX_PATH = $pfxPath
    @'
$ErrorActionPreference = 'Stop'
$password = ConvertTo-SecureString -String $env:WSA_SIGNING_PFX_PASSWORD -AsPlainText -Force
Import-PfxCertificate -FilePath $env:WSA_SIGNING_PFX_PATH -CertStoreLocation Cert:\CurrentUser\My -Password $password | Out-Null
Write-Output 'PFX import completed'
'@ | Set-Content -LiteralPath $pfxHelper -Encoding UTF8
    Invoke-BoundedProcess -FilePath (Get-Command pwsh).Source -ArgumentList @('-NoProfile', '-File', $pfxHelper) -TimeoutSeconds 30 -Label 'pfx-import'

    Write-Step 'Checking signing certificate thumbprint and private key'
    $leaf = Get-ChildItem Cert:\CurrentUser\My | Where-Object {
        $_.Thumbprint -eq $expectedLeafThumbprint -and $_.HasPrivateKey
    } | Select-Object -First 1
    if (-not $leaf) { throw 'PFX does not contain the expected code-signing certificate and private key.' }
    if ($leaf.Subject -notlike '*CN=WSA-Next Code Signing*') { throw 'Unexpected signing certificate subject.' }
    if ([DateTime]::Now -lt $leaf.NotBefore -or [DateTime]::Now -gt $leaf.NotAfter) {
        throw "Signing certificate is outside its validity period ($($leaf.NotBefore) to $($leaf.NotAfter))."
    }

    Write-Step 'Locating Windows SDK SignTool and MakeCat'
    $programFilesX86 = [Environment]::GetEnvironmentVariable('ProgramFiles(x86)')
    $sdkRoot = Join-Path $programFilesX86 'Windows Kits\10\bin'
    $sdkVersions = Get-ChildItem -LiteralPath $sdkRoot -Directory | Sort-Object Name -Descending
    $signtool = $null
    $makecat = $null
    foreach ($version in $sdkVersions) {
        $candidateSign = Join-Path $version.FullName 'x64\signtool.exe'
        $candidateCat = Join-Path $version.FullName 'x64\makecat.exe'
        $candidateCatX86 = Join-Path $version.FullName 'x86\makecat.exe'
        if (-not $signtool -and (Test-Path -LiteralPath $candidateSign)) { $signtool = $candidateSign }
        if (-not $makecat -and (Test-Path -LiteralPath $candidateCat)) { $makecat = $candidateCat }
        if (-not $makecat -and (Test-Path -LiteralPath $candidateCatX86)) { $makecat = $candidateCatX86 }
    }
    if (-not $signtool) { throw 'Windows SDK signtool.exe was not found.' }
    if (-not $makecat) { throw 'Windows SDK makecat.exe was not found.' }
    Write-Step "Using SignTool: $signtool"
    Write-Step "Using MakeCat: $makecat"

    $env:WSA_SIGNTOOL_PATH = $signtool
    $env:WSA_SIGNING_THUMBPRINT = $leaf.Thumbprint
    $env:WSA_SIGNING_ROOT_PATH = $rootPath
    $env:WSA_SIGNING_ROOT_THUMBPRINT = $expectedRootThumbprint
    @'
param([Parameter(Mandatory)][string]$File)
$ErrorActionPreference = 'Stop'
Write-Host "Signing MSI: $File"
& $env:WSA_SIGNTOOL_PATH sign /sha1 $env:WSA_SIGNING_THUMBPRINT /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 $File
if ($LASTEXITCODE -ne 0) { throw "MSI signing failed with exit code $LASTEXITCODE" }

$signature = Get-AuthenticodeSignature -LiteralPath $File
if (-not $signature.SignerCertificate -or $signature.SignerCertificate.Thumbprint -ne $env:WSA_SIGNING_THUMBPRINT) {
    throw "MSI signer certificate mismatch or missing signature: $($signature.Status)"
}
$untrustedPrivateRoot = $signature.Status -eq 'UnknownError' -and $signature.StatusMessage -like '*root certificate which is not trusted by the trust provider*'
if ($signature.Status -ne 'Valid' -and -not $untrustedPrivateRoot) {
    throw "MSI Authenticode signature validation failed: $($signature.Status) - $($signature.StatusMessage)"
}
$root = [Security.Cryptography.X509Certificates.X509Certificate2]::new([IO.File]::ReadAllBytes($env:WSA_SIGNING_ROOT_PATH))
if ($root.Thumbprint -ne $env:WSA_SIGNING_ROOT_THUMBPRINT) { throw 'MSI trusted root thumbprint mismatch.' }
$chain = [Security.Cryptography.X509Certificates.X509Chain]::new()
try {
    $chain.ChainPolicy.TrustMode = [Security.Cryptography.X509Certificates.X509ChainTrustMode]::CustomRootTrust
    [void]$chain.ChainPolicy.CustomTrustStore.Add($root)
    $chain.ChainPolicy.RevocationMode = [Security.Cryptography.X509Certificates.X509RevocationMode]::NoCheck
    [void]$chain.ChainPolicy.ApplicationPolicy.Add([Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3'))
    if (-not $chain.Build($signature.SignerCertificate)) {
        $status = ($chain.ChainStatus | ForEach-Object { "$($_.Status): $($_.StatusInformation.Trim())" }) -join '; '
        throw "MSI custom-root chain validation failed: $status"
    }
} finally {
    $chain.Dispose()
    $root.Dispose()
}
Write-Host "MSI signature and custom-root chain validated"
'@ | Set-Content -LiteralPath $signMsiPath -Encoding UTF8

    # Reuse the successful build-matrix artifacts; do not compile both architectures a second time.
    foreach ($platform in 'x64') {
        $arch = 'x64'
        $source = Join-Path $env:GITHUB_WORKSPACE "out\unsigned\$arch"
        $bin = Join-Path $env:GITHUB_WORKSPACE 'bin'
        Write-Step "Preparing previously built $platform artifacts from $source"
        $exeSource = Join-Path $source 'WSA-Next.exe'
        $languageSource = Join-Path $source 'language'
        if (-not (Test-Path -LiteralPath $exeSource)) {
            $listing = if (Test-Path -LiteralPath $source) { (Get-ChildItem -LiteralPath $source -Recurse -File | Select-Object -ExpandProperty FullName) -join ' | ' } else { '<artifact directory missing>' }
            throw "Expected build artifact not found: $exeSource. Contents: $listing"
        }
        if (-not (Test-Path -LiteralPath $languageSource)) { throw "Language files missing from build artifact: $languageSource" }
        New-Item -ItemType Directory -Path $bin -Force | Out-Null
        Copy-Item -LiteralPath $exeSource -Destination $bin -Force
        if (Test-Path -LiteralPath (Join-Path $bin 'language')) { Remove-Item -LiteralPath (Join-Path $bin 'language') -Recurse -Force }
        Copy-Item -LiteralPath $languageSource -Destination $bin -Recurse -Force

        $exe = Join-Path $bin 'WSA-Next.exe'
        Write-Step "Signing $platform executable"
        Invoke-Native $signtool @('sign', '/sha1', $leaf.Thumbprint, '/fd', 'SHA256', '/tr', 'http://timestamp.digicert.com', '/td', 'SHA256', $exe)
        Write-Step "Verifying $platform executable"
        Assert-AuthenticodeSignature -FilePath $exe -ExpectedThumbprint $leaf.Thumbprint -TrustedRoot $rootCert

        Write-Step "Building and signing $platform MSI and portable ZIP from signed executable"
        & (Join-Path $env:GITHUB_WORKSPACE 'build_msi.ps1') -Platform $platform -SignScript $signMsiPath -ExpectedSignerThumbprint $leaf.Thumbprint -TrustedRootCertificatePath $rootPath -TrustedRootThumbprint $expectedRootThumbprint
        if ($LASTEXITCODE -ne 0) { throw "MSI packaging failed for $platform (exit code $LASTEXITCODE)." }

        $prefix = 'WSA-Next'
        $folder = 'windows-x64'
        $target = Join-Path $env:GITHUB_WORKSPACE "out\signed-release\$folder"
        $msi = Join-Path $bin "$prefix.msi"
        $zip = Join-Path $bin "$prefix.zip"
        $license = Join-Path $env:GITHUB_WORKSPACE 'LICENSE.md'
        foreach ($package in $exe, $msi, $zip) {
            if (-not (Test-Path -LiteralPath $package)) { throw "Missing signed package output: $package" }
        }

        # Re-verify the final package inputs, not merely the earlier signing commands.
        Assert-AuthenticodeSignature -FilePath $exe -ExpectedThumbprint $leaf.Thumbprint -TrustedRoot $rootCert
        Assert-AuthenticodeSignature -FilePath $msi -ExpectedThumbprint $leaf.Thumbprint -TrustedRoot $rootCert
        Assert-PortableZip -ZipPath $zip -ExePath $exe -LicensePath $license -LanguageDirectory (Join-Path $bin 'language')

        $sourcePackages = @("$prefix.msi", "$prefix.zip", 'WSA-Next.exe')
        $sourceHashes = @{}
        foreach ($file in $sourcePackages) {
            $sourcePath = Join-Path $bin $file
            $sourceHashes[$file] = Get-Sha256 $sourcePath
        }
        New-Item -ItemType Directory -Path $target -Force | Out-Null
        foreach ($file in $sourcePackages) {
            $sourcePath = Join-Path $bin $file
            $targetPath = Join-Path $target $file
            Copy-Item -LiteralPath $sourcePath -Destination $targetPath -Force
            $targetHash = Get-Sha256 $targetPath
            if ($targetHash -ne $sourceHashes[$file]) {
                throw "Staged artifact hash mismatch for $targetPath."
            }
            Write-Step "Staged $file SHA-256=$targetHash"
        }

        # Verify the exact copies that will be uploaded by the release workflow.
        Assert-AuthenticodeSignature -FilePath (Join-Path $target 'WSA-Next.exe') -ExpectedThumbprint $leaf.Thumbprint -TrustedRoot $rootCert
        Assert-AuthenticodeSignature -FilePath (Join-Path $target "$prefix.msi") -ExpectedThumbprint $leaf.Thumbprint -TrustedRoot $rootCert
        Assert-PortableZip -ZipPath (Join-Path $target "$prefix.zip") -ExePath (Join-Path $target 'WSA-Next.exe') -LicensePath $license -LanguageDirectory (Join-Path $bin 'language')
        Write-Step "Completed signed $platform Windows artifacts; staged hashes and signatures verified"
    }

    foreach ($arch in 'x64') {
        $componentDir = Join-Path $env:GITHUB_WORKSPACE "out\nfc-components\$arch"
        $manifest = Join-Path $componentDir 'manifest.json'
        Write-Step "Generating $arch Android component catalog"
        if (-not (Test-Path -LiteralPath $manifest)) { throw "Missing $arch Android manifest: $manifest" }
        $cdf = Join-Path $componentDir 'manifest.cdf'
        $cdfText = @"
[CatalogHeader]
Name=manifest.cat
ResultDir=$componentDir
PublicVersion=0x0000001
CatalogVersion=2
HashAlgorithms=SHA256
EncodingType=0x00010001

[CatalogFiles]
<HASH>manifest.json=manifest.json
"@
        Set-Content -LiteralPath $cdf -Value $cdfText -Encoding ASCII
        Push-Location $componentDir
        try { Invoke-Native $makecat @('-v', $cdf) } finally { Pop-Location }

        $catalog = Join-Path $componentDir 'manifest.cat'
        if (-not (Test-Path -LiteralPath $catalog)) { throw "MakeCat did not create $catalog" }
        Write-Step "Signing $arch Android catalog"
        Invoke-Native $signtool @('sign', '/sha1', $leaf.Thumbprint, '/fd', 'SHA256', '/tr', 'http://timestamp.digicert.com', '/td', 'SHA256', $catalog)
        Write-Step "Verifying $arch Android catalog signature, custom-root chain, and manifest membership"
        Assert-AuthenticodeSignature -FilePath $catalog -ExpectedThumbprint $leaf.Thumbprint -TrustedRoot $rootCert
        Assert-CatalogMember -CatalogPath $catalog -MemberPath $manifest

        $target = Join-Path $env:GITHUB_WORKSPACE "out\signed-release\nfc-components\$arch"
        New-Item -ItemType Directory -Path $target -Force | Out-Null
        Copy-Item -LiteralPath $manifest, $catalog, (Join-Path $componentDir 'system_ext.vhdx.zst') -Destination $target
        Write-Step "Completed signed $arch Android catalog"
    }
    Write-Step 'All release binaries and Android catalogs were signed and verified.'
} finally {
    Write-Step 'Cleaning temporary signing material and certificate stores'
    if ($leafStoreChecked -and -not $leafExistedBefore) {
        $temporaryLeaf = Get-ChildItem Cert:\CurrentUser\My | Where-Object Thumbprint -eq '4F8AB2C9BD6D3B91607A26D309EAD5E8B8804E53' | Select-Object -First 1
        if ($temporaryLeaf) { Remove-Item -LiteralPath "Cert:\CurrentUser\My\$($temporaryLeaf.Thumbprint)" -Force -ErrorAction SilentlyContinue }
    }
    if ($rootCert) { $rootCert.Dispose() }
    Remove-Item -LiteralPath $pfxPath, $rootPath, $signMsiPath, $pfxHelper -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}
# SignTool's catalog-membership check can legitimately return 1 on this
# self-signed-root runner. All accepted verification failures are checked
# independently above; explicitly report success after cleanup.
exit 0
