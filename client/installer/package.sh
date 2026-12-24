#!/usr/bin/env bash
# Builds, deploys and packages the client for the machine it runs on. Output goes to
# client/dist/. Usage: package.sh <version> <platform-label>
#
#   Linux    .deb and .rpm (needs fpm and rpmbuild): the app, and a headless agent
#            package for machines without a screen; plus a portable .tar.gz
#   macOS    .dmg (universal) and a portable .zip
#   Windows  setup .exe (needs binarycreator from the Qt Installer Framework) and a portable .zip
#
# The version is shown by the agent and the app: 2.1.0 or 2.1.0-rc1. Needs cmake and Qt
# (CMAKE_PREFIX_PATH).
set -euo pipefail

version=${1:?usage: package.sh <version> <platform-label>}
label=${2:?usage: package.sh <version> <platform-label>}
binarycreator=${BINARYCREATOR:-binarycreator}

client=$(cd "$(dirname "$0")/.." && pwd)
work="$client/build/package"
dist="$client/dist"
id=io.github.pyprism.chronicle
data="$work/packages/$id/data"
name="device-chronicle-$version-$label"

# Package formats want digits: 2.1.0-rc1 becomes 2.1.0, with the rest as a pre-release.
numeric=$(sed -E 's/^([0-9]+(\.[0-9]+)*).*/\1/' <<<"$version")
[[ $numeric =~ ^[0-9] ]] || numeric=0.0.0
prerelease=$(sed -E 's/^[0-9.]+-?//; s/[^0-9A-Za-z.]//g' <<<"$version")

rm -rf "$work"
mkdir -p "$data" "$work/packages/$id/meta" "$work/config" "$dist"

args=(-S "$client" -B "$work/cmake" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF "-DCHRONICLE_VERSION=$version")
if [[ $(uname) == Darwin ]]; then
    args+=("-DCMAKE_OSX_ARCHITECTURES=${MACOS_ARCHS:-arm64;x86_64}")
fi
cmake "${args[@]}"
cmake --build "$work/cmake" --config Release --parallel
cmake --install "$work/cmake" --config Release --prefix "$data"

macos_dmg() {
    local app="$data/Device Chronicle.app"
    macdeployqt "$app" "-executable=$app/Contents/MacOS/chronicle-agent"
    # Unsigned release: an ad-hoc signature is still required to run on Apple silicon.
    codesign --force --deep --sign - "$app"
    # macdeployqt exits 0 even when it could not copy a library, so run the result.
    env -u DYLD_FRAMEWORK_PATH -u DYLD_LIBRARY_PATH "$app/Contents/MacOS/chronicle-agent" \
        --config "$work/check.json" --show-config >/dev/null
    ditto -c -k --keepParent "$app" "$dist/$name-portable.zip"

    local stage="$work/dmg"
    mkdir -p "$stage"
    ditto "$app" "$stage/Device Chronicle.app"
    ln -s /Applications "$stage/Applications"
    # hdiutil now and then fails with "Resource busy" on CI runners, so try a few times.
    local attempt
    for attempt in 1 2 3 4 5; do
        hdiutil create -volname "Device Chronicle $version" -srcfolder "$stage" -ov -format UDZO "$dist/$name.dmg" && break
        [[ $attempt -lt 5 ]] || exit 1
        sleep $((attempt * 5))
    done
}

# The agent alone, for machines without a screen: only the libraries it loads, so the
# package needs no X11 or OpenGL. ldd lists every library the agent resolves, so copy
# those that came from the deployed tree.
linux_agent_tree() {
    local out=$1 lib
    mkdir -p "$out/bin" "$out/lib"
    cp "$data/bin/chronicle-agent" "$out/bin/"
    while read -r lib; do
        cp -L "$lib" "$out/lib/$(basename "$lib")"
    done < <(env -u LD_LIBRARY_PATH ldd "$data/bin/chronicle-agent" | awk -v prefix="$data/" 'index($3, prefix) == 1 { print $3 }')
    # The TLS backends, which https and wss need.
    if [[ -d $data/plugins/tls ]]; then
        mkdir -p "$out/plugins"
        cp -a "$data/plugins/tls" "$out/plugins/"
    fi
    [[ ! -f $data/bin/qt.conf ]] || cp "$data/bin/qt.conf" "$out/bin/"
    # Prove the tree is complete: no missing library, and it runs on its own.
    if env -u LD_LIBRARY_PATH ldd "$out/bin/chronicle-agent" | grep 'not found'; then exit 1; fi
    env -u LD_LIBRARY_PATH "$out/bin/chronicle-agent" --config "$work/agent-check.json" --once >/dev/null
    echo "agent-only tree: $(du -sh "$out" | cut -f1) against $(du -sh "$data" | cut -f1) for everything"
}

linux_packages() {
    tar -C "$data" -czf "$dist/$name-portable.tar.gz" .
    command -v fpm >/dev/null || { echo "fpm is needed for .deb and .rpm (gem install fpm)" >&2; exit 1; }

    local machine deb_arch rpm_arch
    machine=$(uname -m)
    case $machine in
        x86_64)         deb_arch=amd64 rpm_arch=x86_64 ;;
        aarch64|arm64)  deb_arch=arm64 rpm_arch=aarch64 ;;
        *) echo "unsupported architecture $machine" >&2; exit 1 ;;
    esac

    # The whole deployed tree, with its own Qt, lives in /opt so it cannot clash with
    # the distribution's Qt. Commands and the menu entry point into it.
    local root="$work/pkgroot"
    mkdir -p "$root/opt/device-chronicle" "$root/usr/bin" "$root/usr/share/applications" \
        "$root/usr/share/icons/hicolor/64x64/apps"
    cp -a "$data/." "$root/opt/device-chronicle/"
    ln -s ../../opt/device-chronicle/bin/chronicle-gui "$root/usr/bin/chronicle-gui"
    ln -s ../../opt/device-chronicle/bin/chronicle-agent "$root/usr/bin/chronicle-agent"
    cp "$client/installer/linux/$id.desktop" "$root/usr/share/applications/"
    cp "$client/installer/linux/device-chronicle.png" "$root/usr/share/icons/hicolor/64x64/apps/"

    # The agent as a system service for machines without a screen: a Raspberry Pi, a NAS.
    local agent_root="$work/agentroot"
    mkdir -p "$agent_root/usr/bin" "$agent_root/usr/lib/systemd/system"
    linux_agent_tree "$agent_root/opt/device-chronicle-agent"
    install -m 755 "$client/installer/linux/chronicle-agentctl" "$agent_root/usr/bin/chronicle-agentctl"
    install -m 644 "$client/installer/linux/chronicle-agent.service" "$agent_root/usr/lib/systemd/system/"

    local common=(-s dir --license MIT --vendor pyprism
        --maintainer "pyprism <noreply@users.noreply.github.com>"
        --url https://github.com/pyprism/Device-Chronicle --force)
    local app_description="Sends this machine's metrics to a Device Chronicle server. Includes a settings app and a background agent."
    local agent_description="Headless Device Chronicle agent for machines without a screen. Runs as a system service and sends this machine's metrics to a Device Chronicle server."

    # Qt comes with the package; these are what the xcb platform plugin needs from the system.
    local deb_deps=(libc6 libgl1 libegl1 libfontconfig1 libfreetype6 libglib2.0-0 libdbus-1-3 libxkbcommon0
        libxkbcommon-x11-0 libxcb-cursor0 libxcb-icccm4 libxcb-image0 libxcb-keysyms1 libxcb-render-util0
        libxcb-shape0 libxcb-xkb1 libxcb-xinerama0
        libbrotli1 libgssapi-krb5-2)
    local rpm_deps=(mesa-libGL mesa-libEGL fontconfig freetype glib2 dbus-libs libxkbcommon libxkbcommon-x11
        xcb-util-cursor xcb-util-wm xcb-util-image xcb-util-keysyms xcb-util-renderutil
        libbrotli krb5-libs)
    # The agent needs no display libraries. libssl is loaded at run time for https and wss.
    local agent_deb_deps=(libc6 libstdc++6 libgcc-s1 libglib2.0-0 libssl3 zlib1g libzstd1
        libbrotli1 libgssapi-krb5-2)
    local agent_rpm_deps=(glibc libstdc++ libgcc glib2 openssl-libs zlib libzstd
        libbrotli krb5-libs systemd)

    local deb_version=$numeric rpm_iteration=1 dep
    if [[ -n $prerelease ]]; then
        deb_version="$numeric~$prerelease"   # sorts before the final release
        rpm_iteration="0.$prerelease"
    fi

    local deb_args=() rpm_args=() agent_deb_args=() agent_rpm_args=()
    for dep in "${deb_deps[@]}"; do deb_args+=(-d "$dep"); done
    for dep in "${rpm_deps[@]}"; do rpm_args+=(-d "$dep"); done
    for dep in "${agent_deb_deps[@]}"; do agent_deb_args+=(-d "$dep"); done
    for dep in "${agent_rpm_deps[@]}"; do agent_rpm_args+=(-d "$dep"); done
    # The app and the headless package conflict: both would run an agent for this machine.
    local scripts=(--after-install "$client/installer/linux/agent-postinst.sh"
        --before-remove "$client/installer/linux/agent-prerm.sh"
        --after-remove "$client/installer/linux/agent-postrm.sh")

    fpm "${common[@]}" -n device-chronicle --description "$app_description" -C "$root" \
        -t deb -v "$deb_version" -a "$deb_arch" --deb-user root --deb-group root \
        --deb-no-default-config-files --conflicts device-chronicle-agent "${deb_args[@]}" \
        -p "$dist/device-chronicle_${deb_version}_${deb_arch}.deb" .
    fpm "${common[@]}" -n device-chronicle-agent --description "$agent_description" -C "$agent_root" \
        -t deb -v "$deb_version" -a "$deb_arch" --deb-user root --deb-group root \
        --deb-no-default-config-files --conflicts device-chronicle "${scripts[@]}" "${agent_deb_args[@]}" \
        -p "$dist/device-chronicle-agent_${deb_version}_${deb_arch}.deb" .
    fpm "${common[@]}" -n device-chronicle --description "$app_description" -C "$root" \
        -t rpm -v "$numeric" --iteration "$rpm_iteration" -a "$rpm_arch" \
        --rpm-user root --rpm-group root --conflicts device-chronicle-agent "${rpm_args[@]}" \
        -p "$dist/device-chronicle-$numeric-$rpm_iteration.$rpm_arch.rpm" .
    fpm "${common[@]}" -n device-chronicle-agent --description "$agent_description" -C "$agent_root" \
        -t rpm -v "$numeric" --iteration "$rpm_iteration" -a "$rpm_arch" \
        --rpm-user root --rpm-group root --conflicts device-chronicle "${scripts[@]}" "${agent_rpm_args[@]}" \
        -p "$dist/device-chronicle-agent-$numeric-$rpm_iteration.$rpm_arch.rpm" .
}

windows_installer() {
    (cd "$data" && 7z a -bso0 "$dist/$name-portable.zip" .)
    sed "s/@VERSION@/$numeric/" "$client/installer/config/config.xml.in" > "$work/config/config.xml"
    cp "$client/installer/config/controlscript.qs" "$client/gui/chronicle.ico" "$work/config/"
    sed -e "s/@VERSION@/$numeric/" -e "s/@DATE@/$(date -u +%Y-%m-%d)/" \
        "$client/installer/packages/$id/meta/package.xml.in" > "$work/packages/$id/meta/package.xml"
    cp "$client/installer/packages/$id/meta/installscript.qs" "$work/packages/$id/meta/"
    "$binarycreator" --offline-only -c "$work/config/config.xml" -p "$work/packages" "$dist/$name-setup.exe"
}

case $(uname) in
    Darwin) macos_dmg ;;
    Linux)  linux_packages ;;
    *)      windows_installer ;;
esac

(cd "$dist" && { command -v sha256sum >/dev/null && sha256sum $(ls | grep -v '^SHA256SUMS') \
    || shasum -a 256 $(ls | grep -v '^SHA256SUMS'); } > "SHA256SUMS-$label.txt")
ls -l "$dist"
