#!/bin/sh
# The settings in /etc/chronicle and the chronicle user are kept.
set -e
if [ -d /run/systemd/system ]; then
    systemctl daemon-reload || true
fi
