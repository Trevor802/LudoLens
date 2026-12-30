# Builds everything anew into dist\LudoLens-<version>\ and packs it. Usage: .\tools\release.ps1
# bin\ is not used: it has the user's own chats, logs, settings and data of mods.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
if (-not ((Get-Content "$root\src\common\version.h" -Raw) -match 'LUDOLENS_VERSION "([^"]+)"')) { throw 'No version in src\common\version.h' }
$name = "LudoLens-$($Matches[1])"
$dist = Join-Path $root 'dist'
$out = Join-Path $dist $name
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual C++ build tools not found' }
$cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'

if (Test-Path $out) { Remove-Item $out -Recurse -Force }
foreach ($arch in @{ n = 'x86'; p = 'Win32' }, @{ n = 'x64'; p = 'x64' }) {
    $dir = Join-Path $root "build\release-$($arch.n)"
    & $cmake -S $root -B $dir -A $arch.p "-DLUDOLENS_BIN=$out" -DLUDOLENS_TESTS=OFF
    if ($LASTEXITCODE) { throw "configure failed ($($arch.n))" }
    & $cmake --build $dir --config Release -- "-m" "-v:minimal"
    if ($LASTEXITCODE) { throw "build failed ($($arch.n))" }
}
Get-ChildItem $out -Recurse -Force -Filter .shipped | Remove-Item -Force  # only for building into a folder in use

# Only what belongs to it, so that nothing slips in unnoticed.
$expected = 'ai', 'docs', 'languages', 'mods', 'scripts', 'LudoLens.exe', 'ludolens-mcp.exe', 'ludolens-inject-x64.exe', 'ludolens-inject-x86.exe',
    'ludolens-agent-x64.dll', 'ludolens-agent-x86.dll', 'LICENSE', 'THIRD_PARTY_NOTICES.txt'
$found = Get-ChildItem $out -Force | ForEach-Object Name
$odd = Compare-Object $expected $found
if ($odd) { throw "Unexpected or missing: $(($odd | ForEach-Object { $_.SideIndicator + $_.InputObject }) -join ', ')" }
# Paths of this computer have the name of its user in them.
foreach ($file in Get-ChildItem $out -Recurse -File) {
    $bytes = [IO.File]::ReadAllBytes($file.FullName)
    foreach ($text in [Text.Encoding]::GetEncoding(28591).GetString($bytes), [Text.Encoding]::Unicode.GetString($bytes)) {
        if ($text.IndexOf($env:USERPROFILE, [StringComparison]::OrdinalIgnoreCase) -ge 0) { throw "$($file.Name) contains the path of your user folder" }
    }
}

$zip = "$out.zip"
if (Test-Path $zip) { Remove-Item $zip }
Compress-Archive -Path $out -DestinationPath $zip
$hash = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLower()
[IO.File]::WriteAllText("$zip.sha256", "$hash  $name.zip`n")
Write-Output "$zip`n$hash"
