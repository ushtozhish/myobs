# Echo cancellation (core/aec.cpp): WebRTC AudioProcessing (AEC3) from the freedesktop
# «webrtc-audio-processing» library - its newest v2.x release tag, built here with meson (abseil as its
# meson subproject), static, MSVC /MD. Writes engine-build/webrtc-apm/myobs-apm.cmake (include dirs,
# defines, every static library) that core/CMakeLists.txt includes through MYOBS_WEBRTC_APM_CMAKE.
# Usage: build-webrtc-apm.ps1 [-Tag v2.x] ; prints the tag it built. Re-runs are skipped by a marker.
param([string]$Tag = '')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$repo = 'https://gitlab.freedesktop.org/pulseaudio/webrtc-audio-processing.git'
if (-not $Tag) { $Tag = & (Join-Path $PSScriptRoot 'webrtc-apm-tag.ps1') }
$dir = Join-Path $root 'engine-build/webrtc-apm'
$marker = Join-Path $dir ".myobs-built-$Tag"
$cmakeFile = Join-Path $dir 'myobs-apm.cmake'
if ((Test-Path $marker) -and (Test-Path $cmakeFile)) {
    Write-Host "webrtc-audio-processing ${Tag}: from cache"
    return
}
if (Test-Path $dir) { Remove-Item $dir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $dir | Out-Null
$src = Join-Path $dir 'src'
$bld = Join-Path $dir 'build'
$inst = Join-Path $dir 'install'
git -c core.autocrlf=false -c advice.detachedHead=false clone -q --depth 1 --branch $Tag $repo $src
if ($LASTEXITCODE) { throw "webrtc-audio-processing clone ($Tag) failed" }
python -m pip install --quiet --upgrade meson ninja
if ($LASTEXITCODE) { throw 'meson / ninja install failed' }
Write-Host "meson $(python -m mesonbuild.mesonmain --version)"
# static library; abseil comes from the project's own wrap (subprojects/abseil-cpp.wrap) as a static subproject
python -m mesonbuild.mesonmain setup $bld $src --vsenv --buildtype=release -Db_vscrt=md --default-library=static -Dcpp_std=c++20 `
    --prefix=$inst --wrap-mode=forcefallback
if ($LASTEXITCODE) {
    Get-ChildItem $bld -Recurse -Filter meson-log.txt | ForEach-Object { Get-Content $_.FullName -Tail 80 | ForEach-Object { Write-Host $_ } }
    throw 'webrtc-audio-processing meson setup failed'
}
python -m mesonbuild.mesonmain compile -C $bld
if ($LASTEXITCODE) { throw 'webrtc-audio-processing build failed' }
python -m mesonbuild.mesonmain install -C $bld --quiet
if ($LASTEXITCODE) { throw 'webrtc-audio-processing install failed' }
# the cache keeps only what linking needs: no object files
Get-ChildItem $bld -Recurse -Include '*.obj', '*.pdb' -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue

# include dirs and defines: from the installed pkg-config file (its Cflags), plus abseil's source root
$pc = Get-ChildItem $inst -Recurse -Filter 'webrtc-audio-processing-2.pc' | Select-Object -First 1
if (-not $pc) { throw 'webrtc-audio-processing-2.pc not installed' }
Write-Host "---- $($pc.FullName)"
Get-Content $pc.FullName | ForEach-Object { Write-Host $_ }
$vars = @{ 'pcfiledir' = $pc.DirectoryName.Replace('\', '/') }
$incs = New-Object System.Collections.Generic.List[string]
$defs = New-Object System.Collections.Generic.List[string]
$sysLibs = New-Object System.Collections.Generic.List[string]
foreach ($line in Get-Content $pc.FullName) {
    if ($line -match '^([A-Za-z_][A-Za-z0-9_]*)=(.*)$') {
        $v = $Matches[2]
        foreach ($k in $vars.Keys) { $v = $v.Replace('${' + $k + '}', $vars[$k]) }
        $vars[$Matches[1]] = $v
        continue
    }
    if ($line -match '^Libs:\s*(.*)$') {
        foreach ($tok in ($Matches[1] -split '\s+')) {
            if ($tok.StartsWith('-l') -and $tok -notlike '*webrtc*') { $sysLibs.Add($tok.Substring(2)) }
        }
        continue
    }
    if ($line -match '^Cflags:\s*(.*)$') {
        $c = $Matches[1]
        foreach ($k in $vars.Keys) { $c = $c.Replace('${' + $k + '}', $vars[$k]) }
        foreach ($tok in ($c -split '\s+')) {
            if ($tok.StartsWith('-I')) { $incs.Add($tok.Substring(2).Replace('\', '/')) }
            elseif ($tok.StartsWith('-D')) { $defs.Add($tok.Substring(2)) }
        }
    }
}
$absl = Get-ChildItem (Join-Path $src 'subprojects') -Directory -Filter 'abseil-cpp*' | Select-Object -First 1
if ($absl) { $incs.Add($absl.FullName.Replace('\', '/')) }
# the library's own sources after its installed headers: AEC3's class itself (the echo canceller's strength)
$incs.Add((Join-Path $src 'webrtc').Replace('\', '/'))
# every static library of the build (the library itself and abseil's), webrtc's first
$libs = New-Object System.Collections.Generic.List[string]
Get-ChildItem $inst -Recurse -Include '*.lib', '*.a' | Where-Object { $_.Name -like '*webrtc*' } | ForEach-Object { $libs.Add($_.FullName.Replace('\', '/')) }
Get-ChildItem (Join-Path $bld 'subprojects') -Recurse -Include '*.lib', '*.a' -ErrorAction SilentlyContinue | ForEach-Object { $libs.Add($_.FullName.Replace('\', '/')) }
if ($libs.Count -eq 0) { throw 'webrtc-audio-processing: no static library found' }
foreach ($l in $sysLibs) { $libs.Add($l) } # system libraries (winmm)
$q = { param($s) '"' + $s + '"' }
$out = @(
    "# generated by ci/build-webrtc-apm.ps1 - webrtc-audio-processing $Tag",
    "set(MYOBS_APM_VERSION `"$Tag`")",
    "set(MYOBS_APM_INCLUDES $(($incs | ForEach-Object { & $q $_ }) -join ' '))",
    "set(MYOBS_APM_DEFINES $(($defs | ForEach-Object { & $q $_ }) -join ' '))",
    "set(MYOBS_APM_LIBS $(($libs | ForEach-Object { & $q $_ }) -join ' '))"
)
Set-Content -Path $cmakeFile -Value $out -Encoding utf8
Write-Host "---- $cmakeFile"
Get-Content $cmakeFile | ForEach-Object { Write-Host $_ }
New-Item -ItemType File $marker | Out-Null
Write-Host "webrtc-audio-processing $Tag built"
