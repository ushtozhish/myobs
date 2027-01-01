# Prints the newest release tag v2.x of the freedesktop webrtc-audio-processing library (the echo canceller).
$ErrorActionPreference = 'Stop'
$tags = git ls-remote --tags --refs https://gitlab.freedesktop.org/pulseaudio/webrtc-audio-processing.git
if ($LASTEXITCODE) { throw 'webrtc-audio-processing: tag list failed' }
$best = $tags | ForEach-Object { ($_ -split 'refs/tags/')[1] } | Where-Object { $_ -match '^v2\.\d+(\.\d+)?$' } |
    Sort-Object { [version]($_.Substring(1) + $(if ($_.Split('.').Count -eq 2) { '.0' } else { '' })) } | Select-Object -Last 1
if (-not $best) { throw 'webrtc-audio-processing: no v2.x tag' }
Write-Output $best
