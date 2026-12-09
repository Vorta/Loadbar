# Private helpers shared by the staging script and its isolated regression.
function Assert-LoadbarReleaseImage([string]$Path) {
    $stream = [IO.File]::OpenRead($Path)
    try {
        $image = [Reflection.PortableExecutable.PEReader]::new(
            $stream, [Reflection.PortableExecutable.PEStreamOptions]::LeaveOpen)
        try {
            $headers = $image.PEHeaders
            $optional = $headers.PEHeader
            if ($headers.CoffHeader.Machine -ne 'Amd64' -or
                $optional.Magic -ne 'PE32Plus' -or $optional.Subsystem -ne 'WindowsGui') {
                throw 'Expected an x64 Windows GUI executable'
            }
            $mitigations = [Reflection.PortableExecutable.DllCharacteristics]'HighEntropyVirtualAddressSpace, DynamicBase, NxCompatible, ControlFlowGuard'
            if (($optional.DllCharacteristics -band $mitigations) -ne $mitigations) {
                throw 'The executable is missing required PE mitigations'
            }
            if ($optional.DelayImportTableDirectory.RelativeVirtualAddress -ne 0 -or
                $optional.DelayImportTableDirectory.Size -ne 0 -or $image.HasMetadata) {
                throw 'Unexpected delay imports or managed runtime metadata'
            }
        } finally { $image.Dispose() }
    } finally { $stream.Dispose() }

    $dependencies = dumpbin /nologo /dependents $Path
    if ($LASTEXITCODE -ne 0) { throw 'Release dependency inspection failed' }
    $imports = @($dependencies | ForEach-Object {
        # Section summaries end in names such as .rdata, not dependency filenames.
        if ($_ -match '^\s{4}(\S.*\.[A-Za-z0-9]+)\s*$') { $Matches[1] }
    })
    if ('kernel32.dll' -notin $imports) { throw 'Expected Windows import information' }
    $windowsDlls = @(
        'advapi32.dll', 'comctl32.dll', 'd2d1.dll', 'dwrite.dll', 'dxcore.dll', 'dxgi.dll',
        'gdi32.dll', 'iphlpapi.dll', 'kernel32.dll', 'ole32.dll', 'pdh.dll', 'setupapi.dll',
        'shcore.dll', 'shell32.dll', 'user32.dll', 'wtsapi32.dll',
        'api-ms-win-shcore-scaling-l1-1-1.dll', 'api-ms-win-core-winrt-l1-1-0.dll',
        'api-ms-win-core-winrt-string-l1-1-0.dll', 'api-ms-win-core-synch-l1-2-0.dll'
    )
    $unexpected = @($imports | Where-Object { $_ -notin $windowsDlls })
    if ($unexpected.Count -ne 0) { throw "Unexpected release DLL imports: $($unexpected -join ', ')" }
}

# The caller holds the package lock and has verified the temporary package.
# Same-parent renames prevent exposing a loose executable from one build with another build's ZIP.
function Complete-LoadbarPackage([string]$Temporary, [string]$Destination, [string]$Backup) {
    $parent = [IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($Destination))
    if ([IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($Temporary)) -ne $parent -or
        [IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($Backup)) -ne $parent) {
        throw 'Package staging, destination and backup must be siblings'
    }
    $hadPrevious = [IO.Directory]::Exists($Destination)
    if ($hadPrevious -and
        ([IO.File]::GetAttributes($Destination) -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Package destination '$Destination' is a linked directory"
    }
    if ($hadPrevious) { [IO.Directory]::Move($Destination, $Backup) }
    try {
        [IO.Directory]::Move($Temporary, $Destination)
    } catch {
        $promotionFailure = $_
        if ($hadPrevious) {
            try {
                [IO.Directory]::Move($Backup, $Destination)
            } catch {
                throw "Package promotion failed. Restore the previous candidate from '$Backup'. $promotionFailure"
            }
        }
        throw $promotionFailure
    }
}
