# Verify package promotion in an isolated output directory without building or launching Loadbar.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'release-artifact.ps1')
$root = Join-Path (Split-Path -Parent $PSScriptRoot) "out/build/package-check-$([Guid]::NewGuid().ToString('N'))"
$destination = Join-Path $root 'candidate'
$temporary = Join-Path $root 'temporary'
$backup = Join-Path $root 'previous'
[void][IO.Directory]::CreateDirectory($destination)
$names = @('Loadbar.exe', 'Loadbar-windows-x64.zip', 'SHA256SUMS.txt')

function Write-Fixture([string]$Directory, [string]$Value) {
    foreach ($name in $names) {
        [IO.File]::WriteAllText((Join-Path $Directory $name), "$Value $name")
    }
}

function Assert-Fixture([string]$Directory, [string]$Value) {
    foreach ($name in $names) {
        if ([IO.File]::ReadAllText((Join-Path $Directory $name)) -cne "$Value $name") {
            throw "Mixed package content in '$Directory'"
        }
    }
}

Write-Fixture $destination 'previous'
try {
    # A missing replacement makes the second rename fail after the first succeeded.
    Complete-LoadbarPackage $temporary $destination $backup
    throw 'Promotion unexpectedly accepted a missing source'
} catch [Management.Automation.MethodInvocationException] {
    if ($_.Exception.InnerException -isnot [IO.IOException]) { throw }
    Assert-Fixture $destination 'previous'
    if ([IO.Directory]::Exists($backup)) { throw 'Rollback left the previous package displaced' }
}
[void][IO.Directory]::CreateDirectory($temporary)
Write-Fixture $temporary 'new'
Complete-LoadbarPackage $temporary $destination $backup
Assert-Fixture $destination 'new'
Assert-Fixture $backup 'previous'
if ([IO.Directory]::Exists($temporary)) { throw 'Temporary package directory still exists after promotion' }

Write-Fixture ([IO.Directory]::CreateDirectory($temporary).FullName) 'unpromoted'
try {
    # A previous backup can still exist if cleanup was interrupted.
    Complete-LoadbarPackage $temporary $destination $backup
    throw 'Promotion unexpectedly overwrote an existing backup'
} catch [Management.Automation.MethodInvocationException] {
    if ($_.Exception.InnerException -isnot [IO.IOException]) { throw }
    Assert-Fixture $destination 'new'
    Assert-Fixture $backup 'previous'
    Assert-Fixture $temporary 'unpromoted'
}
Write-Output "PASS: failed promotion restored the previous package. Successful promotion moved all three artifacts. Existing backup was preserved. Evidence: $root"
