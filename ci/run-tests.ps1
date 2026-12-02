# Runs the MyOBS automatic tests from the assembled runtime folder.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$bin = Join-Path $root 'runtime/bin/64bit'
Set-Location $bin
& (Join-Path $bin 'myobs-drift-test.exe')
$drift = $LASTEXITCODE
Write-Host "myobs-drift-test exit code: $drift"
& (Join-Path $bin 'myobs-control-test.exe')
$control = $LASTEXITCODE
Write-Host "myobs-control-test exit code: $control"
# Zoom: the bridge protocol with the mock bridge, the «Zoom» input, the return feed; at most 4 minutes
$zoom = Start-Process -FilePath (Join-Path $bin 'myobs-zoom-test.exe') -WorkingDirectory $bin -NoNewWindow -PassThru
$null = $zoom.Handle
if (-not $zoom.WaitForExit(240000)) { $zoom.Kill(); Write-Host 'myobs-zoom-test timed out'; $zoomCode = 1 } else { $zoomCode = $zoom.ExitCode }
Write-Host "myobs-zoom-test exit code: $zoomCode"
& (Join-Path $bin 'myobs-tests.exe')
$code = $LASTEXITCODE
Write-Host "myobs-tests exit code: $code"
# calls (VDO.Ninja) end to end through wss.vdo.ninja; at most 5 minutes (the browser guest gets a second try)
$call = Start-Process -FilePath (Join-Path $bin 'myobs-call-test.exe') -WorkingDirectory $bin -NoNewWindow -PassThru
$null = $call.Handle # keeps the exit code readable
if (-not $call.WaitForExit(300000)) { $call.Kill(); Write-Host 'myobs-call-test timed out'; $callCode = 1 } else { $callCode = $call.ExitCode }
Write-Host "myobs-call-test exit code: $callCode"
if ($drift) { exit $drift }
if ($control) { exit $control }
if ($zoomCode) { exit $zoomCode }
if ($callCode) { exit $callCode }
exit $code
