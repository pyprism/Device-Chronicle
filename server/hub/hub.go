// Package hub keeps the device registry, the in-memory sample history and the
// dashboard subscribers.
package hub

import (
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"sort"
	"sync"
	"time"
)

const (
	ProtocolVersion = 2

	DefaultRetentionSeconds = 900
	MinRetentionSeconds     = 60
	MaxRetentionSeconds     = 86400

	MaxDevices         = 100
	maxPointsPerDevice = 10000
	maxBytesPerDevice  = 8 << 20
	viewerQueue        = 32
)

var (
	ErrNotFound  = errors.New("device not found")
	ErrFull      = errors.New("device limit reached")
	ErrRetention = errors.New("retention_seconds out of range")
)

// Hello is the first message of an agent connection.
type Hello struct {
	Type         string          `json:"type"`
	Protocol     int             `json:"protocol"`
	DeviceID     string          `json:"device_id"`
	Name         string          `json:"name"`
	OS           string          `json:"os"`
	Arch         string          `json:"arch"`
	AgentVersion string          `json:"agent_version"`
	IntervalMS   int             `json:"interval_ms"`
	Hardware     json.RawMessage `json:"hardware,omitempty"`
}

// Device is the public view of a registered device.
type Device struct {
	ID       string `json:"id"`
	Name     string `json:"name"`
	Online   bool   `json:"online"`
	LastSeen int64  `json:"last_seen"`
	Hello    Hello  `json:"hello"`
	// Latest is the newest sample. Only the device list fills it, and only for
	// online devices; messages to a single dashboard already carry samples.
	Latest json.RawMessage `json:"latest,omitempty"`
}

// Settings are changeable at runtime and persisted to disk.
type Settings struct {
	RetentionSeconds int               `json:"retention_seconds"`
	Names            map[string]string `json:"names,omitempty"`
}

type point struct {
	at   time.Time
	data json.RawMessage
}

type device struct {
	hello    Hello
	online   bool
	lastSeen time.Time
	points   []point
	bytes    int
	session  *Session
}

// Session is one agent connection. Close is called when it is replaced or the
// device is removed.
type Session struct {
	Close func()
}

// Viewer is one dashboard connection. Messages must be drained from C.
type Viewer struct {
	C  chan []byte
	id string
}

// Hub is safe for concurrent use.
type Hub struct {
	mu       sync.Mutex
	devices  map[string]*device
	viewers  map[string]map[*Viewer]struct{}
	settings Settings
	path     string
	now      func() time.Time
}

// New loads settings from path. An empty path keeps settings in memory only.
func New(path string) (*Hub, error) {
	h := &Hub{
		devices:  map[string]*device{},
		viewers:  map[string]map[*Viewer]struct{}{},
		settings: Settings{RetentionSeconds: DefaultRetentionSeconds},
		path:     path,
		now:      time.Now,
	}
	var loadErr error
	if path != "" {
		data, err := os.ReadFile(path)
		switch {
		case err == nil:
			var s Settings
			if err := json.Unmarshal(data, &s); err != nil {
				loadErr = err
			} else {
				if validRetention(s.RetentionSeconds) {
					h.settings.RetentionSeconds = s.RetentionSeconds
				}
				h.settings.Names = s.Names
			}
		case !errors.Is(err, os.ErrNotExist):
			loadErr = err
		}
	}
	if h.settings.Names == nil {
		h.settings.Names = map[string]string{}
	}
	return h, loadErr
}

func validRetention(s int) bool {
	return s >= MinRetentionSeconds && s <= MaxRetentionSeconds
}

// Connect registers an agent. An existing session for the same device is closed.
func (h *Hub) Connect(hello Hello, s *Session) error {
	h.mu.Lock()
	d := h.devices[hello.DeviceID]
	if d == nil {
		if len(h.devices) >= MaxDevices && !h.evictOfflineLocked() {
			h.mu.Unlock()
			return ErrFull
		}
		d = &device{}
		h.devices[hello.DeviceID] = d
	}
	old := d.session
	d.hello, d.session, d.online, d.lastSeen = hello, s, true, h.now()
	h.notifyDeviceLocked(hello.DeviceID, d)
	h.mu.Unlock()
	if old != nil {
		old.Close()
	}
	return nil
}

func (h *Hub) evictOfflineLocked() bool {
	var oldest string
	var at time.Time
	for id, d := range h.devices {
		if !d.online && (oldest == "" || d.lastSeen.Before(at)) {
			oldest, at = id, d.lastSeen
		}
	}
	if oldest == "" {
		return false
	}
	delete(h.devices, oldest)
	return true
}

// Disconnect marks the device offline if s is still its current session.
func (h *Hub) Disconnect(id string, s *Session) {
	h.mu.Lock()
	defer h.mu.Unlock()
	d := h.devices[id]
	if d == nil || d.session != s {
		return
	}
	d.session, d.online, d.lastSeen = nil, false, h.now()
	h.notifyDeviceLocked(id, d)
}

// Publish stores a sample and forwards it to viewers. Samples from a session
// that is no longer current are dropped.
func (h *Hub) Publish(id string, s *Session, sample json.RawMessage) {
	msg, err := json.Marshal(struct {
		Type   string          `json:"type"`
		Sample json.RawMessage `json:"sample"`
	}{"sample", sample})
	if err != nil {
		return
	}
	h.mu.Lock()
	defer h.mu.Unlock()
	d := h.devices[id]
	if d == nil || d.session != s {
		return
	}
	now := h.now()
	d.lastSeen = now
	d.points = append(d.points, point{now, sample})
	d.bytes += len(sample)
	h.trimLocked(d, now)
	h.sendLocked(id, msg)
}

func (h *Hub) trimLocked(d *device, now time.Time) {
	cutoff := now.Add(-time.Duration(h.settings.RetentionSeconds) * time.Second)
	drop := 0
	for drop < len(d.points) && (d.points[drop].at.Before(cutoff) ||
		len(d.points)-drop > maxPointsPerDevice || d.bytes > maxBytesPerDevice) {
		d.bytes -= len(d.points[drop].data)
		drop++
	}
	if drop > 0 {
		clear(d.points[:drop])
		d.points = d.points[drop:]
	}
}

// sendLocked never blocks: a slow viewer loses its oldest queued message.
func (h *Hub) sendLocked(id string, msg []byte) {
	for v := range h.viewers[id] {
		for {
			select {
			case v.C <- msg:
			default:
				select {
				case <-v.C:
				default:
				}
				continue
			}
			break
		}
	}
}

func (h *Hub) viewLocked(id string, d *device) Device {
	name := h.settings.Names[id]
	if name == "" {
		name = d.hello.Name
	}
	return Device{ID: id, Name: name, Online: d.online, LastSeen: d.lastSeen.UnixMilli(), Hello: d.hello}
}

func (h *Hub) notifyDeviceLocked(id string, d *device) {
	msg, err := json.Marshal(map[string]any{"type": "device", "device": h.viewLocked(id, d)})
	if err == nil {
		h.sendLocked(id, msg)
	}
}

func (h *Hub) samplesLocked(d *device) []json.RawMessage {
	h.trimLocked(d, h.now())
	out := make([]json.RawMessage, len(d.points))
	for i, p := range d.points {
		out[i] = p.data
	}
	return out
}

// Subscribe registers a viewer and returns the snapshot message. Taking both
// under one lock means no sample is missed or duplicated.
func (h *Hub) Subscribe(id string) (*Viewer, []byte, error) {
	h.mu.Lock()
	defer h.mu.Unlock()
	d := h.devices[id]
	if d == nil {
		return nil, nil, ErrNotFound
	}
	snapshot, err := json.Marshal(map[string]any{
		"type": "snapshot", "device": h.viewLocked(id, d), "samples": h.samplesLocked(d),
	})
	if err != nil {
		return nil, nil, err
	}
	v := &Viewer{C: make(chan []byte, viewerQueue), id: id}
	if h.viewers[id] == nil {
		h.viewers[id] = map[*Viewer]struct{}{}
	}
	h.viewers[id][v] = struct{}{}
	return v, snapshot, nil
}

// Unsubscribe removes a viewer.
func (h *Hub) Unsubscribe(v *Viewer) {
	h.mu.Lock()
	defer h.mu.Unlock()
	delete(h.viewers[v.id], v)
	if len(h.viewers[v.id]) == 0 {
		delete(h.viewers, v.id)
	}
}

// Devices returns all devices sorted by name.
func (h *Hub) Devices() []Device {
	h.mu.Lock()
	defer h.mu.Unlock()
	out := make([]Device, 0, len(h.devices))
	for id, d := range h.devices {
		view := h.viewLocked(id, d)
		if d.online && len(d.points) > 0 {
			view.Latest = d.points[len(d.points)-1].data
		}
		out = append(out, view)
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].Name != out[j].Name {
			return out[i].Name < out[j].Name
		}
		return out[i].ID < out[j].ID
	})
	return out
}

// History returns the buffered samples of a device.
func (h *Hub) History(id string) ([]json.RawMessage, error) {
	h.mu.Lock()
	defer h.mu.Unlock()
	d := h.devices[id]
	if d == nil {
		return nil, ErrNotFound
	}
	return h.samplesLocked(d), nil
}

// Rename sets a display name. An empty name restores the agent's own name.
func (h *Hub) Rename(id, name string) (Device, error) {
	h.mu.Lock()
	defer h.mu.Unlock()
	d := h.devices[id]
	if d == nil {
		return Device{}, ErrNotFound
	}
	previous, had := h.settings.Names[id]
	if name == "" {
		delete(h.settings.Names, id)
	} else {
		h.settings.Names[id] = name
	}
	if err := h.saveLocked(); err != nil {
		if had {
			h.settings.Names[id] = previous
		} else {
			delete(h.settings.Names, id)
		}
		return Device{}, err
	}
	h.notifyDeviceLocked(id, d)
	return h.viewLocked(id, d), nil
}

// Remove forgets a device and its history. A running agent reconnects.
func (h *Hub) Remove(id string) error {
	h.mu.Lock()
	d := h.devices[id]
	if d == nil {
		h.mu.Unlock()
		return ErrNotFound
	}
	previous, had := h.settings.Names[id]
	delete(h.settings.Names, id)
	if err := h.saveLocked(); err != nil {
		if had {
			h.settings.Names[id] = previous
		}
		h.mu.Unlock()
		return err
	}
	delete(h.devices, id)
	h.sendLocked(id, []byte(`{"type":"removed"}`))
	session := d.session
	h.mu.Unlock()
	if session != nil {
		session.Close()
	}
	return nil
}

// Settings returns the current retention.
func (h *Hub) Settings() Settings {
	h.mu.Lock()
	defer h.mu.Unlock()
	return Settings{RetentionSeconds: h.settings.RetentionSeconds}
}

// SetRetention changes how long samples are kept.
func (h *Hub) SetRetention(seconds int) error {
	if !validRetention(seconds) {
		return ErrRetention
	}
	h.mu.Lock()
	defer h.mu.Unlock()
	previous := h.settings.RetentionSeconds
	h.settings.RetentionSeconds = seconds
	if err := h.saveLocked(); err != nil {
		h.settings.RetentionSeconds = previous
		return err
	}
	now := h.now()
	for _, d := range h.devices {
		h.trimLocked(d, now)
	}
	return nil
}

func (h *Hub) saveLocked() error {
	if h.path == "" {
		return nil
	}
	data, err := json.MarshalIndent(h.settings, "", "  ")
	if err != nil {
		return err
	}
	if err := os.MkdirAll(filepath.Dir(h.path), 0o755); err != nil {
		return err
	}
	tmp := h.path + ".tmp"
	if err := os.WriteFile(tmp, data, 0o644); err != nil {
		return err
	}
	return os.Rename(tmp, h.path)
}
