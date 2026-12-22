#!/usr/bin/env bash
# Build and run the client locally for development.
#
#   ./run.sh [gui|agent|test|build] [-- extra args for the program]
#
#   gui     build, then open the GUI            (default)
#   agent   build, then run the headless agent in the foreground
#   test    build, then run the unit tests
#   build   only build
#
# Environment:
#   QT_PREFIX    Qt install to use (the folder holding lib/cmake). Needs QtWebSockets.
#   BUILD_TYPE   CMake build type, default Debug
#   BUILD_DIR    default client/build-dev
#   SERVER_URL   if set, the dev config points at it, e.g. http://127.0.0.1:8000
#
# A separate config file is used, so your real settings are never touched.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
build_dir=${BUILD_DIR:-$here/build-dev}
build_type=${BUILD_TYPE:-Debug}
config=$build_dir/dev-config.json

action=${1:-gui}
[[ $# -gt 0 ]] && shift
[[ ${1:-} == -- ]] && shift

# Without QT_PREFIX, look for a Qt from the Qt installer that has QtWebSockets. Homebrew's often lacks it.
if [[ -z ${QT_PREFIX:-} ]]; then
    for dir in "$HOME"/Qt/*/*/ /opt/Qt/*/*/ /usr/local/Qt*/*/*/ "/c/Qt"/*/*/; do
        if [[ -f ${dir}lib/cmake/Qt6WebSockets/Qt6WebSocketsConfig.cmake ]]; then
            QT_PREFIX=${dir%/}   # the glob sorts versions, so the last match is the newest
        fi
    done
    [[ -n ${QT_PREFIX:-} ]] && echo "using Qt at $QT_PREFIX" >&2
fi

cmake_args=(-S "$here" -B "$build_dir" -DCMAKE_BUILD_TYPE="$build_type")
[[ -n ${QT_PREFIX:-} ]] && cmake_args+=(-DCMAKE_PREFIX_PATH="$QT_PREFIX")
if command -v ninja >/dev/null 2>&1; then cmake_args+=(-G Ninja); fi
# A different generator for an existing build dir is an error, so only choose one the first time.
[[ -f $build_dir/CMakeCache.txt ]] && cmake_args=(-S "$here" -B "$build_dir" -DCMAKE_BUILD_TYPE="$build_type" ${QT_PREFIX:+-DCMAKE_PREFIX_PATH="$QT_PREFIX"})

jobs=$( (nproc || sysctl -n hw.ncpu) 2>/dev/null || echo 4)

build() {
    # A first run without QtWebSockets caches the wrong Qt; forget it when the prefix is known.
    [[ -n ${QT_PREFIX:-} ]] && cmake_args+=(-UQt6_DIR -UQt6*_DIR)
    cmake "${cmake_args[@]}" || {
        echo "configure failed. Qt 6.8+ with QtWebSockets is needed: set QT_PREFIX to its folder." >&2
        exit 1
    }
    cmake --build "$build_dir" --parallel "$jobs"
}

agent_bin() { find "$build_dir" -maxdepth 2 -type f -name chronicle-agent -perm -u+x | head -1; }

gui_cmd() {
    if [[ $(uname) == Darwin ]]; then
        echo "$build_dir/Device Chronicle.app/Contents/MacOS/Device Chronicle"
    else
        echo "$build_dir/chronicle-gui"
    fi
}

seed_config() {
    mkdir -p "$build_dir"
    local agent
    agent=$(agent_bin)
    [[ -n $agent ]] || { echo "chronicle-agent not found in $build_dir" >&2; exit 1; }
    if [[ -n ${SERVER_URL:-} ]]; then
        "$agent" --config "$config" --set "server_url=$SERVER_URL" >/dev/null
    fi
}

case $action in
    build)
        build
        ;;
    test)
        build
        ctest --test-dir "$build_dir" --output-on-failure "$@"
        ;;
    agent)
        build
        seed_config
        echo "config: $config" >&2
        exec "$(agent_bin)" --config "$config" "$@"
        ;;
    gui)
        build
        seed_config
        echo "config: $config" >&2
        exec "$(gui_cmd)" --config "$config" "$@"
        ;;
    *)
        echo "usage: $0 [gui|agent|test|build] [-- args]" >&2
        exit 2
        ;;
esac
