#!/bin/sh
# After install and after upgrade (Debian and RPM both run this).
set -e

if ! getent passwd chronicle >/dev/null 2>&1; then
    useradd --system --user-group --no-create-home --home-dir /nonexistent \
        --shell /usr/sbin/nologin chronicle
fi
# The agent saves its generated device ID here, so the service user owns it.
install -d -o chronicle -g chronicle -m 0750 /etc/chronicle

if [ -d /run/systemd/system ]; then
    systemctl daemon-reload || true
    # Restarts an agent that was running (an upgrade) and does nothing on a first install.
    systemctl try-restart chronicle-agent.service || true
fi

if [ ! -s /etc/chronicle/agent.json ]; then
    cat <<'MESSAGE'

Device Chronicle agent is installed but not started. Set the server and start it:

  sudo chronicle-agentctl --set server_url=http://SERVER_IP:8000 --set device_name=$(hostname)
  sudo systemctl enable --now chronicle-agent

MESSAGE
fi
