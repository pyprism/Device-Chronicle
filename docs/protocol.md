# Wire protocol, version 2

JSON text frames over WebSocket. The server and the agent must change together with this file.

## Rules

- All values are raw numbers in base units: bytes, bytes per second, °C, W, MHz, RPM, percent (0-100), seconds, milliseconds.
- A value that cannot be read is **omitted**. It is never sent as `0`, `null` or `""`.
- Unknown fields are ignored.
- A frame may be at most 256 KiB.

## Agent: `/ws`

The first frame must be `hello`. Every later frame is `sample`.

```json
{
  "type": "hello",
  "protocol": 2,
  "device_id": "3f6c0a1e-8a1b-4c2d-9e3f-000000000000",
  "name": "gaming-pc",
  "os": "linux",
  "arch": "x86_64",
  "agent_version": "2.0.0",
  "interval_ms": 2000,
  "hardware": {"cpu_model": "Example CPU", "cpu_cores": 8, "ram_bytes": 34359738368}
}
```

- `device_id`: 1-64 characters of `A-Z a-z 0-9 _ -`. Generated once and kept in the agent config.
- `name`: 1-64 characters.

If the server rejects a connection it sends `{"type":"error","reason":"..."}` and closes. A second connection with the same `device_id` replaces the first.

```json
{
  "type": "sample",
  "ts": 1766400000000,
  "cpu": {"usage_percent": 12.5, "cores_percent": [10, 15], "freq_mhz": 3200, "temp_c": 48, "load": [0.5, 0.4, 0.3]},
  "memory": {"total_bytes": 1, "used_bytes": 1, "available_bytes": 1, "swap_total_bytes": 1, "swap_used_bytes": 0},
  "disks": [{"name": "nvme0n1p2", "mount": "/", "total_bytes": 1, "used_bytes": 1}],
  "network": [{"name": "eth0", "rx_bytes_per_s": 1024, "tx_bytes_per_s": 512}],
  "gpus": [{
    "id": "0000:03:00.0", "vendor": "intel", "name": "Intel Arc", "driver": "xe",
    "utilization_percent": 40,
    "engines": [{"name": "rcs", "utilization_percent": 40}],
    "memory_used_bytes": 1, "memory_total_bytes": 2, "memory_shared": false,
    "temperatures": [{"name": "pkg", "temp_c": 55}],
    "power_w": 60, "freq_mhz": 2100, "fan_rpm": 900, "fan_percent": 30,
    "notes": ["utilization covers only this user's processes"]
  }],
  "sensors": [{"name": "nvme Composite", "temp_c": 40}],
  "system": {"uptime_s": 3600, "processes": 300},
  "process_usage": {
    "processes": [{"pid": 4100, "name": "postgres", "cpu_percent": 42.5, "memory_bytes": 6442450944}],
    "notes": []
  },
  "process_io": {
    "processes": [{"pid": 4100, "name": "postgres", "read_bytes_per_s": 8192, "write_bytes_per_s": 2048, "read_bytes": 1, "write_bytes": 1}],
    "notes": ["only this user's processes are visible; others need root"]
  },
  "unavailable": [{"metric": "cpu.temp_c", "reason": "no readable sensor"}]
}
```

`ts` is Unix time in milliseconds. Every section except `type` and `ts` is optional.
`vendor` is one of `intel`, `nvidia`, `amd`, `apple`, `other`.
`memory_shared` is true when the GPU uses system memory (Apple silicon, integrated GPUs).

`process_usage` is the CPU and memory of a few processes: the busiest on the CPU and the largest in memory, at most 16 in all. `cpu_percent` is 100 for one full core, so it can exceed 100; it is omitted for a process seen for the first time. `memory_bytes` is resident memory (on macOS the memory footprint that Activity Monitor shows). `name` is the program name only, never its command line. `notes` explain limits, such as processes the agent may not read. The section is left out when the agent has it turned off.

`process_io` is the disk activity of the busiest processes: a few that are busiest right now and a few that moved the most data in total, at most 16 in all. `read_bytes` and `write_bytes` are totals since the process started. The rates are omitted for a process seen for the first time. `name` is the program name only, never its command line. `notes` explain limits, such as processes the agent is not allowed to read. On Windows the counters include all I/O of the process, not only disk. The section is left out when the agent has it turned off.

## Dashboard: `/ws/dashboard/{device_id}`

Server to browser only:

```json
{"type": "snapshot", "device": {}, "samples": []}
{"type": "device", "device": {}}
{"type": "sample", "sample": {}}
```

`{"type": "removed"}` is sent when the device is deleted. `snapshot` is sent once on connect. `device` is sent when the device changes (online state, name).

A `device` object:

```json
{"id": "...", "name": "...", "online": true, "last_seen": 1766400000000, "hello": {}}
```

`GET /api/v1/devices` also adds `"latest": {sample}` to each online device that has sent a sample, so a list can show current values. It is left out of `snapshot` and `device` messages.

## REST

| Method | Path | Body / result |
| --- | --- | --- |
| GET | `/api/v1/devices` | `{"devices":[device]}` |
| PATCH | `/api/v1/devices/{id}` | `{"name":"..."}`; empty string restores the agent's name |
| DELETE | `/api/v1/devices/{id}` | 204 |
| GET | `/api/v1/devices/{id}/history` | `{"samples":[sample]}` |
| GET | `/api/v1/settings` | `{"retention_seconds":900}` |
| PUT | `/api/v1/settings` | same shape, 60 to 86400 |
| GET | `/healthz` | `{"status":"ok","protocol":2}` |

Requests that change state need `Content-Type: application/json` (not for DELETE). A request with an `Origin` header is accepted only if it matches the server's host or `ALLOWED_ORIGINS`. There is no authentication.
