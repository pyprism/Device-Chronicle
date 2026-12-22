#!/bin/sh
# Debian passes "remove" or "upgrade"; RPM passes 0 (erase) or 1 (upgrade).
set -e
case "$1" in
    remove|0)
        if [ -d /run/systemd/system ]; then
            systemctl disable --now chronicle-agent.service || true
        fi
        ;;
esac
