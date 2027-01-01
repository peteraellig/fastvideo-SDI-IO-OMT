$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
& (Join-Path $PSScriptRoot 'stage-lanshare.ps1')
& dotnet publish (Join-Path $root 'gui\SdiConverter.csproj') -c Release --self-contained false -p:UseSharedCompilation=false -o (Join-Path $root 'app')
if ($LASTEXITCODE) { throw 'Build failed' }
Write-Host "Ready: $root\app\fastvideo-io-sdi-omt.exe"
