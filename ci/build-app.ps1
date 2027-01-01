# Builds MyOBS (app, own plugins, tests) against the installed engine and assembles a
# runnable folder: runtime/ (same layout as OBS: bin/64bit, data, obs-plugins/64bit).
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$engine = Join-Path $root 'engine-build/install'
$deps = Get-ChildItem (Join-Path $root 'engine-build/deps') -Directory
$prefix = @($engine) + ($deps | ForEach-Object { $_.FullName })
$prefixArg = ($prefix -join ';').Replace('\', '/')

# NDI SDK headers (NDI License) for the NDI input: taken at build time, pinned, not stored in the repository.
$ndiCommit = 'fa41b38f18f07acc3c041e382e091a196fc12db0'
$ndi = Join-Path $root 'engine-build/ndi-sdk'
if (-not (Test-Path (Join-Path $ndi 'lib/ndi/Processing.NDI.Lib.h'))) {
    if (Test-Path $ndi) { Remove-Item $ndi -Recurse -Force }
    git init -q $ndi
    git -C $ndi remote add origin https://github.com/DistroAV/DistroAV.git
    git -C $ndi sparse-checkout set lib/ndi
    git -C $ndi fetch -q --depth 1 --filter=blob:none origin $ndiCommit
    git -C $ndi checkout -q FETCH_HEAD
}
$ndiInclude = (Join-Path $ndi 'lib/ndi').Replace('\', '/')
# Calls (obs-vdoninja): libdatachannel v0.20.2 with the MyOBS patch and the official Mbed TLS 3.6.7.
$ldc = Join-Path $root 'engine-build/libdatachannel-0.20.2'
if (-not (Test-Path (Join-Path $ldc '.myobs-patched'))) {
    if (Test-Path $ldc) { Remove-Item $ldc -Recurse -Force }
    git -c core.autocrlf=false clone -q --depth 1 --branch v0.20.2 --recurse-submodules --shallow-submodules https://github.com/paullouisageneau/libdatachannel.git $ldc
    if ($LASTEXITCODE) { throw 'libdatachannel clone failed' }
    git -C $ldc apply --ignore-whitespace --whitespace=nowarn (Join-Path $root 'third_party/patches/libdatachannel-0.20.2-myobs.patch')
    if ($LASTEXITCODE) { throw 'libdatachannel patch failed' }
    git -C (Join-Path $ldc 'deps/libjuice') apply --ignore-whitespace --whitespace=nowarn (Join-Path $root 'third_party/patches/libjuice-relay-only-myobs.patch')
    if ($LASTEXITCODE) { throw 'libjuice patch failed' }
    New-Item -ItemType File (Join-Path $ldc '.myobs-patched') | Out-Null
}
# PDF input: PDFium chromium/8193 (bblanchon/pdfium-binaries, PDFium 160.0.8193), pinned by hash.
$pdfium = Join-Path $root 'engine-build/pdfium-8193'
if (-not (Test-Path (Join-Path $pdfium 'include/fpdfview.h'))) {
    New-Item -ItemType Directory -Force -Path $pdfium | Out-Null
    $tgz = Join-Path $root 'engine-build/pdfium-win-x64-8193.tgz'
    Invoke-WebRequest -Uri 'https://github.com/bblanchon/pdfium-binaries/releases/download/chromium%2F8193/pdfium-win-x64.tgz' -OutFile $tgz
    $hash = (Get-FileHash $tgz -Algorithm SHA256).Hash.ToLower()
    if ($hash -ne '7af887b8d1644395b5b2f536c67e58c8901e6cd5d3ae78b6d1aa94e6cb92017f') { throw "pdfium archive hash mismatch: $hash" }
    tar -xzf $tgz -C $pdfium
    if ($LASTEXITCODE) { throw 'pdfium extract failed' }
}
$pdfiumArg = $pdfium.Replace('\', '/')
$mbed = Join-Path $root 'engine-build/mbedtls-3.6.7'
if (-not (Test-Path (Join-Path $mbed 'CMakeLists.txt'))) {
    $tarball = Join-Path $root 'engine-build/mbedtls-3.6.7.tar.bz2'
    Invoke-WebRequest -Uri 'https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.7/mbedtls-3.6.7.tar.bz2' -OutFile $tarball
    $hash = (Get-FileHash $tarball -Algorithm SHA256).Hash.ToLower()
    if ($hash -ne 'a7e8bcbec0e6f761b4af24f25677626b35f762f68eef79c08677a363212d11f6') { throw "mbedtls archive hash mismatch: $hash" }
    tar -xjf $tarball -C (Join-Path $root 'engine-build')
    if ($LASTEXITCODE) { throw 'mbedtls extract failed' }
}
# Bonding server control (bondctl): libssh 0.12.2 (the libssh-mirror tag, commit checked) with the Mbed TLS 3.6.7
# above as its crypto backend, both static. libssh gets its own copy of Mbed TLS with threading switched on
# (bondctl/mbedtls: libssh's Windows locks), so the calls' private Mbed TLS stays as it is.
$ssh = Join-Path $root 'engine-build/libssh-0.12.2'
$sshPrefix = Join-Path $ssh 'install'
if (-not (Test-Path (Join-Path $ssh '.myobs-built-2'))) {
    if (Test-Path $ssh) { Remove-Item $ssh -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $ssh | Out-Null
    $sshMbed = Join-Path $ssh 'mbedtls-src'
    Copy-Item $mbed $sshMbed -Recurse
    Get-Content (Join-Path $root 'bondctl/mbedtls/config-append.h') | Add-Content (Join-Path $sshMbed 'include/mbedtls/mbedtls_config.h')
    Copy-Item (Join-Path $root 'bondctl/mbedtls/threading_alt.h') (Join-Path $sshMbed 'include')
    cmake -S $sshMbed -B (Join-Path $ssh 'mbedtls-build') -G 'Visual Studio 18 2026' -A x64 "-DCMAKE_INSTALL_PREFIX=$($sshPrefix.Replace('\', '/'))" `
        -DENABLE_PROGRAMS=OFF -DENABLE_TESTING=OFF -DGEN_FILES=OFF -DUSE_STATIC_MBEDTLS_LIBRARY=ON -DUSE_SHARED_MBEDTLS_LIBRARY=OFF -DMBEDTLS_FATAL_WARNINGS=OFF
    if ($LASTEXITCODE) { throw 'Mbed TLS (libssh) configure failed' }
    cmake --build (Join-Path $ssh 'mbedtls-build') --config Release --parallel
    if ($LASTEXITCODE) { throw 'Mbed TLS (libssh) build failed' }
    cmake --install (Join-Path $ssh 'mbedtls-build') --config Release
    if ($LASTEXITCODE) { throw 'Mbed TLS (libssh) install failed' }
    Copy-Item (Join-Path $root 'bondctl/mbedtls/threading_alt.h') (Join-Path $sshPrefix 'include')
    $sshSrc = Join-Path $ssh 'src'
    git -c core.autocrlf=false -c advice.detachedHead=false clone -q --depth 1 --branch libssh-0.12.2 https://github.com/libssh/libssh-mirror.git $sshSrc
    if ($LASTEXITCODE) { throw 'libssh clone failed' }
    $sshCommit = (git -C $sshSrc rev-parse HEAD).Trim()
    if ($sshCommit -ne '07430deb9b97b751ec5ea5a7fc307f40bf042e0a') { throw "libssh-0.12.2 is commit $sshCommit, expected 07430deb9b97b751ec5ea5a7fc307f40bf042e0a" }
    # libssh's Mbed TLS threading set-up (MBEDTLS_THREADING_ALT) returned no value: ssh_init() failed at random
    git -C $sshSrc apply --ignore-whitespace --whitespace=nowarn (Join-Path $root 'third_party/patches/libssh-0.12.2-mbedtls-threading-alt.patch')
    if ($LASTEXITCODE) { throw 'libssh patch failed' }
    cmake -S $sshSrc -B (Join-Path $ssh 'build') -G 'Visual Studio 18 2026' -A x64 "-DCMAKE_INSTALL_PREFIX=$($sshPrefix.Replace('\', '/'))" "-DMBEDTLS_ROOT_DIR=$($sshPrefix.Replace('\', '/'))" `
        -DBUILD_SHARED_LIBS=OFF -DWITH_MBEDTLS=ON -DWITH_ZLIB=OFF -DWITH_GSSAPI=OFF -DWITH_SERVER=OFF -DWITH_SFTP=OFF -DWITH_EXAMPLES=OFF `
        -DUNIT_TESTING=OFF -DCLIENT_TESTING=OFF -DWITH_PCAP=OFF -DWITH_NACL=OFF -DWITH_SYMBOL_VERSIONING=OFF -DWITH_EXEC=OFF -DWITH_GEX=OFF -DWITH_PKCS11_URI=OFF
    if ($LASTEXITCODE) { throw 'libssh configure failed' }
    cmake --build (Join-Path $ssh 'build') --config Release --parallel
    if ($LASTEXITCODE) { throw 'libssh build failed' }
    cmake --install (Join-Path $ssh 'build') --config Release
    if ($LASTEXITCODE) { throw 'libssh install failed' }
    Get-ChildItem (Join-Path $sshPrefix 'lib') -Filter *.lib | ForEach-Object { Write-Host "libssh prefix: $($_.Name)" }
    New-Item -ItemType File (Join-Path $ssh '.myobs-built-2') | Out-Null
}
$sshArg = $sshPrefix.Replace('\', '/')
# Qt Linguist's lrelease (interface translations, app/translations/*.ts) and Qt's own Russian texts
# (qtbase_ru.qm): the engine's Qt build has neither. Taken from the official PySide6 wheel of the same
# Qt version (6.11.1), pinned by hash.
$qtTools = Join-Path $root 'engine-build/qt-linguist-6.11.1'
if (-not (Test-Path (Join-Path $qtTools 'PySide6/lrelease.exe'))) {
    New-Item -ItemType Directory -Force -Path $qtTools | Out-Null
    $wheel = Join-Path $qtTools 'pyside6_essentials-6.11.1-cp310-abi3-win_amd64.whl'
    python -m pip download --no-deps --only-binary=:all: --platform win_amd64 --python-version 3.12 'pyside6-essentials==6.11.1' -d $qtTools
    if ($LASTEXITCODE -or -not (Test-Path $wheel)) { throw 'PySide6 wheel download failed' }
    $hash = (Get-FileHash $wheel -Algorithm SHA256).Hash.ToLower()
    if ($hash -ne '63311bd48e32c584599ab04b9ef7c324082374cd2c9fa533f978fb893bb47e40') { throw "PySide6 wheel hash mismatch: $hash" }
    tar -xf $wheel -C $qtTools 'PySide6/lrelease.exe' 'PySide6/Qt6Core.dll' 'PySide6/translations/qtbase_ru.qm'
    if ($LASTEXITCODE) { throw 'PySide6 wheel extract failed' }
    Remove-Item $wheel
}
$env:MYOBS_LRELEASE_DIR = Join-Path $qtTools 'PySide6'
# Zoom Meeting SDK (Zoom's proprietary licence): never in this repository. The real Zoom bridge is built only when
# the repository has the secrets ZOOM_SDK_REPO (a PRIVATE repository whose latest release holds the SDK zip as
# downloaded from the Zoom Marketplace) and ZOOM_SDK_TOKEN (a token that can read it) - docs/ZOOM_SETUP.md.
# Without them only the mock bridge is built (tests, demo).
$zoomArg = @()
if ($env:ZOOM_SDK_REPO -and $env:ZOOM_SDK_TOKEN) {
    $zoomDir = Join-Path $root 'engine-build/zoom-sdk'
    if (Test-Path $zoomDir) { Remove-Item $zoomDir -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $zoomDir | Out-Null
    $savedToken = $env:GH_TOKEN
    $env:GH_TOKEN = $env:ZOOM_SDK_TOKEN
    gh release download --repo $env:ZOOM_SDK_REPO --pattern '*.zip' --dir $zoomDir
    $env:GH_TOKEN = $savedToken
    $zip = Get-ChildItem $zoomDir -Filter *.zip | Select-Object -First 1
    if ($LASTEXITCODE -or -not $zip) {
        Write-Warning 'Zoom SDK: could not download it from ZOOM_SDK_REPO - only the mock bridge is built'
    } else {
        Expand-Archive $zip.FullName -DestinationPath $zoomDir -Force
        $h = Get-ChildItem $zoomDir -Recurse -Filter zoom_sdk.h | Where-Object { $_.Directory.Name -eq 'h' -and $_.Directory.Parent.Name -eq 'x64' } | Select-Object -First 1
        if (-not $h) { $h = Get-ChildItem $zoomDir -Recurse -Filter zoom_sdk.h | Where-Object { $_.Directory.Name -eq 'h' } | Select-Object -First 1 }
        if ($h) {
            $sdkRoot = $h.Directory.Parent.FullName.Replace('\', '/')
            $zoomArg = @("-DMYOBS_ZOOM_SDK_DIR=$sdkRoot")
            Write-Host "Zoom SDK found: $sdkRoot"
        } else {
            Write-Warning 'Zoom SDK: no x64/h/zoom_sdk.h in the zip - only the mock bridge is built'
        }
    }
} else {
    Write-Host 'Zoom SDK: no ZOOM_SDK_REPO / ZOOM_SDK_TOKEN secrets - only the mock bridge is built'
}
$ldcArg = $ldc.Replace('\', '/')
$mbedArg = $mbed.Replace('\', '/')

# «AI: человек» key: ONNX Runtime with DirectML (Microsoft, MIT) and DirectML.dll - the newest releases from NuGet
# (headers from the same package: the C API must not be newer than the DLL) - and the person-matting network
# RVM MobileNetV3 (GPL-3.0, its official release, pinned by hash). Installed to bin/64bit/ai.
$ai = Join-Path $root 'engine-build/ai'
New-Item -ItemType Directory -Force -Path $ai | Out-Null
function Get-NugetLatest([string]$id) {
    $index = Invoke-RestMethod "https://api.nuget.org/v3-flatcontainer/$($id.ToLower())/index.json"
    $v = $index.versions | Where-Object { $_ -notmatch '-' } | Select-Object -Last 1
    $dir = Join-Path $ai "$id.$v"
    if (-not (Test-Path $dir)) {
        $pkg = Join-Path $ai "$id.$v.zip"
        Invoke-WebRequest "https://api.nuget.org/v3-flatcontainer/$($id.ToLower())/$v/$($id.ToLower()).$v.nupkg" -OutFile $pkg
        Expand-Archive $pkg -DestinationPath $dir -Force
        Remove-Item $pkg
    }
    Write-Host "AI: $id $v"
    return $dir
}
$ortPkg = Get-NugetLatest 'Microsoft.ML.OnnxRuntime.DirectML'
$dmlPkg = Get-NugetLatest 'Microsoft.AI.DirectML'
$aiFiles = Join-Path $ai 'files'
New-Item -ItemType Directory -Force -Path $aiFiles | Out-Null
Copy-Item (Join-Path $ortPkg 'runtimes/win-x64/native/onnxruntime.dll') $aiFiles -Force
Copy-Item (Join-Path $dmlPkg 'bin/x64-win/DirectML.dll') $aiFiles -Force
$model = Join-Path $aiFiles 'rvm_mobilenetv3_fp32.onnx'
if (-not (Test-Path $model)) {
    Invoke-WebRequest 'https://github.com/PeterL1n/RobustVideoMatting/releases/download/v1.0.0/rvm_mobilenetv3_fp32.onnx' -OutFile $model
}
$mh = (Get-FileHash $model -Algorithm SHA256).Hash.ToLower()
Write-Host "AI: RVM model sha256 $mh"
# «Метки ИИ» (objects picked by a click in the key): Segment Anything 2.1 Hiera-Tiny (Meta, Apache-2.0) - the official
# checkpoint (pinned by hash) exported to two ONNX graphs by ci/sam2_export.py (CPU torch, the official sam2 code at a
# pinned commit). engine-build/sam2 is kept by the workflow's cache (key: the export script), so this runs once.
$sam = Join-Path $root 'engine-build/sam2'
$samEnc = Join-Path $sam 'sam2_encoder.onnx'
$samDec = Join-Path $sam 'sam2_decoder.onnx'
if (-not (Test-Path $samEnc) -or -not (Test-Path $samDec)) {
    New-Item -ItemType Directory -Force -Path $sam | Out-Null
    $ckpt = Join-Path $sam 'sam2.1_hiera_tiny.pt'
    $ckptSha = '7402e0d864fa82708a20fbd15bc84245c2f26dff0eb43a4b5b93452deb34be69'
    if (-not (Test-Path $ckpt) -or (Get-FileHash $ckpt -Algorithm SHA256).Hash.ToLower() -ne $ckptSha) {
        try {
            Invoke-WebRequest 'https://dl.fbaipublicfiles.com/segment_anything_2/092824/sam2.1_hiera_tiny.pt' -OutFile $ckpt
        } catch {
            Invoke-WebRequest 'https://huggingface.co/facebook/sam2.1-hiera-tiny/resolve/main/sam2.1_hiera_tiny.pt' -OutFile $ckpt
        }
    }
    $got = (Get-FileHash $ckpt -Algorithm SHA256).Hash.ToLower()
    if ($got -ne $ckptSha) { throw "SAM 2.1 checkpoint: sha256 $got, expected $ckptSha" }
    $t0 = Get-Date
    $venv = Join-Path $sam 'venv'
    $py = Get-Command python -ErrorAction SilentlyContinue
    if (-not $py) { $py = Get-Command py }
    & $py.Source -m venv $venv
    $vpy = Join-Path $venv 'Scripts/python.exe'
    & $vpy -m pip install -q --upgrade pip
    & $vpy -m pip install -q torch --index-url https://download.pytorch.org/whl/cpu
    if ($LASTEXITCODE) { throw 'torch install failed' }
    $env:SAM2_BUILD_CUDA = '0'
    & $vpy -m pip install -q numpy onnx onnxscript onnxruntime 'git+https://github.com/facebookresearch/sam2@2b90b9f5ceec907a1c18123530e92e794ad901a4'
    if ($LASTEXITCODE) { throw 'sam2 install failed' }
    & $vpy (Join-Path $root 'ci/sam2_export.py') $ckpt 'configs/sam2.1/sam2.1_hiera_t.yaml' $sam
    if ($LASTEXITCODE -or -not (Test-Path $samEnc) -or -not (Test-Path $samDec)) { throw 'SAM 2.1 export failed' }
    Remove-Item -Recurse -Force $venv
    Write-Host ("AI: SAM 2.1 exported in {0:N0} s" -f ((Get-Date) - $t0).TotalSeconds)
}
Copy-Item $samEnc, $samDec $aiFiles -Force
foreach ($f in @($samEnc, $samDec)) {
    Write-Host ("AI: {0} {1:N1} MB sha256 {2}" -f (Split-Path $f -Leaf), ((Get-Item $f).Length / 1MB), (Get-FileHash $f -Algorithm SHA256).Hash.ToLower())
}
$ortInclude = (Join-Path $ortPkg 'build/native/include').Replace('\', '/')
$aiArg = @("-DMYOBS_ORT_INCLUDE=$ortInclude", "-DMYOBS_AI_FILES=$($aiFiles.Replace('\', '/'))")
# «Эхоподавление» (core/aec.cpp): WebRTC AEC3 from webrtc-audio-processing, its newest v2.x release, built static
# (ci/build-webrtc-apm.ps1; the workflow caches engine-build/webrtc-apm per release). A build without it still works.
& (Join-Path $PSScriptRoot 'build-webrtc-apm.ps1') -Tag $env:MYOBS_APM_TAG
$apmArg = @("-DMYOBS_WEBRTC_APM_CMAKE=$((Join-Path $root 'engine-build/webrtc-apm/myobs-apm.cmake').Replace('\', '/'))")


cmake -S $root -B (Join-Path $root 'build') -G 'Visual Studio 18 2026' -A x64 "-DCMAKE_PREFIX_PATH=$prefixArg" "-DMYOBS_NDI_SDK_DIR=$ndiInclude" "-DMYOBS_LIBDATACHANNEL_DIR=$ldcArg" "-DMYOBS_MBEDTLS_DIR=$mbedArg" "-DMYOBS_LIBSSH_DIR=$sshArg" "-DMYOBS_PDFIUM_DIR=$pdfiumArg" @zoomArg @aiArg @apmArg
if ($LASTEXITCODE) { throw 'configure failed' }
cmake --build (Join-Path $root 'build') --config RelWithDebInfo --parallel
if ($LASTEXITCODE) { throw 'build failed' }
# bondctl on Windows: libssh starts (its Mbed TLS threading), a key is made, a closed port is refused cleanly
& (Join-Path $root 'build/bondctl/RelWithDebInfo/bondctl-test.exe') 127.0.0.1 1 none none (Join-Path $root 'build/bondctl') selftest
if ($LASTEXITCODE) { throw 'bondctl self-test failed' }

$runtime = Join-Path $root 'runtime'
if (Test-Path $runtime) { Remove-Item $runtime -Recurse -Force }
Copy-Item $engine $runtime -Recurse
# Engine development files are not needed at run time.
foreach ($d in 'include', 'lib', 'cmake') { $p = Join-Path $runtime $d; if (Test-Path $p) { Remove-Item $p -Recurse -Force } }
cmake --install (Join-Path $root 'build') --prefix $runtime --config RelWithDebInfo
if ($LASTEXITCODE) { throw 'install failed' }
# the virtual camera's 32-bit module (bin/32bit/myobs-vcam32.dll): 32-bit applications on Windows 10
$vc32 = Join-Path $root 'build-vcam32'
cmake -S (Join-Path $root 'plugins/myobs-vcam') -B $vc32 -G 'Visual Studio 18 2026' -A Win32
if ($LASTEXITCODE) { throw 'configure of the 32-bit camera module failed' }
cmake --build $vc32 --config RelWithDebInfo --target myobs-vcam --parallel
if ($LASTEXITCODE) { throw 'build of the 32-bit camera module failed' }
cmake --install $vc32 --prefix $runtime --config RelWithDebInfo
if ($LASTEXITCODE) { throw 'install of the 32-bit camera module failed' }

# Qt for the app.
$qt = $deps | Where-Object { $_.Name -like 'obs-deps-qt6-*' } | Select-Object -First 1
$windeployqt = Join-Path $qt.FullName 'bin/windeployqt.exe'
if (Test-Path $windeployqt) {
    & $windeployqt --release --no-translations --no-system-d3d-compiler --no-opengl-sw (Join-Path $runtime 'bin/64bit/myobs.exe')
    if ($LASTEXITCODE) { throw 'windeployqt failed' }
} else {
    Write-Warning 'windeployqt not found; copying Qt DLLs directly'
    Copy-Item (Join-Path $qt.FullName 'bin/Qt6Core.dll'), (Join-Path $qt.FullName 'bin/Qt6Gui.dll'), (Join-Path $qt.FullName 'bin/Qt6Widgets.dll'), (Join-Path $qt.FullName 'bin/Qt6Network.dll') (Join-Path $runtime 'bin/64bit')
    New-Item -ItemType Directory -Force -Path (Join-Path $runtime 'bin/64bit/platforms') | Out-Null
    Copy-Item (Join-Path $qt.FullName 'plugins/platforms/qwindows.dll') (Join-Path $runtime 'bin/64bit/platforms')
}
# Qt's own Russian texts (file dialogs, standard buttons); MyOBS's own translations are built into myobs.exe
$trDir = Join-Path $runtime 'bin/64bit/translations'
New-Item -ItemType Directory -Force -Path $trDir | Out-Null
Copy-Item (Join-Path $qtTools 'PySide6/translations/qtbase_ru.qm') $trDir
# runtime DLLs of the engine dependencies (FFmpeg, zlib, x264...) - OBS copies them in its own build, we do it here
$bin = Join-Path $runtime 'bin/64bit'
foreach ($d in $deps) {
    if ($d.Name -like 'obs-deps-qt6-*') { continue }
    $db = Join-Path $d.FullName 'bin'
    if (Test-Path $db) { Get-ChildItem $db -Filter *.dll | ForEach-Object { if (-not (Test-Path (Join-Path $bin $_.Name))) { Copy-Item $_.FullName $bin } } }
}
Get-ChildItem $bin -Filter *.dll | ForEach-Object { $_.Name } | Sort-Object | Write-Host
Write-Host 'MyOBS assembled in runtime/'
