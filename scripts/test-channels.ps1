# Builds the program logic and the real page against a simulated engine and runs both test groups at the same time.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$version = ([xml](Get-Content -LiteralPath (Join-Path $root 'gui\SdiConverter.csproj') -Raw -Encoding UTF8)).Project.PropertyGroup.Version | Where-Object { $_ } | Select-Object -First 1
$output = Join-Path $env:LOCALAPPDATA 'sdi_converter2\channel-tests'
foreach ($project in 'FakeEngine', 'ChannelHarness') {
    & dotnet build (Join-Path $root "tests\$project\$project.csproj") -c Release -o $output "-p:Version=$version" -p:UseSharedCompilation=false -v q -nologo
    if ($LASTEXITCODE) { throw "$project build failed" }
}
# the simulated LANshare and update program: the same fixture under their names
$share = New-Item -ItemType Directory -Force (Join-Path $output 'lanshare\bin')
Copy-Item (Join-Path $output 'sdi_converter_engine.*') $share -Force
foreach ($name in 'fvb.exe', 'fvb-media.exe', 'fastvideo-update.exe') { Copy-Item (Join-Path $output 'sdi_converter_engine.exe') (Join-Path $share $name) -Force }
$runs = foreach ($mode in '--test', '--ui') {
    $file = Join-Path $output "result$mode.txt"
    $process = Start-Process (Join-Path $output 'ChannelHarness.exe') $mode -PassThru -NoNewWindow -RedirectStandardOutput $file -RedirectStandardError "$file.err"
    $null = $process.Handle # keeps the exit code readable
    [pscustomobject]@{ Mode = $mode; File = $file; Process = $process }
}
$failed = $false
foreach ($run in $runs) {
    if (!$run.Process.WaitForExit(120000)) { $run.Process.Kill(); $failed = $true }
    Write-Host "== $($run.Mode)"
    Get-Content $run.File, "$($run.File).err" -Encoding utf8
    if ($run.Process.ExitCode) { $failed = $true }
}
if ($failed) { throw 'Checks failed' }
Write-Host "Pictures of the window: $output\evidence"
