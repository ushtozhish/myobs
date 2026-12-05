# Installer check: silent install of MyOBS-Setup.exe (from MyOBS-Setup.zip) into a folder of its own,
# the installed program starts with the demo inputs and ends by itself (--smoke-test) and writes its
# log, then a silent uninstall removes it again. Any step that does not happen fails the build.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$zip = Join-Path $root 'MyOBS-Setup.zip'
if (-not (Test-Path $zip)) { throw 'MyOBS-Setup.zip is missing (the installer was not built)' }
$tmp = Join-Path ([System.IO.Path]::GetTempPath()) 'myobs-smoke'
if (Test-Path $tmp) { Remove-Item $tmp -Recurse -Force }
New-Item -ItemType Directory -Force -Path $tmp | Out-Null
Expand-Archive $zip -DestinationPath $tmp
$setup = Join-Path $tmp 'MyOBS-Setup.exe'
if (-not (Test-Path $setup)) { throw 'MyOBS-Setup.exe is not in the zip' }
$dir = Join-Path $tmp 'Program Files\MyOBS'

Write-Host '--- silent install'
$p = Start-Process -FilePath $setup -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/DIR=`"$dir`"", "/LOG=`"$tmp\setup.log`"" -PassThru
$null = $p.Handle
if (-not $p.WaitForExit(300000)) { $p.Kill(); throw 'setup did not finish in 5 minutes' }
if ($p.ExitCode) { Get-Content "$tmp\setup.log" -Tail 40; throw "setup exit code $($p.ExitCode)" }
$exe = Join-Path $dir 'bin\64bit\myobs.exe'
foreach ($f in @($exe, (Join-Path $dir 'bin\64bit\obs.dll'), (Join-Path $dir 'bin\64bit\platforms\qwindows.dll'), (Join-Path $dir 'data\libobs'), (Join-Path $dir 'obs-plugins\64bit'))) {
    if (-not (Test-Path $f)) { throw "not installed: $f" }
}
$encoderExe = Join-Path $dir 'bin\64bit\myobs-encoder.exe'
if (-not (Test-Path $encoderExe)) { throw "not installed: $encoderExe" }
$encoderLink = Join-Path $env:ProgramData 'Microsoft\Windows\Start Menu\Programs\MyOBS\MyOBS Encoder.lnk'
if (-not (Test-Path $encoderLink)) { throw "no Start menu shortcut: $encoderLink" }
foreach ($t in 'myobs-tests.exe', 'myobs-drift-test.exe', 'myobs-control-test.exe', 'myobs-call-test.exe', 'myobs-encoder-test.exe') {
    if (Test-Path (Join-Path $dir "bin\64bit\$t")) { throw "test program installed: $t" }
}
$ver = (Get-Item $exe).VersionInfo.ProductVersion
# the virtual camera was registered by the installer (administrator): listed by Windows, its record in HKLM
$vcamKey = 'HKLM:\SOFTWARE\MyOBS\VirtualCamera'
foreach ($f in @((Join-Path $dir 'bin\64bit\myobs-vcam64.dll'), (Join-Path $dir 'bin\32bit\myobs-vcam32.dll'), (Join-Path $dir 'bin\64bit\myobs-vcam-setup.exe'))) {
    if (-not (Test-Path $f)) { throw "not installed: $f" }
}
& (Join-Path $dir 'bin\64bit\myobs-vcam-setup.exe') status | ForEach-Object { Write-Host "  $_" }
$vcamStatus = $LASTEXITCODE
$kind = (Get-ItemProperty -Path $vcamKey -ErrorAction SilentlyContinue).Kind
Write-Host "virtual camera: registered as '$kind', status exit code $vcamStatus"
if (-not $kind) { throw 'the installer did not register the virtual camera' }
if ($vcamStatus -ne 0) { throw 'Windows does not list «MyOBS Camera» after the install' }
Write-Host "installed: $exe $ver"

Write-Host '--- start of the installed program'
$logDir = Join-Path $env:LOCALAPPDATA 'MyOBS\logs'
$before = @(Get-ChildItem $logDir -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName })
$p = Start-Process -FilePath $exe -ArgumentList '--smoke-test', "`"$tmp\demo`"" -WorkingDirectory (Split-Path $exe) -PassThru
$null = $p.Handle
if (-not $p.WaitForExit(120000)) { $p.Kill(); throw 'the installed MyOBS did not end by itself in 2 minutes' }
$code = $p.ExitCode
$log = Get-ChildItem $logDir -ErrorAction SilentlyContinue | Where-Object { $before -notcontains $_.FullName } | Sort-Object LastWriteTime | Select-Object -Last 1
if (-not $log) { throw 'the installed MyOBS wrote no log' }
Write-Host "log: $($log.FullName)"
Get-Content $log.FullName | Select-Object -Last 25
if (-not (Select-String -Path $log.FullName -Pattern 'smoke test: ok' -Quiet)) { throw 'the installed MyOBS did not reach its window' }
if ($code) { throw "the installed MyOBS ended with code $code" }

Write-Host '--- start of the installed MyOBS Encoder'
$p = Start-Process -FilePath $encoderExe -ArgumentList '--smoke-test' -WorkingDirectory (Split-Path $encoderExe) -PassThru
$null = $p.Handle
if (-not $p.WaitForExit(60000)) { $p.Kill(); throw 'the installed MyOBS Encoder did not end by itself in 1 minute' }
$encLog = Join-Path $logDir 'encoder-smoke.txt'
if (-not (Select-String -Path $encLog -Pattern 'encoder smoke test: ok' -Quiet -ErrorAction SilentlyContinue)) { throw 'the installed MyOBS Encoder did not reach its window' }
Get-Content $encLog
if ($p.ExitCode) { throw "the installed MyOBS Encoder ended with code $($p.ExitCode)" }

Write-Host '--- silent uninstall'
$unins = Get-ChildItem $dir -Filter 'unins*.exe' | Select-Object -First 1
if (-not $unins) { throw 'no uninstaller' }
$p = Start-Process -FilePath $unins.FullName -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART' -PassThru
$null = $p.Handle
$null = $p.WaitForExit(120000)
# the uninstaller runs on from a copy of itself: wait until the program is gone
for ($i = 0; $i -lt 60 -and (Test-Path $exe); $i++) { Start-Sleep -Seconds 1 }
if (Test-Path $exe) { throw 'the uninstaller did not remove myobs.exe' }
$key = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{6F3C2A51-9B0E-4C1D-8E57-2B7A4D9C1F38}_is1'
for ($i = 0; $i -lt 20 -and (Test-Path $key); $i++) { Start-Sleep -Seconds 1 }
if (Test-Path $key) { throw 'the uninstall entry is still there' }
if (Test-Path $vcamKey) { throw 'the uninstaller did not remove the virtual camera' }
if (Test-Path 'Registry::HKEY_LOCAL_MACHINE\SOFTWARE\Classes\CLSID\{3eb7e485-a00c-4660-a4fa-0037039bd8e9}\InprocServer32') { throw 'the camera filter is still registered after the uninstall' }
Write-Host 'installer check passed: install (virtual camera registered), start, uninstall (camera removed)'
