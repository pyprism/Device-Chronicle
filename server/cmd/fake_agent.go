package cmd

import (
	"encoding/json"
	"fmt"
	"hash/fnv"
	"math"
	"math/rand/v2"
	"time"

	"device-chronicle-server/hub"

	"github.com/gorilla/websocket"
	"github.com/spf13/cobra"
)

const gib int64 = 1 << 30

type fakeDisk struct {
	mount, name string
	totalGiB    int64
	usedPercent float64
}

type fakeProc struct {
	name        string
	cpu         float64 // percent of one core at its peak
	memoryMiB   int64
	readKiBps   int64
	writeKiBps  int64
	totalReadGi int64
}

// fakeProfile makes a device look like a real kind of machine, for demos and screenshots.
type fakeProfile struct {
	os, arch, cpuModel string
	cores              int
	ramGiB             int64
	baseCPU, swing     float64 // average and swing of CPU usage, percent
	memPercent         float64
	temps              bool
	gpuVendor, gpuName string
	gpuShared          bool
	gpuMemGiB          int64
	disks              []fakeDisk
	procs              []fakeProc
}

var fakeProfiles = map[string]fakeProfile{
	"nas": {os: "linux", arch: "x86_64", cpuModel: "Intel N100", cores: 4, ramGiB: 16, baseCPU: 22, swing: 15,
		memPercent: 58, temps: true, gpuVendor: "intel", gpuName: "Intel UHD Graphics", gpuShared: true,
		disks: []fakeDisk{{"/", "nvme0n1p2", 500, 34}, {"/mnt/tank", "md0", 36000, 71}},
		procs: []fakeProc{{"plex", 55, 1800, 9000, 300, 4200}, {"qbittorrent-nox", 14, 900, 2000, 24000, 9800},
			{"postgres", 9, 1200, 1500, 4200, 700}, {"smbd", 6, 220, 6000, 14000, 2500}}},
	"desktop": {os: "windows", arch: "x86_64", cpuModel: "AMD Ryzen 7 7800X3D", cores: 16, ramGiB: 32, baseCPU: 38, swing: 30,
		memPercent: 64, gpuVendor: "nvidia", gpuName: "NVIDIA GeForce RTX 4070", gpuMemGiB: 12,
		disks: []fakeDisk{{"C:\\", "Samsung 990 Pro", 2000, 61}, {"D:\\", "WD Black SN850X", 4000, 88}},
		procs: []fakeProc{{"cyberpunk2077.exe", 190, 9400, 30000, 2000, 310}, {"chrome.exe", 45, 3200, 1200, 1800, 120},
			{"obs64.exe", 28, 1100, 100, 12000, 40}, {"Discord.exe", 12, 640, 80, 90, 12}}},
	"mac": {os: "macos", arch: "arm64", cpuModel: "Apple M4", cores: 10, ramGiB: 16, baseCPU: 26, swing: 18,
		memPercent: 71, gpuVendor: "apple", gpuName: "Apple M4", gpuShared: true,
		disks: []fakeDisk{{"/", "disk3s1s1", 228, 52}},
		procs: []fakeProc{{"Xcode", 60, 3100, 8000, 6000, 180}, {"Safari", 22, 1400, 900, 400, 60},
			{"Slack", 9, 820, 100, 200, 9}, {"mds_stores", 7, 180, 4000, 9000, 55}}},
	"pi": {os: "linux", arch: "aarch64", cpuModel: "Raspberry Pi 5 (Cortex-A76)", cores: 4, ramGiB: 8, baseCPU: 9, swing: 6,
		memPercent: 34, temps: true,
		disks: []fakeDisk{{"/", "mmcblk0p2", 64, 42}},
		procs: []fakeProc{{"pihole-FTL", 8, 90, 100, 800, 12}, {"unbound", 3, 60, 10, 40, 2}, {"homeassistant", 12, 520, 300, 1500, 21}}},
	"arc": {os: "linux", arch: "x86_64", cpuModel: "Intel Core i5-13400", cores: 16, ramGiB: 64, baseCPU: 44, swing: 35,
		memPercent: 49, temps: true, gpuVendor: "intel", gpuName: "Intel Arc A770", gpuMemGiB: 16,
		disks: []fakeDisk{{"/", "nvme0n1p2", 1000, 47}, {"/data", "sda1", 8000, 93}},
		procs: []fakeProc{{"ffmpeg", 380, 2400, 90000, 41000, 1900}, {"jellyfin", 40, 1500, 20000, 800, 3300},
			{"dockerd", 16, 700, 3000, 5000, 260}, {"restic", 22, 800, 60000, 2000, 5200}}},
}

func init() {
	var url, name, profile string
	fake := &cobra.Command{
		Use:   "fake-agent",
		Short: "Send made-up samples to a server, for development and screenshots",
		RunE: func(cmd *cobra.Command, args []string) error {
			p, ok := fakeProfiles[profile]
			if !ok {
				return fmt.Errorf("unknown profile %q: use nas, desktop, mac, pi or arc", profile)
			}
			sum := fnv.New32a()
			_, _ = sum.Write([]byte(name))
			phase := float64(sum.Sum32()%628) / 100
			conn, _, err := websocket.DefaultDialer.Dial(url, nil)
			if err != nil {
				return err
			}
			defer conn.Close()
			hardware, _ := json.Marshal(map[string]any{"cpu_model": p.cpuModel, "cpu_cores": p.cores, "ram_bytes": p.ramGiB * gib})
			err = conn.WriteJSON(hub.Hello{Type: "hello", Protocol: hub.ProtocolVersion,
				DeviceID: "fake-" + name, Name: name, OS: p.os, Arch: p.arch,
				AgentVersion: "dev", IntervalMS: 1000, Hardware: hardware})
			if err != nil {
				return err
			}
			closed := make(chan error, 1)
			go func() { // read so that pings are answered
				for {
					if _, _, err := conn.ReadMessage(); err != nil {
						closed <- err
						return
					}
				}
			}()
			ticker := time.NewTicker(time.Second)
			defer ticker.Stop()
			for i := 0; ; i++ {
				select {
				case err := <-closed:
					return err
				case <-ticker.C:
					if err := conn.WriteJSON(fakeSample(p, phase, i)); err != nil {
						return err
					}
				}
			}
		},
	}
	fake.Flags().StringVar(&url, "server", "ws://127.0.0.1:8000/ws", "agent WebSocket URL")
	fake.Flags().StringVar(&name, "name", "demo", "device name")
	fake.Flags().StringVar(&profile, "profile", "nas", "kind of machine: nas, desktop, mac, pi or arc")
	RootCmd.AddCommand(fake)
}

// fakeProcess gives a process whose rates wobble and whose totals keep growing.
func fakeProcess(pid int, name string, i int, readRate, writeRate int64, phase int, readBase, writeBase int64) map[string]any {
	wobble := 0.6 + 0.4*math.Sin(float64(i)/7+float64(phase))
	read, write := int64(float64(readRate)*wobble), int64(float64(writeRate)*wobble)
	return map[string]any{"pid": pid, "name": name,
		"read_bytes_per_s": read, "write_bytes_per_s": write,
		"read_bytes": readBase + int64(i)*readRate, "write_bytes": writeBase + int64(i)*writeRate}
}

func fakeSample(p fakeProfile, phase float64, i int) map[string]any {
	t := float64(i)/25 + phase
	// CPU follows a slow wave plus a faster one, so the charts are not plain sine curves.
	load := math.Max(2, math.Min(99, p.baseCPU+p.swing*math.Sin(t)+p.swing/3*math.Sin(t*4.3)+rand.Float64()*4))
	cores := make([]float64, p.cores)
	for c := range cores {
		cores[c] = math.Max(0, math.Min(100, load+14*math.Sin(t*2+float64(c))+rand.Float64()*6-3))
	}
	ram := p.ramGiB * gib
	used := int64(float64(ram) * (p.memPercent + 4*math.Sin(t/3)) / 100)
	sample := map[string]any{
		"type": "sample", "ts": time.Now().UnixMilli(),
		"cpu":    map[string]any{"usage_percent": load, "cores_percent": cores, "load": []float64{load / 25, load / 28, load / 33}},
		"memory": map[string]any{"total_bytes": ram, "used_bytes": used, "available_bytes": ram - used, "swap_total_bytes": 4 * gib, "swap_used_bytes": gib / 3},
		"network": []any{map[string]any{"name": "eth0",
			"rx_bytes_per_s": int(3e6 * (1 + math.Sin(t*1.7)) * rand.Float64()), "tx_bytes_per_s": int(7e5 * (1 + math.Sin(t*2.3+1)) * rand.Float64())}},
		"system": map[string]any{"uptime_s": 86400*9 + 3600*5 + i, "processes": 180 + p.cores*12},
	}
	disks := make([]any, 0, len(p.disks))
	for _, d := range p.disks {
		disks = append(disks, map[string]any{"name": d.name, "mount": d.mount,
			"total_bytes": d.totalGiB * gib, "used_bytes": int64(float64(d.totalGiB*gib) * d.usedPercent / 100)})
	}
	sample["disks"] = disks
	if p.os != "macos" {
		sample["cpu"].(map[string]any)["freq_mhz"] = 3200 + 900*math.Sin(t*1.1)
	}
	if p.temps {
		sample["cpu"].(map[string]any)["temp_c"] = 38 + load*0.38
		sample["sensors"] = []any{map[string]any{"name": "nvme Composite", "temp_c": 41 + 4*math.Sin(t/2)},
			map[string]any{"name": "acpitz", "temp_c": 36 + load*0.1}}
	}
	if p.gpuName != "" {
		gpuLoad := math.Max(1, math.Min(99, load*0.9+10*math.Sin(t*3.1)))
		gpu := map[string]any{"id": "0000:03:00.0", "vendor": p.gpuVendor, "name": p.gpuName, "utilization_percent": gpuLoad}
		switch {
		case p.gpuShared:
			gpu["memory_used_bytes"] = int64(float64(ram) * 0.05)
			gpu["memory_total_bytes"] = ram
			gpu["memory_shared"] = true
		default:
			gpu["memory_used_bytes"] = int64(float64(p.gpuMemGiB*gib) * (0.35 + gpuLoad/200))
			gpu["memory_total_bytes"] = p.gpuMemGiB * gib
			gpu["power_w"] = 30 + gpuLoad*1.6
			gpu["freq_mhz"] = 1400 + gpuLoad*9
			gpu["fan_percent"] = 25 + gpuLoad/2
			gpu["temperatures"] = []any{map[string]any{"name": "gpu", "temp_c": 45 + gpuLoad*0.35}}
		}
		if p.gpuVendor == "intel" && !p.gpuShared {
			gpu["driver"] = "xe"
			gpu["engines"] = []any{map[string]any{"name": "rcs", "utilization_percent": gpuLoad},
				map[string]any{"name": "ccs", "utilization_percent": gpuLoad / 3},
				map[string]any{"name": "vcs", "utilization_percent": math.Max(0, gpuLoad-20)}}
		}
		sample["gpus"] = []any{gpu}
	}
	usage := make([]any, 0, len(p.procs))
	io := make([]any, 0, len(p.procs))
	for n, proc := range p.procs {
		wobble := 0.55 + 0.45*math.Sin(t*1.3+float64(n)*1.9)
		usage = append(usage, map[string]any{"pid": 900 + n*137, "name": proc.name,
			"cpu_percent": proc.cpu * wobble, "memory_bytes": proc.memoryMiB << 20})
		io = append(io, fakeProcess(900+n*137, proc.name, i, proc.readKiBps<<10, proc.writeKiBps<<10, n,
			proc.totalReadGi*gib, proc.totalReadGi*gib/4))
	}
	sample["process_usage"] = map[string]any{"processes": usage}
	sample["process_io"] = map[string]any{"processes": io}
	return sample
}
