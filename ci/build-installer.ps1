# Builds the Windows installer MyOBS-Setup.exe (Inno Setup) from runtime/ and packs it into
# MyOBS-Setup.zip (browsers and chat apps do not let a bare .exe be downloaded).
# Version: project(myobs VERSION x.y.z) in CMakeLists.txt.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$runtime = Join-Path $root 'runtime'
$out = Join-Path $root 'installer'
if (-not (Test-Path (Join-Path $runtime 'bin/64bit/myobs.exe'))) { throw 'runtime/ is not assembled' }
New-Item -ItemType Directory -Force -Path $out | Out-Null

$cmake = Get-Content (Join-Path $root 'CMakeLists.txt') -Raw
if ($cmake -notmatch 'project\(myobs VERSION ([0-9.]+)') { throw 'version not found in CMakeLists.txt' }
$version = $Matches[1]
Write-Host "MyOBS version $version"

# Inno Setup: the one on the runner image, else from Chocolatey
$iscc = @("${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) {
    choco install innosetup -y --no-progress | Out-Host
    $iscc = @("${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
}
if (-not $iscc) { throw 'Inno Setup (ISCC.exe) not found' }
Write-Host "Inno Setup: $iscc"

# Visual C++ runtime: the redistributable of the Visual Studio that built MyOBS (same or newer
# than the compiler needs), else the latest from Microsoft
$redist = $null
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (Test-Path $vswhere) {
    $redist = & $vswhere -latest -products * -find 'VC\Redist\MSVC\*\vc_redist.x64.exe' | Sort-Object | Select-Object -Last 1
}
if (-not $redist -or -not (Test-Path $redist)) {
    $redist = Join-Path $out 'vc_redist.x64.exe'
    Invoke-WebRequest -Uri 'https://aka.ms/vc14/vc_redist.x64.exe' -OutFile $redist
}
$v = (Get-Item $redist).VersionInfo
Write-Host "VC++ runtime: $redist ($($v.FileMajorPart).$($v.FileMinorPart).$($v.FileBuildPart))"

& $iscc /Q "/DMyAppVersion=$version" "/DSourceDir=$runtime" "/DOutDir=$out" "/DRedist=$redist" `
    "/DVCMajor=$($v.FileMajorPart)" "/DVCMinor=$($v.FileMinorPart)" "/DVCBld=$($v.FileBuildPart)" (Join-Path $PSScriptRoot 'installer.iss')
if ($LASTEXITCODE) { throw "ISCC failed ($LASTEXITCODE)" }
$setup = Join-Path $out 'MyOBS-Setup.exe'
if (-not (Test-Path $setup)) { throw 'MyOBS-Setup.exe not built' }
$zip = Join-Path $root 'MyOBS-Setup.zip'
Compress-Archive -Path $setup -DestinationPath $zip -Force
Get-Item $setup, $zip | Format-Table Name, Length
