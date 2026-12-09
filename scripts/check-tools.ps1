param([ValidateSet('Format', 'Tidy')][string]$Action, [string]$BuildDirectory)
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path $PSScriptRoot -Parent
$toolName = if ($Action -eq 'Format') { 'clang-format' } else { 'clang-tidy' }
$toolVersion = & $toolName --version
if (($toolVersion -join "`n") -notmatch '\b23\.1\.7\b') { throw "$toolName must be version 23.1.7" }
$files = Get-ChildItem (Join-Path $projectRoot 'src'),(Join-Path $projectRoot 'tests') -Recurse -File |
    Where-Object { $_.Extension -in '.cpp', '.hpp' } | Sort-Object FullName
if (!$files) { throw 'No Loadbar sources were found' }
if ($Action -eq 'Format') {
    # Read a literal path list to keep one formatter invocation below the Windows command-line limit.
    $list = New-TemporaryFile
    try {
        $files.FullName | Set-Content -LiteralPath $list.FullName -Encoding utf8
        & clang-format --dry-run --Werror "--files=$($list.FullName)"
        if ($LASTEXITCODE -ne 0) { throw 'clang-format found formatting problems' }
    } finally {
        Remove-Item -LiteralPath $list.FullName
    }
    return
}
$tidyDirectory = Join-Path $BuildDirectory 'tidy-commands'
New-Item -ItemType Directory -Path $tidyDirectory -Force | Out-Null
$commands = Get-Content -LiteralPath (Join-Path $BuildDirectory 'compile_commands.json') -Raw | ConvertFrom-Json
foreach ($entry in $commands) {
    # Clang always uses its conforming preprocessor; only MSVC accepts this driver switch.
    # Forward the same language mode through clang-cl's frontend option.
    $entry.command = $entry.command -replace '(?<=\s)/Zc:preprocessor(?=\s|$)', ''
    $entry.command = $entry.command -replace '(?<=\s)[/-]std:c\+\+23(?=\s|$)', '/clang:-std=c++23'
}
$commands | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $tidyDirectory 'compile_commands.json') -Encoding utf8
$failedFiles = @()
foreach ($file in $files | Where-Object Extension -eq '.cpp') {
    & clang-tidy -p $tidyDirectory $file.FullName
    if ($LASTEXITCODE -ne 0) { $failedFiles += $file.FullName }
}
if ($failedFiles.Count) { throw "$toolName failed for $($failedFiles.Count) file(s): $($failedFiles -join ', ')" }
