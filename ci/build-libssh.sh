#!/usr/bin/env bash
# libssh 0.12.2 (Mbed TLS 3.6.7 backend, the same as the Windows build in ci/build-app.ps1) for the Linux test of
# bondctl. Static, no zlib / server / GSSAPI / examples / tests.
# usage: build-libssh.sh <work dir> <install prefix>
set -euo pipefail
W=$1 P=$2
HERE=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$W" "$P"
cd "$W"
if [ ! -f mbedtls-3.6.7.tar.bz2 ]; then
	curl -sSL -o mbedtls-3.6.7.tar.bz2 https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.7/mbedtls-3.6.7.tar.bz2
fi
echo "a7e8bcbec0e6f761b4af24f25677626b35f762f68eef79c08677a363212d11f6  mbedtls-3.6.7.tar.bz2" | sha256sum -c
rm -rf mbedtls-3.6.7 && tar xjf mbedtls-3.6.7.tar.bz2
cat "$HERE/bondctl/mbedtls/config-append.h" >> mbedtls-3.6.7/include/mbedtls/mbedtls_config.h
cp "$HERE/bondctl/mbedtls/threading_alt.h" mbedtls-3.6.7/include/
cmake -S mbedtls-3.6.7 -B mbedtls-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$P" \
	-DCMAKE_POSITION_INDEPENDENT_CODE=ON -DENABLE_PROGRAMS=OFF -DENABLE_TESTING=OFF -DGEN_FILES=OFF \
	-DUSE_STATIC_MBEDTLS_LIBRARY=ON -DUSE_SHARED_MBEDTLS_LIBRARY=OFF -DMBEDTLS_FATAL_WARNINGS=OFF > /dev/null
cmake --build mbedtls-build > /dev/null
cmake --install mbedtls-build > /dev/null
cp "$HERE/bondctl/mbedtls/threading_alt.h" "$P/include/"

rm -rf libssh
git -c advice.detachedHead=false clone -q --depth 1 --branch libssh-0.12.2 https://github.com/libssh/libssh-mirror.git libssh
C=$(git -C libssh rev-parse HEAD)
[ "$C" = 07430deb9b97b751ec5ea5a7fc307f40bf042e0a ] || { echo "libssh-0.12.2 is commit $C, expected 07430deb9b97b751ec5ea5a7fc307f40bf042e0a"; exit 1; }
git -C libssh apply "$HERE/third_party/patches/libssh-0.12.2-mbedtls-threading-alt.patch"
cmake -S libssh -B libssh-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$P" -DMBEDTLS_ROOT_DIR="$P" \
	-DCMAKE_POSITION_INDEPENDENT_CODE=ON -DBUILD_SHARED_LIBS=OFF -DWITH_MBEDTLS=ON -DWITH_ZLIB=OFF -DWITH_GSSAPI=OFF \
	-DWITH_SERVER=OFF -DWITH_SFTP=OFF -DWITH_EXAMPLES=OFF -DUNIT_TESTING=OFF -DCLIENT_TESTING=OFF -DWITH_PCAP=OFF \
	-DWITH_NACL=OFF -DWITH_SYMBOL_VERSIONING=OFF -DWITH_EXEC=OFF -DWITH_GEX=OFF -DWITH_PKCS11_URI=OFF | grep -i "mbed\|libssh\|error" || true
cmake --build libssh-build
cmake --install libssh-build > /dev/null
ls -l "$P/lib"
