#!/usr/bin/env bash
# Cross-compiles the server and writes one archive per platform to server/dist/.
set -euo pipefail

version=${1:?usage: package.sh <version>}
server=$(cd "$(dirname "$0")/.." && pwd)
dist="$server/dist"
rm -rf "$dist"
mkdir -p "$dist"

for target in linux/amd64 linux/arm64 linux/arm windows/amd64 darwin/amd64 darwin/arm64; do
    os=${target%/*}
    arch=${target#*/}
    name="device-chronicle-server-$version-$os-$arch"
    [[ $arch == arm ]] && name="device-chronicle-server-$version-$os-armv7"
    stage="$dist/$name"
    mkdir -p "$stage"
    binary=device-chronicle
    [[ $os == windows ]] && binary=device-chronicle.exe
    (cd "$server" && CGO_ENABLED=0 GOOS=$os GOARCH=$arch GOARM=7 \
        go build -trimpath -ldflags "-s -w" -o "$stage/$binary" .)
    cp "$server/deploy/env.example" "$stage/"
    if [[ $os == linux ]]; then
        cp "$server/deploy/device-chronicle.service" "$server/deploy/install.sh" "$stage/"
    fi
    if [[ $os == windows ]]; then
        (cd "$stage" && zip -q "$dist/$name.zip" ./*)
    else
        tar -C "$stage" -czf "$dist/$name.tar.gz" .
    fi
    rm -rf "$stage"
done

(cd "$dist" && { command -v sha256sum >/dev/null && sha256sum device-chronicle-server-* \
    || shasum -a 256 device-chronicle-server-*; } > SHA256SUMS-server.txt)
ls -l "$dist"
