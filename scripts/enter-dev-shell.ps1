$ErrorActionPreference = 'Stop'
$vswherePath = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$loadbarToolset = '14.52.37025'
$vsPath = & $vswherePath -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath |
    Where-Object { Test-Path -LiteralPath (Join-Path $_ "VC\Tools\MSVC\$loadbarToolset\bin\HostX64\x64\cl.exe") } |
    Select-Object -First 1
if (-not $vsPath) { throw "Visual Studio MSVC $loadbarToolset x64 tools were not found" }
$devCmdPath = Join-Path $vsPath 'Common7\Tools\VsDevCmd.bat'
if ($devCmdPath.Contains('"')) { throw 'Invalid developer command path' }
$devCommand = 'call "' + $devCmdPath + '" -no_logo -arch=x64 -host_arch=x64 -winsdk=10.0.28000.0 -vcvars_ver=' + $loadbarToolset + ' && set'
# VsDevCmd expands PATH inside cmd.exe, where a long inherited PATH can exceed the
# command line limit. Append the caller's search paths in PowerShell instead.
$callerPath = $env:Path
$llvmBin = Join-Path $env:ProgramFiles 'LLVM\bin'
try {
    $env:Path = "$env:SystemRoot\System32;$env:SystemRoot;$env:SystemRoot\System32\Wbem;" +
                "$env:SystemRoot\System32\WindowsPowerShell\v1.0;$llvmBin"
    $environmentLines = & $env:ComSpec /d /c $devCommand
} finally {
    $env:Path = $callerPath
}
if ($LASTEXITCODE -ne 0) { throw 'Developer environment initialization failed' }
foreach ($line in $environmentLines) {
    if ($line -match '^([^=]+)=(.*)$') {
        [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process')
    }
}
if ($env:WindowsSDKVersion -ne '10.0.28000.0\' -or $env:VCToolsVersion -ne $loadbarToolset) {
    throw 'The pinned SDK/toolset is not active'
}
$vsCMake = Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake'
$vsCMakeBin = Join-Path $vsCMake 'CMake\bin'
$vsNinja = Join-Path $vsCMake 'Ninja'
if (-not (Test-Path -LiteralPath (Join-Path $vsCMakeBin 'cmake.exe')) -or
    -not (Test-Path -LiteralPath (Join-Path $vsNinja 'ninja.exe'))) {
    throw 'Visual Studio bundled CMake and Ninja are required'
}
$env:Path = (@($vsCMakeBin, $vsNinja) + ($env:Path -split ';') + ($callerPath -split ';') |
    Where-Object { $_ } | Select-Object -Unique) -join ';'
