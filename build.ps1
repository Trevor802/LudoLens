# Builds both architectures into bin\. Usage: .\build.ps1 [-Config Release|Debug]
# With -Test it builds the tests into build\test\ instead and runs them.
param([string]$Config = 'Release', [switch]$Test)
$ErrorActionPreference = 'Stop'
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual C++ build tools not found, see docs\development.md' }
# Not the one on the PATH: it can be too old for this Visual Studio.
$cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
foreach ($arch in @{ n = 'x86'; p = 'Win32' }, @{ n = 'x64'; p = 'x64' }) {
    $dir = Join-Path $PSScriptRoot "build\$(if ($Test) { 'test\' })$($arch.n)"
    $options = if ($Test) { '-DLUDOLENS_TESTS=ON', "-DLUDOLENS_BIN=$dir\bin" } else { @() }
    & $cmake -S $PSScriptRoot -B $dir -A $arch.p @options
    if ($LASTEXITCODE) { throw "configure failed ($($arch.n))" }
    & $cmake --build $dir --config $Config
    if ($LASTEXITCODE) { throw "build failed ($($arch.n))" }
    if ($Test) {
        & "$PSScriptRoot\tools\run_tests.ps1" "$dir\bin"
        if ($LASTEXITCODE) { throw "tests failed ($($arch.n))" }
    }
}
