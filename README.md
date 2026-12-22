# Device Chronicle [![Client](https://github.com/pyprism/Device-Chronicle/actions/workflows/client.yaml/badge.svg)](https://github.com/pyprism/Device-Chronicle/actions/workflows/client.yaml) [![Server](https://github.com/pyprism/Device-Chronicle/actions/workflows/server.yaml/badge.svg)](https://github.com/pyprism/Device-Chronicle/actions/workflows/server.yaml)

Realtime system monitoring for a homelab. A small agent on each machine sends metrics to a server, which shows them in a web dashboard.

> **No authentication.** Device Chronicle is meant for a trusted local network. Anyone who can reach the server can read the metrics and change its settings. Do not expose it to the internet.

## Features

- CPU, memory, swap, disks, network, temperatures and uptime
- GPU monitoring for Intel (including Arc), NVIDIA, AMD and Apple silicon
- Processes: CPU and memory use, and disk activity, by program
- Live dashboard: a fleet overview with search and sort, and a page per device with status-colored gauges, per-core load, time ranges, pause, JSON export, rename, light and dark themes, and a layout that works on a phone. History is short and kept in the server's memory.
- Desktop app to configure the agent and the server, plus a headless agent
- Linux (x86_64, arm64), Windows (x86_64) and macOS

## Screenshots

These show made-up data from `go run . fake-agent`.

![Overview of all devices](docs/screenshots/overview.png)

![A device page](docs/screenshots/device.png)

| Dark theme | On a phone | Server settings in the app |
| --- | --- | --- |
| <img src="docs/screenshots/device-dark.png" width="360" alt="Device page in the dark theme"> | <img src="docs/screenshots/mobile.png" width="160" alt="Device page on a phone"> | <img src="docs/screenshots/gui-server.png" width="360" alt="The Server tab of the app"> |

## Server

Run it [with Docker](#with-docker) or [as a single binary](#without-docker). Both need no database.

### With Docker

```bash
cd server
cp .env_example .env          # edit if needed
docker compose -f docker-compose.production.yaml up -d --build
```

Open `http://SERVER_IP:8000`.

Each release also publishes an image for `linux/amd64` and `linux/arm64`, so you can skip the build:

```bash
docker run -d --name device-chronicle -p 8000:8000 \
  -v device-chronicle:/app/storage \
  ghcr.io/pyprism/device-chronicle:latest /app/main server
```

### Without Docker

The server is one self-contained binary; the dashboard is built into it.

**Linux with systemd.** Download `device-chronicle-server-<version>-linux-<arch>.tar.gz` (`amd64`, `arm64` or `armv7`) from the [releases page](https://github.com/pyprism/Device-Chronicle/releases), then:

```bash
mkdir device-chronicle && tar -xzf device-chronicle-server-*.tar.gz -C device-chronicle
sudo device-chronicle/install.sh
```

This installs `/usr/local/bin/device-chronicle`, a `device-chronicle` service that starts at boot, and `/etc/device-chronicle/env`. Settings are kept in `/var/lib/device-chronicle`.

```bash
sudoedit /etc/device-chronicle/env && sudo systemctl restart device-chronicle   # configure
journalctl -u device-chronicle -f                                                # logs
```

To upgrade, run the new archive's `install.sh`; your `env` file is kept. If the machine has a firewall, allow the port (for example `sudo ufw allow 8000/tcp`).

**Build from source** instead (Go 1.26 or newer):

```bash
cd server
CGO_ENABLED=0 go build -o device-chronicle .
sudo deploy/install.sh
```

**Windows, macOS or without systemd.** Unpack the archive for your system (or build as above) and run:

```bash
./device-chronicle server
```

It reads the environment variables below (not a `.env` file) and writes to `./storage` unless `DATA_DIR` is set. Service managers and schedulers start programs in system folders, so set `DATA_DIR` to an absolute path there. To start it at boot use your system's own tool, such as Task Scheduler or launchd. The macOS binary is unsigned.

### Configuration

| Variable | Default | Meaning |
| --- | --- | --- |
| `SERVER_PORT` | `8000` | Port |
| `BIND_ADDR` | all interfaces | Address to listen on (with compose: the published host address). Use `127.0.0.1` behind a reverse proxy. |
| `DATA_DIR` | `storage` | Where settings and logs are written |
| `LOG_FILE` | `$DATA_DIR/logs/server.log` | Set but empty: log to stdout only |
| `ALLOWED_ORIGINS` | empty | Extra browser origins. Needed if a proxy changes the `Host` header. |
| `TIMEZONE` | `UTC` | Container time zone |

Behind a reverse proxy, forward WebSocket upgrades for `/ws` and `/ws/dashboard/`, and pass the original `Host` header.

History is lost on restart. Its length (15 minutes by default) is set in the desktop app.

## Client

Download the package for your system from the [releases page](https://github.com/pyprism/Device-Chronicle/releases):

| System | File | Install |
| --- | --- | --- |
| Windows (x86_64) | `device-chronicle-<version>-windows-x86_64-setup.exe` | Run it |
| macOS (Apple silicon and Intel) | `device-chronicle-<version>-macos-universal.dmg` | Open it and drag **Device Chronicle** to Applications |
| Debian, Ubuntu and similar (amd64, arm64) | `device-chronicle_<version>_<arch>.deb` | `sudo apt install ./device-chronicle_*.deb` |
| Fedora, RHEL, openSUSE and similar (x86_64, aarch64) | `device-chronicle-<version>-<n>.<arch>.rpm` | `sudo dnf install ./device-chronicle-[0-9]*.rpm` |

Then open **Device Chronicle** and enter the server URL and a device name on the **Connection** tab (*Test connection* checks it). The first time the app opens it installs autostart and starts the agent, so the agent runs in the background and at every login. *Remove autostart* on the **Service** tab turns that off, and the app then leaves it off. The window's bottom right shows the version; a local build shows `dev`.

![The Connection tab](docs/screenshots/gui-connection.png)

The builds are **not code signed**:

- Windows SmartScreen: *More info* → *Run anyway*.
- macOS: after the first blocked launch, allow it in *System Settings* → *Privacy & Security* → *Open Anyway*. Or run `xattr -dr com.apple.quarantine "/Applications/Device Chronicle.app"`.
- Linux: the package brings its own Qt into `/opt/device-chronicle` and depends on the system's X11 and OpenGL libraries, which the package manager installs. `chronicle-gui` and `chronicle-agent` are put on your `PATH`.

To upgrade, install the newer package over the old one (Windows: run the new setup; macOS: replace the app). Your settings are kept. To remove the app, first press *Remove autostart*, because the autostart entry belongs to your user and a package removal cannot reach it.

### Headless machines

For a Raspberry Pi, a NAS or any server without a screen, use the **headless agent package**: `device-chronicle-agent_<version>_<arch>.deb` or `device-chronicle-agent-<version>-<n>.<arch>.rpm`. It holds only the agent (no desktop libraries) and runs it as a system service under its own `chronicle` user. It needs a 64-bit system (amd64 or arm64; 32-bit ARM is not supported) and systemd.

```bash
sudo apt install ./device-chronicle-agent_*.deb      # or: sudo dnf install ./device-chronicle-agent-*.rpm
sudo chronicle-agentctl --set server_url=http://SERVER_IP:8000 --set device_name=pi
sudo systemctl enable --now chronicle-agent          # starts now and at every boot
```

`chronicle-agentctl` runs the agent as the service's user on the service's settings file, `/etc/chronicle/agent.json`, so the same command also does `--show-config`, `--once` (print one sample, sending nothing) and `--status`. After changing settings, run `sudo systemctl restart chronicle-agent`. Logs are in `journalctl -u chronicle-agent`. Because the service is an ordinary user, it sees only that user's processes in the disk-activity table; CPU and memory cover everything.

This package and the desktop package replace each other, so install one of them on a machine. To upgrade, install the newer package; the settings in `/etc/chronicle` are kept, also when you remove the package.

On other systems, or to run the agent as your own user, unpack the `portable` archive and use the commands below. The agent runs without desktop libraries:

```bash
./chronicle-agent --set server_url=http://SERVER_IP:8000 --set device_name=nas
./chronicle-agent --install-service
loginctl enable-linger "$USER"   # Linux: keep running with nobody logged in
```

Other options: `--show-config`, `--once` (print one sample), `--status`, `--uninstall-service`.
On Linux the programs are in `bin/`. Install autostart again if you move them.

The config file is `chronicle/agent.json` in your user config folder (`~/.config` on Linux, `~/Library/Preferences` on macOS, `%LOCALAPPDATA%` on Windows).

### Processes

The device page lists the busiest processes on the CPU, the largest in memory, and which ones read and write the most. Turn each off with *CPU and memory by process* and *Disk activity by process* on the **Metrics** tab. CPU is 100% per core, as in `top`. Limits:

- Linux: CPU and memory cover all processes. Disk activity covers only your own unless the agent runs as root.
- macOS: only your own processes are visible unless the agent runs as root. The dashboard says so.
- Windows: the counters cover all I/O of a process, including network and devices, not only disk.
- Anyone who can open the dashboard sees process names (not command lines).

### GPU support

| GPU | Source | Limits |
| --- | --- | --- |
| NVIDIA (Linux, Windows) | NVML from the driver | Proprietary driver required |
| AMD (Linux) | sysfs | |
| Intel (Linux) | sysfs; Level Zero if installed | Without Level Zero, usage and memory cover only your own processes, and total VRAM is unknown |
| Any (Windows) | DXGI and performance counters | No temperature or power, except through NVML or Level Zero |
| Apple silicon | I/O Registry | No temperature, power or clock |

CPU temperature is not available on Windows and macOS. Anything that cannot be read is listed on the device's dashboard page rather than shown as zero.

## Upgrading from 1.x

The Go client is gone and the protocol changed, so update server and clients together. Remove the old client first:

```bash
systemctl --user disable --now chronicle-client
rm ~/.local/bin/chronicle-client ~/.config/systemd/user/chronicle-client.service
rm -r ~/.config/chronicle-client
```

The client is no longer built for 32-bit ARM. The server still is (`armv7`).

## Development

| Workflow | When | Does |
| --- | --- | --- |
| Server | push, pull request | Go vet and tests, Docker image build, systemd install check |
| Client | push, pull request | Build and test on Linux x86_64 and arm64, Windows, macOS |
| Client packages | release published | `.exe`, `.dmg`, `.deb`, `.rpm` and portable archives attached to the release; the tag sets the version |
| Server release | release published | Server binaries attached to the release, image pushed to `ghcr.io` |

See [AGENTS.md](AGENTS.md), [docs/protocol.md](docs/protocol.md) and [plan.md](plan.md). To try the dashboard without an agent, run `go run . fake-agent` in `server/` next to a running server.

## Why Device Chronicle exists

It started as a way to watch temperatures, CPU and memory of a Linux gaming "potato PC" from a phone or tablet, without tabbing out of the game.

## License

MIT. Qt is used under the LGPL and linked dynamically. Level Zero headers are MIT (Intel).

Icon credit: [Icon by Iconic Panda](https://www.freepik.com/icon/torah_11288355)
