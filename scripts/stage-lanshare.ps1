# Puts LANshare and the update program where gui\SdiConverter.csproj takes them from (%LOCALAPPDATA%\sdi_converter2\lanshare and \update).
# Both are projects of their own under components: OMT-Lanshare (Build.ps1 has run) and fastvideo_updater (built here).
# Without them the program is built as well; LANshare then says that it is not part of the installation, and there are no update notes.
$ErrorActionPreference = 'Stop'
$projects = Join-Path (Split-Path $PSScriptRoot -Parent) 'components'
$base = Join-Path $env:LOCALAPPDATA 'sdi_converter2'
foreach ($name in 'lanshare', 'update') {
    $folder = Join-Path $base $name
    if (Test-Path -LiteralPath $folder) { Remove-Item -LiteralPath $folder -Recurse -Force }
}
$lanshare = Join-Path $projects 'OMT-Lanshare'
if (Test-Path -LiteralPath "$lanshare\bin\fvb.exe") {
    # A forgotten build would ship an older LANshare than its source says.
    $version = ([IO.File]::ReadAllText("$lanshare\VERSION")).Trim()
    $built = & "$lanshare\bin\fvb-media.exe" --version
    if ($built -ne $version) { throw "LANshare is $version, but its bin folder has $built. Run $lanshare\Build.ps1." }
    $newest = Get-ChildItem "$lanshare\server" -Recurse -File -Include *.go, *.html, *.js, *.css | Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if ($newest.LastWriteTime -gt (Get-Item "$lanshare\bin\fvb.exe").LastWriteTime) { throw "$($newest.Name) is newer than fvb.exe. Run $lanshare\Build.ps1." }
    & "$lanshare\installer\Stage.ps1" -Stage (Join-Path $base 'lanshare')
    Write-Host "LANshare $version"
} else { Write-Warning "LANshare not found in $lanshare" }
$updater = Join-Path $projects 'fastvideo_updater'
if ((Test-Path -LiteralPath "$updater\Build.ps1") -and (Get-Command go.exe -ErrorAction SilentlyContinue)) {
    & "$updater\Build.ps1" -SkipTests
    $folder = New-Item -ItemType Directory -Force (Join-Path $base 'update')
    Copy-Item -LiteralPath "$updater\bin\fastvideo-update.exe" $folder.FullName
} else { Write-Warning "fastvideo_updater not found in $updater" }
