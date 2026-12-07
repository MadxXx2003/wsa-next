[CmdletBinding()]
param(
    [string]$InstallFolder = (Join-Path $env:ProgramFiles 'WSA-Next'),
    [string]$OutputRoot = (Join-Path $PSScriptRoot '..\out\local-server'),
    [Parameter(Mandatory)][string]$PfxPath,
    [Parameter(Mandatory)][string]$RootCertificatePath,
    [string]$SignToolPath,
    [string]$MakeCatPath,
    [string]$BuildToolsCache = (Join-Path $env:LOCALAPPDATA 'WSA-Next\WindowsSdkBuildTools')
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

function Get-Sha256([string]$Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}
function Find-Tool([string]$Name, [string]$ExplicitPath) {
    if ($ExplicitPath) {
        if (-not (Test-Path -LiteralPath $ExplicitPath -PathType Leaf)) { throw "$Name not found: $ExplicitPath" }
        return (Resolve-Path -LiteralPath $ExplicitPath).Path
    }
    $found = Get-Command "$Name.exe" -ErrorAction SilentlyContinue
    if ($found) { return $found.Source }
    return $null
}

foreach ($path in @($InstallFolder, $PfxPath, $RootCertificatePath)) {
    if (-not (Test-Path -LiteralPath $path)) { throw "Required path not found: $path" }
}
$manifestPath = Join-Path $InstallFolder 'release.json'
$statePath = Join-Path $InstallFolder 'wsa-next.json'
if (-not (Test-Path -LiteralPath $manifestPath)) { throw "Installed manifest missing: $manifestPath" }
if (-not (Test-Path -LiteralPath $statePath)) { throw "Installed state missing: $statePath" }

$base = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
$state = Get-Content -LiteralPath $statePath -Raw | ConvertFrom-Json
if ($base.format -ne 1 -or -not $base.version -or -not $base.components) { throw 'Unsupported installed release manifest.' }
if (-not $state.components) { throw 'wsa-next.json has no installed component hash map.' }
$systemExtMatches = @($base.components | Where-Object { $_.id -eq 'system_ext' })
if ($systemExtMatches.Count -ne 1 -or $systemExtMatches[0].kind -ne 'disk') {
    throw 'Expected exactly one system_ext disk component.'
}

# MakePlan() compares packedSha256 with wsa-next.json to decide whether to download.
# Preserve those installed hashes; update only system_ext's uncompressed size and digest.
foreach ($item in $base.components) {
    $property = $state.components.PSObject.Properties[$item.id]
    if ($property) {
        $item.packedSha256 = [string]$property.Value
    } elseif (-not $item.optional -or ($item.id -eq 'wsapatch' -and [Environment]::OSVersion.Version.Build -ge 28000)) {
        throw "Required component '$($item.id)' has no installed hash; refusing a manifest that could trigger downloads."
    }
    if ($item.packedSha256 -and $item.packedSha256 -notmatch '^[0-9a-fA-F]{64}
        throw "Component '$($item.id)' has an invalid installed packedSha256."
    }

    # Match Install::Present() for required components, so the resulting plan cannot download them.
    if ($item.kind -eq 'disk' -or $item.kind -eq 'file') {
        $relativeTarget = [string]$item.target
        if ([IO.Path]::IsPathRooted($relativeTarget) -or $relativeTarget.Contains('..')) {
            throw "Unsafe target for component '$($item.id)': $relativeTarget"
        }
        $installedTarget = Join-Path $InstallFolder $relativeTarget
        $neededNow = -not $item.optional -or ($item.id -eq 'wsapatch' -and [Environment]::OSVersion.Version.Build -ge 28000)
        if ($neededNow -and -not (Test-Path -LiteralPath $installedTarget -PathType Leaf)) {
            throw "Required installed component is missing: $installedTarget"
        }
    } elseif ($item.kind -eq 'archive' -and $item.id -eq 'windows') {
        $archiveRoot = Join-Path $InstallFolder ([string]$item.target)
        if (-not (Test-Path -LiteralPath (Join-Path $archiveRoot 'AppxManifest.xml') -PathType Leaf)) {
            throw "Required Windows package archive is missing: $archiveRoot"
        }
    }
}

$component = $systemExtMatches[0]
$target = [string]$component.target
if ([IO.Path]::IsPathRooted($target) -or $target.Contains('..')) { throw "Unsafe system_ext target: $target" }
$imagePath = Join-Path $InstallFolder $target
if (-not (Test-Path -LiteralPath $imagePath -PathType Leaf)) { throw "Installed system_ext VHDX not found: $imagePath" }
Write-Host "Hashing installed system_ext: $imagePath"
$component.size = (Get-Item -LiteralPath $imagePath).Length
$component.sha256 = Get-Sha256 $imagePath
if ($component.packedSha256.Length -ne 64) { throw 'Invalid system_ext packedSha256.' }

$outDir = Join-Path $OutputRoot 'wsa-next'
New-Item -ItemType Directory -Path $outDir -Force | Out-Null
$localManifest = Join-Path $outDir 'manifest.json'
$catalog = Join-Path $outDir 'manifest.cat'
$json = $base | ConvertTo-Json -Depth 100
[IO.File]::WriteAllText($localManifest, $json + [Environment]::NewLine, [Text.UTF8Encoding]::new($false))

$SignToolPath = Find-Tool 'signtool' $SignToolPath
$MakeCatPath = Find-Tool 'makecat' $MakeCatPath
if (-not $SignToolPath -or -not $MakeCatPath) {
    $version = '10.0.28000.2957'
    $package = "microsoft.windows.sdk.buildtools.$version.nupkg"
    $packagePath = Join-Path $BuildToolsCache $package
    New-Item -ItemType Directory -Path $BuildToolsCache -Force | Out-Null
    if (-not (Test-Path -LiteralPath $packagePath)) {
        $uri = "https://api.nuget.org/v3-flatcontainer/microsoft.windows.sdk.buildtools/$version/$package"
        Write-Host "Downloading Windows SDK Build Tools $version NuGet package (not the full SDK)"
        Invoke-WebRequest -Uri $uri -OutFile $packagePath
    }
    $extract = Join-Path $BuildToolsCache $version
    if (-not (Test-Path -LiteralPath $extract)) {
        New-Item -ItemType Directory -Path $extract -Force | Out-Null
        Expand-Archive -LiteralPath $packagePath -DestinationPath $extract -Force
    }
    if (-not $SignToolPath) {
        $SignToolPath = Get-ChildItem -LiteralPath $extract -Filter signtool.exe -File -Recurse |
            Where-Object { $_.FullName -match '[\\/]x64[\\/]signtool\.exe$' } |
            Select-Object -First 1 -ExpandProperty FullName
    }
    if (-not $MakeCatPath) {
        $MakeCatPath = Get-ChildItem -LiteralPath $extract -Filter makecat.exe -File -Recurse |
            Where-Object { $_.FullName -match '[\\/]x64[\\/]makecat\.exe$' } |
            Select-Object -First 1 -ExpandProperty FullName
    }
}
if (-not $SignToolPath -or -not (Test-Path -LiteralPath $SignToolPath)) { throw 'Could not locate x64 signtool.exe.' }
if (-not $MakeCatPath -or -not (Test-Path -LiteralPath $MakeCatPath)) { throw 'Could not locate x64 makecat.exe.' }

$root = [Security.Cryptography.X509Certificates.X509Certificate2]::new([IO.File]::ReadAllBytes($RootCertificatePath))
if ($root.Subject -notlike '*CN=WSA-Next Local Code Signing Root CA*' -or
    $root.Thumbprint -ne '7AD38E0B54D1DA5873A2A295A9D542F0B781FDF2') {
    throw "Unexpected WSA-Next root certificate: $($root.Subject), $($root.Thumbprint)"
}
$password = Read-Host 'PFX password' -AsSecureString
$leafImported = $false
$rootImported = $false
$leafThumbprint = $null
try {
    $pfxPathResolved = (Resolve-Path -LiteralPath $PfxPath).Path
    $pfxBytes = [IO.File]::ReadAllBytes($pfxPathResolved)
    $plainPassword = [Net.NetworkCredential]::new('', $password).Password
    $pfxCert = [Security.Cryptography.X509Certificates.X509Certificate2]::new(
        $pfxBytes, $plainPassword,
        [Security.Cryptography.X509Certificates.X509KeyStorageFlags]::EphemeralKeySet
    )
    $leafThumbprint = $pfxCert.Thumbprint
    $pfxCert.Dispose()

    $existingLeaf = Get-ChildItem Cert:\CurrentUser\My | Where-Object Thumbprint -eq $leafThumbprint | Select-Object -First 1
    if (-not $existingLeaf) {
        Import-PfxCertificate -FilePath $pfxPathResolved -CertStoreLocation Cert:\CurrentUser\My -Password $password | Out-Null
        $leafImported = $true
    }
    $leaf = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Thumbprint -eq $leafThumbprint -and $_.HasPrivateKey } | Select-Object -First 1
    if (-not $leaf -or $leaf.Subject -notlike '*CN=WSA-Next Code Signing*' -or
        $leaf.Thumbprint -ne '4F8AB2C9BD6D3B91607A26D309EAD5E8B8804E53') {
        throw 'PFX does not contain the expected WSA-Next code-signing certificate and private key.'
    }
    if ([DateTime]::Now -lt $leaf.NotBefore -or [DateTime]::Now -gt $leaf.NotAfter) {
        throw 'Code-signing certificate is outside its validity period.'
    }

    $chain = [Security.Cryptography.X509Certificates.X509Chain]::new()
    try {
        $chain.ChainPolicy.TrustMode = [Security.Cryptography.X509Certificates.X509ChainTrustMode]::CustomRootTrust
        [void]$chain.ChainPolicy.CustomRootTrust.Add($root)
        $chain.ChainPolicy.RevocationMode = [Security.Cryptography.X509Certificates.X509RevocationMode]::NoCheck
        [void]$chain.ChainPolicy.ApplicationPolicy.Add([Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3'))
        if (-not $chain.Build($leaf)) {
            $status = ($chain.ChainStatus | ForEach-Object { "$($_.Status): $($_.StatusInformation.Trim())" }) -join '; '
            throw "Signing certificate does not chain to the supplied root: $status"
        }
    } finally { $chain.Dispose() }

    $existingRoot = Get-ChildItem Cert:\CurrentUser\Root | Where-Object Thumbprint -eq $root.Thumbprint | Select-Object -First 1
    if (-not $existingRoot) {
        Import-Certificate -FilePath (Resolve-Path -LiteralPath $RootCertificatePath).Path -CertStoreLocation Cert:\CurrentUser\Root | Out-Null
        $rootImported = $true
    }

    Remove-Item -LiteralPath $catalog -Force -ErrorAction SilentlyContinue
    $cdf = Join-Path $outDir 'manifest.cdf'
    $cdfText = @"
[CatalogHeader]
Name=manifest.cat
ResultDir=$outDir
PublicVersion=0x0000001
CatalogVersion=2
HashAlgorithms=SHA256
EncodingType=0x00010001

[CatalogFiles]
<HASH>manifest.json=manifest.json
"@
    Set-Content -LiteralPath $cdf -Value $cdfText -Encoding ASCII
    Push-Location $outDir
    try {
        & $MakeCatPath -v $cdf
        if ($LASTEXITCODE -ne 0) { throw "MakeCat failed: $LASTEXITCODE" }
        & $SignToolPath sign /sha1 $leafThumbprint /fd SHA256 $catalog
        if ($LASTEXITCODE -ne 0) { throw "SignTool signing failed: $LASTEXITCODE" }
        & $SignToolPath verify /pa /v /c $catalog $localManifest
        if ($LASTEXITCODE -ne 0) { throw "Catalog verification failed: $LASTEXITCODE" }
    } finally { Pop-Location }

    Write-Host "Manifest: $localManifest"
    Write-Host "Catalog: $catalog"
    Write-Host "system_ext size=$($component.size) sha256=$($component.sha256)"
    Write-Host "Preserved packedSha256=$($component.packedSha256); no VHDX download is required."
} finally {
    if ($rootImported) { Remove-Item -LiteralPath "Cert:\CurrentUser\Root\$($root.Thumbprint)" -Force -ErrorAction SilentlyContinue }
    if ($leafImported -and $leafThumbprint) { Remove-Item -LiteralPath "Cert:\CurrentUser\My\$leafThumbprint" -Force -ErrorAction SilentlyContinue }
    $root.Dispose()
    $password = $null
    $plainPassword = $null
    $pfxBytes = $null
}
) {
        throw "Component '$($item.id)' has an invalid installed packedSha256."
    }

    # Match Install::Present() for required components, so the resulting plan cannot download them.
    if ($item.kind -eq 'disk' -or $item.kind -eq 'file') {
        $relativeTarget = [string]$item.target
        if ([IO.Path]::IsPathRooted($relativeTarget) -or $relativeTarget.Contains('..')) {
            throw "Unsafe target for component '$($item.id)': $relativeTarget"
        }
        $installedTarget = Join-Path $InstallFolder $relativeTarget
        $neededNow = -not $item.optional -or ($item.id -eq 'wsapatch' -and [Environment]::OSVersion.Version.Build -ge 28000)
        if ($neededNow -and -not (Test-Path -LiteralPath $installedTarget -PathType Leaf)) {
            throw "Required installed component is missing: $installedTarget"
        }
    } elseif ($item.kind -eq 'archive' -and $item.id -eq 'windows') {
        $archiveRoot = Join-Path $InstallFolder ([string]$item.target)
        if (-not (Test-Path -LiteralPath (Join-Path $archiveRoot 'AppxManifest.xml') -PathType Leaf)) {
            throw "Required Windows package archive is missing: $archiveRoot"
        }
    }
}

$component = $systemExtMatches[0]
$target = [string]$component.target
if ([IO.Path]::IsPathRooted($target) -or $target.Contains('..')) { throw "Unsafe system_ext target: $target" }
$imagePath = Join-Path $InstallFolder $target
if (-not (Test-Path -LiteralPath $imagePath -PathType Leaf)) { throw "Installed system_ext VHDX not found: $imagePath" }
Write-Host "Hashing installed system_ext: $imagePath"
$component.size = (Get-Item -LiteralPath $imagePath).Length
$component.sha256 = Get-Sha256 $imagePath
if ($component.packedSha256.Length -ne 64) { throw 'Invalid system_ext packedSha256.' }

$outDir = Join-Path $OutputRoot 'wsa-next'
New-Item -ItemType Directory -Path $outDir -Force | Out-Null
$localManifest = Join-Path $outDir 'manifest.json'
$catalog = Join-Path $outDir 'manifest.cat'
$json = $base | ConvertTo-Json -Depth 100
[IO.File]::WriteAllText($localManifest, $json + [Environment]::NewLine, [Text.UTF8Encoding]::new($false))

$SignToolPath = Find-Tool 'signtool' $SignToolPath
$MakeCatPath = Find-Tool 'makecat' $MakeCatPath
if (-not $SignToolPath -or -not $MakeCatPath) {
    $version = '10.0.28000.2957'
    $package = "microsoft.windows.sdk.buildtools.$version.nupkg"
    $packagePath = Join-Path $BuildToolsCache $package
    New-Item -ItemType Directory -Path $BuildToolsCache -Force | Out-Null
    if (-not (Test-Path -LiteralPath $packagePath)) {
        $uri = "https://api.nuget.org/v3-flatcontainer/microsoft.windows.sdk.buildtools/$version/$package"
        Write-Host "Downloading Windows SDK Build Tools $version NuGet package (not the full SDK)"
        Invoke-WebRequest -Uri $uri -OutFile $packagePath
    }
    $extract = Join-Path $BuildToolsCache $version
    if (-not (Test-Path -LiteralPath $extract)) {
        New-Item -ItemType Directory -Path $extract -Force | Out-Null
        Expand-Archive -LiteralPath $packagePath -DestinationPath $extract -Force
    }
    if (-not $SignToolPath) {
        $SignToolPath = Get-ChildItem -LiteralPath $extract -Filter signtool.exe -File -Recurse |
            Where-Object { $_.FullName -match '[\\/]x64[\\/]signtool\.exe$' } |
            Select-Object -First 1 -ExpandProperty FullName
    }
    if (-not $MakeCatPath) {
        $MakeCatPath = Get-ChildItem -LiteralPath $extract -Filter makecat.exe -File -Recurse |
            Where-Object { $_.FullName -match '[\\/]x64[\\/]makecat\.exe$' } |
            Select-Object -First 1 -ExpandProperty FullName
    }
}
if (-not $SignToolPath -or -not (Test-Path -LiteralPath $SignToolPath)) { throw 'Could not locate x64 signtool.exe.' }
if (-not $MakeCatPath -or -not (Test-Path -LiteralPath $MakeCatPath)) { throw 'Could not locate x64 makecat.exe.' }

$root = [Security.Cryptography.X509Certificates.X509Certificate2]::new([IO.File]::ReadAllBytes($RootCertificatePath))
if ($root.Subject -notlike '*CN=WSA-Next Local Code Signing Root CA*' -or
    $root.Thumbprint -ne '7AD38E0B54D1DA5873A2A295A9D542F0B781FDF2') {
    throw "Unexpected WSA-Next root certificate: $($root.Subject), $($root.Thumbprint)"
}
$password = Read-Host 'PFX password' -AsSecureString
$leafImported = $false
$rootImported = $false
$leafThumbprint = $null
try {
    $pfxPathResolved = (Resolve-Path -LiteralPath $PfxPath).Path
    $pfxBytes = [IO.File]::ReadAllBytes($pfxPathResolved)
    $plainPassword = [Net.NetworkCredential]::new('', $password).Password
    $pfxCert = [Security.Cryptography.X509Certificates.X509Certificate2]::new(
        $pfxBytes, $plainPassword,
        [Security.Cryptography.X509Certificates.X509KeyStorageFlags]::EphemeralKeySet
    )
    $leafThumbprint = $pfxCert.Thumbprint
    $pfxCert.Dispose()

    $existingLeaf = Get-ChildItem Cert:\CurrentUser\My | Where-Object Thumbprint -eq $leafThumbprint | Select-Object -First 1
    if (-not $existingLeaf) {
        Import-PfxCertificate -FilePath $pfxPathResolved -CertStoreLocation Cert:\CurrentUser\My -Password $password | Out-Null
        $leafImported = $true
    }
    $leaf = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Thumbprint -eq $leafThumbprint -and $_.HasPrivateKey } | Select-Object -First 1
    if (-not $leaf -or $leaf.Subject -notlike '*CN=WSA-Next Code Signing*' -or
        $leaf.Thumbprint -ne '4F8AB2C9BD6D3B91607A26D309EAD5E8B8804E53') {
        throw 'PFX does not contain the expected WSA-Next code-signing certificate and private key.'
    }
    if ([DateTime]::Now -lt $leaf.NotBefore -or [DateTime]::Now -gt $leaf.NotAfter) {
        throw 'Code-signing certificate is outside its validity period.'
    }

    $chain = [Security.Cryptography.X509Certificates.X509Chain]::new()
    try {
        $chain.ChainPolicy.TrustMode = [Security.Cryptography.X509Certificates.X509ChainTrustMode]::CustomRootTrust
        [void]$chain.ChainPolicy.CustomRootTrust.Add($root)
        $chain.ChainPolicy.RevocationMode = [Security.Cryptography.X509Certificates.X509RevocationMode]::NoCheck
        [void]$chain.ChainPolicy.ApplicationPolicy.Add([Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3'))
        if (-not $chain.Build($leaf)) {
            $status = ($chain.ChainStatus | ForEach-Object { "$($_.Status): $($_.StatusInformation.Trim())" }) -join '; '
            throw "Signing certificate does not chain to the supplied root: $status"
        }
    } finally { $chain.Dispose() }

    $existingRoot = Get-ChildItem Cert:\CurrentUser\Root | Where-Object Thumbprint -eq $root.Thumbprint | Select-Object -First 1
    if (-not $existingRoot) {
        Import-Certificate -FilePath (Resolve-Path -LiteralPath $RootCertificatePath).Path -CertStoreLocation Cert:\CurrentUser\Root | Out-Null
        $rootImported = $true
    }

    $cdf = Join-Path $outDir 'manifest.cdf'
    $cdfText = @"
[CatalogHeader]
Name=manifest.cat
ResultDir=$outDir
PublicVersion=0x0000001
CatalogVersion=2
HashAlgorithms=SHA256
EncodingType=0x00010001

[CatalogFiles]
<HASH>manifest.json=manifest.json
"@
    Set-Content -LiteralPath $cdf -Value $cdfText -Encoding ASCII
    Push-Location $outDir
    try {
        & $MakeCatPath -v $cdf
        if ($LASTEXITCODE -ne 0) { throw "MakeCat failed: $LASTEXITCODE" }
        & $SignToolPath sign /sha1 $leafThumbprint /fd SHA256 $catalog
        if ($LASTEXITCODE -ne 0) { throw "SignTool signing failed: $LASTEXITCODE" }
        & $SignToolPath verify /pa /v /c $catalog $localManifest
        if ($LASTEXITCODE -ne 0) { throw "Catalog verification failed: $LASTEXITCODE" }
    } finally { Pop-Location }

    Write-Host "Manifest: $localManifest"
    Write-Host "Catalog: $catalog"
    Write-Host "system_ext size=$($component.size) sha256=$($component.sha256)"
    Write-Host "Preserved packedSha256=$($component.packedSha256); no VHDX download is required."
} finally {
    if ($rootImported) { Remove-Item -LiteralPath "Cert:\CurrentUser\Root\$($root.Thumbprint)" -Force -ErrorAction SilentlyContinue }
    if ($leafImported -and $leafThumbprint) { Remove-Item -LiteralPath "Cert:\CurrentUser\My\$leafThumbprint" -Force -ErrorAction SilentlyContinue }
    $root.Dispose()
    $password = $null
    $plainPassword = $null
    $pfxBytes = $null
}
