# Puts the libraries that LudoLens is built with into third_party\. Folders that are already there are left alone.
# Usage: .\tools\get_dependencies.ps1
# Everything is fixed to one version by its commit or SHA-256, so that a changed download is refused.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
$root = Join-Path (Split-Path $PSScriptRoot) 'third_party'
$temp = Join-Path $root '.download'
if (Test-Path $temp) { Remove-Item $temp -Recurse -Force }
New-Item -ItemType Directory -Force $temp | Out-Null

# Moved to its place only when it is complete.
function Install-Folder([string]$from, [string]$name) {
    $to = Join-Path $root $name
    New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null
    Move-Item $from $to
    Write-Output "third_party\$name"
}

function Get-Commit([string]$name, [string]$url, [string]$commit) {
    if (Test-Path (Join-Path $root $name)) { return }
    $dir = Join-Path $temp $name
    git init -q $dir
    git -C $dir fetch -q --depth 1 $url $commit
    if ($LASTEXITCODE) { throw "Cannot download $name" }
    git -C $dir -c advice.detachedHead=false checkout -q FETCH_HEAD
    if ($LASTEXITCODE -or (git -C $dir rev-parse HEAD) -ne $commit) { throw "$name is not the expected commit" }
    Remove-Item (Join-Path $dir '.git') -Recurse -Force
    Install-Folder $dir $name
}

function Get-Archive([string]$name, [string]$url, [string]$sha256, [string]$inside) {
    if (Test-Path (Join-Path $root $name)) { return }
    $file = Join-Path $temp (Split-Path $url -Leaf)
    Invoke-WebRequest $url -OutFile $file -UseBasicParsing
    if ((Get-FileHash $file -Algorithm SHA256).Hash -ne $sha256) { throw "$url has changed: its SHA-256 is not the expected one" }
    $dir = Join-Path $temp ($name -replace '/', '-')
    New-Item -ItemType Directory $dir | Out-Null
    & "$env:SystemRoot\System32\tar.exe" -xf $file -C $dir
    if ($LASTEXITCODE) { throw "Cannot unpack $file" }
    Install-Folder (Join-Path $dir $inside) $name
}

$gum = 'https://github.com/frida/frida/releases/download/17.32.1/frida-gum-devkit-17.32.1-windows'
Get-Commit 'imgui' 'https://github.com/ocornut/imgui' '1ddd7ee13d12cf2663ca175141e38398fab39711'  # v1.93.1
Get-Commit 'ufbx' 'https://github.com/ufbx/ufbx' '29903ab594e6c569e41ec1bf683aff23a5356116'  # v0.25.0
Get-Archive 'lua' 'https://www.lua.org/ftp/lua-5.3.6.tar.gz' 'fc5fd69bb8736323f026672b1b7235da613d7177e72558893a0bdcd320466d60' 'lua-5.3.6'
Get-Archive 'gum/x86' "$gum-x86.tar.xz" 'fcb959d8859fe0fe7d81fa656a4372bd785885e9ef80cc9cec6a599603c0cd1d' '.'
Get-Archive 'gum/x64' "$gum-x86_64.tar.xz" 'afb5c115bf9fc64aba08f1beaf0046303829ca9a366acd05caa8cd421996496c' '.'
Remove-Item $temp -Recurse -Force
