# Build, verify and stage the local release files.
param()
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'release-artifact.ps1')
function Remove-PackageArtifacts([string]$Directory, [string[]]$Names) {
    if (![IO.Directory]::Exists($Directory)) { return }
    try {
        foreach ($name in $Names) {
            [IO.File]::Delete((Join-Path $Directory $name))
        }
        [IO.Directory]::Delete($Directory)
    } catch {
        Write-Warning "Unable to remove '$Directory'. $($_.Exception.Message)"
    }
}

$releaseRoot = [IO.Directory]::CreateDirectory((Join-Path $projectRoot 'out/release')).FullName
$lockPath = Join-Path $releaseRoot '.package.lock'
try {
    $lock = [IO.File]::Open($lockPath, 'OpenOrCreate', 'ReadWrite', 'None')
} catch {
    throw "Could not acquire the release package lock at '$lockPath'. $($_.Exception.Message)"
}
$temporary = $null
Push-Location $projectRoot
try {
    . ./scripts/enter-dev-shell.ps1
    cmake --preset windows-x64-release
    if ($LASTEXITCODE -ne 0) { throw 'Release configure failed' }
    cmake --build --preset windows-x64-release
    if ($LASTEXITCODE -ne 0) { throw 'Release build failed' }
    $binary = Get-Item -LiteralPath 'out/build/windows-x64-release/Loadbar.exe'
    $testedHash = (Get-FileHash -LiteralPath $binary.FullName).Hash
    ctest --preset windows-x64-release --output-on-failure --no-tests=error
    if ($LASTEXITCODE -ne 0) { throw 'Release tests failed' }
    $version = $binary.VersionInfo.ProductVersion
    if ($version -notmatch '\A[0-9]+\.[0-9]+\.[0-9]+\z') {
        throw 'Invalid embedded release version'
    }
    $stage = Join-Path $releaseRoot $version
    $backup = Join-Path $releaseRoot ".$version.previous"
    if ([IO.Directory]::Exists($backup)) {
        if ([IO.Directory]::Exists($stage)) {
            throw "A previous package is still at '$backup'. Inspect it before retrying."
        }
        [IO.Directory]::Move($backup, $stage)
    }
    $archiveName = "Loadbar-$version-windows-x64.zip"
    $artifactNames = @('Loadbar.exe', $archiveName, 'SHA256SUMS.txt')
    $temporary = [IO.Directory]::CreateDirectory(
        (Join-Path $releaseRoot ".$version.$([Guid]::NewGuid().ToString('N')).tmp")).FullName
    $executable = Join-Path $temporary 'Loadbar.exe'
    $archive = Join-Path $temporary $archiveName
    Copy-Item -LiteralPath $binary.FullName -Destination $executable
    $exeHash = (Get-FileHash -LiteralPath $executable).Hash
    if ($exeHash -ne $testedHash) { throw 'The release executable changed during packaging' }
    Assert-LoadbarReleaseImage $executable
    Compress-Archive -LiteralPath $executable -DestinationPath $archive -CompressionLevel Optimal
    $zip = [IO.Compression.ZipFile]::OpenRead($archive)
    try {
        if ($zip.Entries.Count -ne 1 -or $zip.Entries[0].FullName -cne 'Loadbar.exe') {
            throw 'Release archive must contain only Loadbar.exe'
        }
        $stream = $zip.Entries[0].Open()
        try {
            $packedHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($stream))
            if ($packedHash -ne $exeHash) {
                throw 'Archived executable differs from staged executable'
            }
        } finally { $stream.Dispose() }
    } finally { $zip.Dispose() }
    $archiveHash = (Get-FileHash -LiteralPath $archive).Hash.ToLowerInvariant()
    $checksums = @("$($exeHash.ToLowerInvariant())  Loadbar.exe",
                   "$archiveHash  $archiveName")
    $checksums | Set-Content -LiteralPath (Join-Path $temporary 'SHA256SUMS.txt') -Encoding utf8
    Complete-LoadbarPackage $temporary $stage $backup
    $temporary = $null
    Remove-PackageArtifacts $backup $artifactNames
    Write-Output "Local release files: $stage"
    $checksums
} finally {
    try {
        if ($temporary) { Remove-PackageArtifacts $temporary $artifactNames }
    } finally {
        $lock.Dispose()
        Pop-Location
    }
}
