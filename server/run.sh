#!/usr/bin/env bash
# Run the server locally for development. Needs Go only, no Docker.
#
#   ./run.sh [server|demo|fake-agent|test|build] [-- extra args]
#
#   server       run the server in the foreground (default)
#   demo         run the server plus a fake agent, stop both with Ctrl-C
#   fake-agent   send made-up samples to a server that is already running
#   test         go vet and go test --race
#   build        build ./device-chronicle
#
# Environment (all optional):
#   SERVER_PORT   default 8000
#   BIND_ADDR     default 127.0.0.1 here, so a dev server is not open to the LAN
#   DATA_DIR      default server/.dev-data, so ./storage and real data stay untouched
#   DEBUG         true for gin debug mode
set -euo pipefail

cd "$(dirname "$0")"

export SERVER_PORT=${SERVER_PORT:-8000}
export BIND_ADDR=${BIND_ADDR:-127.0.0.1}
export DATA_DIR=${DATA_DIR:-$PWD/.dev-data}

action=${1:-server}
[[ $# -gt 0 ]] && shift
[[ ${1:-} == -- ]] && shift

url=ws://127.0.0.1:$SERVER_PORT/ws

case $action in
    server)
        echo "dashboard: http://127.0.0.1:$SERVER_PORT  data: $DATA_DIR" >&2
        exec go run . server "$@"
        ;;
    fake-agent)
        exec go run . fake-agent --server "$url" "$@"
        ;;
    demo)
        go build -o "$DATA_DIR/.demo-bin" .
        "$DATA_DIR/.demo-bin" server &
        server_pid=$!
        agent_pid=
        trap 'kill "$server_pid" ${agent_pid:+"$agent_pid"} 2>/dev/null || true' EXIT INT TERM
        for _ in $(seq 1 50); do
            curl -fsS "http://127.0.0.1:$SERVER_PORT/healthz" >/dev/null 2>&1 && break
            kill -0 "$server_pid" 2>/dev/null || { echo "server exited" >&2; exit 1; }
            sleep 0.2
        done
        echo "dashboard: http://127.0.0.1:$SERVER_PORT" >&2
        "$DATA_DIR/.demo-bin" fake-agent --server "$url" "$@" &
        agent_pid=$!
        wait "$server_pid"
        ;;
    test)
        go vet ./...
        go test --race -count=1 ./... "$@"
        ;;
    build)
        CGO_ENABLED=0 go build -o device-chronicle . "$@"
        echo "built $PWD/device-chronicle"
        ;;
    *)
        echo "usage: $0 [server|demo|fake-agent|test|build] [-- args]" >&2
        exit 2
        ;;
esac
