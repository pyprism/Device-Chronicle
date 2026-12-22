#!/usr/bin/env bash
# Installs or upgrades the server as a systemd service. Run with sudo from the
# unpacked release archive, or from server/ after building.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
binary=${1:-}
if [[ -z $binary ]]; then
    for candidate in "$here/device-chronicle" "$here/../device-chronicle"; do
        if [[ -f $candidate ]]; then binary=$candidate; break; fi
    done
fi
[[ -f $binary ]] || { echo "usage: $0 [path-to-device-chronicle]" >&2; exit 1; }
[[ $EUID -eq 0 ]] || { echo "run with sudo" >&2; exit 1; }

install -D -m 755 "$binary" /usr/local/bin/device-chronicle
install -D -m 644 "$here/device-chronicle.service" /etc/systemd/system/device-chronicle.service
# Never overwrite the administrator's settings.
[[ -f /etc/device-chronicle/env ]] || install -D -m 644 "$here/env.example" /etc/device-chronicle/env
systemctl daemon-reload
systemctl enable device-chronicle
systemctl restart device-chronicle
systemctl --no-pager status device-chronicle
