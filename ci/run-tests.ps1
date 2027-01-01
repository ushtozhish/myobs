# Runs the MyOBS automatic tests from the assembled runtime folder.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$bin = Join-Path $root 'runtime/bin/64bit'
Set-Location $bin
# a crash of any test program leaves a full dump (also for fail-fast exits that no handler inside sees);
# Show-Crash prints its analysis and every thread's stack (cdb of the Windows SDK) into the log
$dumps = Join-Path $root 'crash-dumps'
New-Item -ItemType Directory -Force -Path $dumps | Out-Null
$wer = 'HKLM:\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps'
New-Item -Path $wer -Force | Out-Null
New-ItemProperty -Path $wer -Name DumpFolder -Value $dumps -PropertyType ExpandString -Force | Out-Null
New-ItemProperty -Path $wer -Name DumpType -Value 2 -PropertyType DWord -Force | Out-Null
New-ItemProperty -Path $wer -Name DumpCount -Value 20 -PropertyType DWord -Force | Out-Null
$cdb = @("${env:ProgramFiles(x86)}\Windows Kits\10\Debuggers\x64\cdb.exe", "$env:ProgramFiles\Windows Kits\10\Debuggers\x64\cdb.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
function Show-Crash {
    Get-ChildItem $dumps -Filter *.dmp -ErrorAction SilentlyContinue | Where-Object { -not $_.Name.EndsWith('.seen.dmp') } | ForEach-Object {
        Write-Host "==== crash dump $($_.Name)"
        if ($cdb) {
            & $cdb -z $_.FullName -y "$bin;srv*" -lines -c '.ecxr; kn 40; !analyze -v; ~*kn 25; q' 2>&1 | Select-Object -Last 400 | ForEach-Object { Write-Host $_ }
        } else { Write-Host 'no cdb on this machine' }
        Rename-Item $_.FullName ($_.BaseName + '.seen.dmp')
    }
}
& (Join-Path $bin 'myobs-drift-test.exe')
$drift = $LASTEXITCODE
Write-Host "myobs-drift-test exit code: $drift"
& (Join-Path $bin 'myobs-control-test.exe')
$control = $LASTEXITCODE
Write-Host "myobs-control-test exit code: $control"
# echo cancellation (WebRTC AEC3): far end down >= 15 dB after convergence, the near-end tone within 3 dB
& (Join-Path $bin 'myobs-aec-test.exe')
$aecCode = $LASTEXITCODE
Write-Host "myobs-aec-test exit code: $aecCode"
# MyOBS Encoder: the working codec from a VFR interlaced source, in..out exact, PCM / AAC, loudness, queue, cancel
$enc = Start-Process -FilePath (Join-Path $bin 'myobs-encoder-test.exe') -WorkingDirectory $bin -NoNewWindow -PassThru
$null = $enc.Handle
if (-not $enc.WaitForExit(600000)) { $enc.Kill(); Write-Host 'myobs-encoder-test timed out'; $encCode = 1 } else { $encCode = $enc.ExitCode }
Write-Host "myobs-encoder-test exit code: $encCode"
# the virtual camera: frames, shared memory, registration (administrator), DirectShow and Media Foundation reading it
$vc = Start-Process -FilePath (Join-Path $bin 'myobs-vcam-test.exe') -WorkingDirectory $bin -NoNewWindow -PassThru
$null = $vc.Handle
if (-not $vc.WaitForExit(300000)) { $vc.Kill(); Write-Host 'myobs-vcam-test timed out'; $vcam = 1 } else { $vcam = $vc.ExitCode }
Write-Host "myobs-vcam-test exit code: $vcam"
# Zoom: the bridge protocol with the mock bridge, the «Zoom» input, the return feed; at most 4 minutes
$zoom = Start-Process -FilePath (Join-Path $bin 'myobs-zoom-test.exe') -WorkingDirectory $bin -NoNewWindow -PassThru
$null = $zoom.Handle
if (-not $zoom.WaitForExit(240000)) { $zoom.Kill(); Write-Host 'myobs-zoom-test timed out'; $zoomCode = 1 } else { $zoomCode = $zoom.ExitCode }
Write-Host "myobs-zoom-test exit code: $zoomCode"
# a test that hangs: every thread's stack into the log, then the process is ended (exit code 1)
function Wait-Test($p, $ms, $name) {
    $null = $p.Handle
    if ($p.WaitForExit($ms)) { return $p.ExitCode }
    Write-Host "$name timed out after $($ms / 60000) min: the stacks of its threads"
    if ($cdb) { & $cdb -p $p.Id -y "$bin;srv*" -lines -c '~*kn 30; qd' 2>&1 | Select-Object -Last 800 | ForEach-Object { Write-Host $_ } }
    $p.Kill()
    return 1
}
$t = Start-Process -FilePath (Join-Path $bin 'myobs-tests.exe') -WorkingDirectory $bin -NoNewWindow -PassThru
$code = Wait-Test $t 1200000 'myobs-tests'
Write-Host "myobs-tests exit code: $code"
Show-Crash
# calls (VDO.Ninja) end to end through wss.vdo.ninja; at most 5 minutes (the browser guest gets a second try)
$call = Start-Process -FilePath (Join-Path $bin 'myobs-call-test.exe') -WorkingDirectory $bin -NoNewWindow -PassThru
$null = $call.Handle # keeps the exit code readable
if (-not $call.WaitForExit(300000)) { $call.Kill(); Write-Host 'myobs-call-test timed out'; $callCode = 1 } else { $callCode = $call.ExitCode }
Write-Host "myobs-call-test exit code: $callCode"
Show-Crash
# diagnosis: the engine tests once more under full page heap (every allocation ends on a guard page: a write past
# its end or into a freed block faults at the guilty instruction, not later); at most 25 minutes, does not decide.
# Only when the normal run crashed (an exit code other than 0 = passed, 1 = failures) or when asked for.
if ($env:MYOBS_PAGEHEAP -eq '1' -or ($code -ne 0 -and $code -ne 1)) {
    Copy-Item (Join-Path $bin 'myobs-tests.exe') (Join-Path $bin 'myobs-tests-ph.exe') -Force
    $ifeo = 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Image File Execution Options\myobs-tests-ph.exe'
    New-Item -Path $ifeo -Force | Out-Null
    New-ItemProperty -Path $ifeo -Name GlobalFlag -Value 0x02000000 -PropertyType DWord -Force | Out-Null
    New-ItemProperty -Path $ifeo -Name PageHeapFlags -Value 3 -PropertyType DWord -Force | Out-Null
    Write-Host '==== myobs-tests under full page heap'
    $ph = Start-Process -FilePath (Join-Path $bin 'myobs-tests-ph.exe') -WorkingDirectory $bin -NoNewWindow -PassThru
    $phCode = Wait-Test $ph 1500000 'myobs-tests under page heap'
    Write-Host "page heap run exit code: $phCode"
    Show-Crash
    Remove-Item $ifeo -Force -ErrorAction SilentlyContinue
    Remove-Item (Join-Path $bin 'myobs-tests-ph.exe') -Force -ErrorAction SilentlyContinue
}
if ($drift) { exit $drift }
if ($control) { exit $control }
if ($aecCode) { exit $aecCode }
if ($encCode) { exit $encCode }
if ($vcam) { exit $vcam }
if ($zoomCode) { exit $zoomCode }
if ($callCode) { exit $callCode }
exit $code
