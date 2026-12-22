package hub

import (
	"encoding/json"
	"os"
	"path/filepath"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

func connect(t *testing.T, h *Hub, id string) *Session {
	t.Helper()
	s := &Session{Close: func() {}}
	require.NoError(t, h.Connect(Hello{DeviceID: id, Name: id}, s))
	return s
}

func sample(n int) json.RawMessage {
	data, _ := json.Marshal(map[string]int{"ts": n})
	return data
}

func TestRetentionTrimsOldSamples(t *testing.T) {
	h, err := New("")
	require.NoError(t, err)
	now := time.Unix(1000, 0)
	h.now = func() time.Time { return now }
	s := connect(t, h, "a")

	h.Publish("a", s, sample(1))
	now = now.Add(10 * time.Minute)
	h.Publish("a", s, sample(2))
	require.NoError(t, h.SetRetention(60))

	got, err := h.History("a")
	require.NoError(t, err)
	require.Len(t, got, 1)
	assert.JSONEq(t, `{"ts":2}`, string(got[0]))
}

func TestPointCap(t *testing.T) {
	h, _ := New("")
	s := connect(t, h, "a")
	for i := 0; i < maxPointsPerDevice+5; i++ {
		h.Publish("a", s, sample(i))
	}
	got, _ := h.History("a")
	assert.Len(t, got, maxPointsPerDevice)
}

func TestSlowViewerDoesNotBlock(t *testing.T) {
	h, _ := New("")
	s := connect(t, h, "a")
	v, _, err := h.Subscribe("a")
	require.NoError(t, err)

	done := make(chan struct{})
	go func() {
		for i := 0; i < viewerQueue*4; i++ {
			h.Publish("a", s, sample(i))
		}
		close(done)
	}()
	select {
	case <-done:
	case <-time.After(2 * time.Second):
		t.Fatal("publish blocked on a viewer that does not read")
	}
	assert.Len(t, v.C, viewerQueue)
}

func TestReplacedSessionIsClosedAndIgnored(t *testing.T) {
	h, _ := New("")
	closed := false
	old := &Session{Close: func() { closed = true }}
	require.NoError(t, h.Connect(Hello{DeviceID: "a", Name: "a"}, old))
	connect(t, h, "a")
	assert.True(t, closed)

	h.Publish("a", old, sample(1))
	h.Disconnect("a", old)
	got, _ := h.History("a")
	assert.Empty(t, got)
	assert.True(t, h.Devices()[0].Online)
}

func TestSettingsPersist(t *testing.T) {
	path := filepath.Join(t.TempDir(), "settings.json")
	h, err := New(path)
	require.NoError(t, err)
	connect(t, h, "a")
	_, err = h.Rename("a", "Desk")
	require.NoError(t, err)
	require.NoError(t, h.SetRetention(120))
	assert.ErrorIs(t, h.SetRetention(1), ErrRetention)

	again, err := New(path)
	require.NoError(t, err)
	assert.Equal(t, 120, again.Settings().RetentionSeconds)
	connect(t, again, "a")
	assert.Equal(t, "Desk", again.Devices()[0].Name)
}

func TestDeviceLimitEvictsOffline(t *testing.T) {
	h, _ := New("")
	var first *Session
	for i := 0; i < MaxDevices; i++ {
		s := connect(t, h, string(rune('A'+i%26))+string(rune('a'+i/26)))
		if i == 0 {
			first = s
		}
	}
	extra := Hello{DeviceID: "extra", Name: "extra"}
	assert.ErrorIs(t, h.Connect(extra, &Session{Close: func() {}}), ErrFull)
	h.Disconnect("Aa", first)
	assert.NoError(t, h.Connect(extra, &Session{Close: func() {}}))
}

func TestDeviceListCarriesLatestSampleOfOnlineDevices(t *testing.T) {
	h, _ := New("")
	withSample := connect(t, h, "a")
	connect(t, h, "b") // online, nothing sent yet
	gone := connect(t, h, "c")
	h.Publish("a", withSample, sample(1))
	h.Publish("a", withSample, sample(2))
	h.Publish("c", gone, sample(3))
	h.Disconnect("c", gone)

	latest := map[string]string{}
	for _, d := range h.Devices() {
		latest[d.ID] = string(d.Latest)
	}
	assert.JSONEq(t, `{"ts":2}`, latest["a"])
	assert.Empty(t, latest["b"])
	assert.Empty(t, latest["c"], "an offline device has no live reading")

	// One device message must not repeat a sample the viewer already has.
	h.mu.Lock()
	view := h.viewLocked("a", h.devices["a"])
	h.mu.Unlock()
	assert.Empty(t, view.Latest)
}

func TestRemove(t *testing.T) {
	dir := t.TempDir()
	h, err := New(filepath.Join(dir, "settings.json"))
	require.NoError(t, err)
	closed := false
	require.NoError(t, h.Connect(Hello{DeviceID: "a", Name: "a"}, &Session{Close: func() { closed = true }}))
	_, err = h.Rename("a", "Desk")
	require.NoError(t, err)
	v, _, err := h.Subscribe("a")
	require.NoError(t, err)

	// A regular file where a directory is expected makes every save fail.
	blocker := filepath.Join(dir, "blocker")
	require.NoError(t, os.WriteFile(blocker, nil, 0o644))
	good := h.path
	h.path = filepath.Join(blocker, "settings.json")

	require.Error(t, h.Remove("a"))
	require.Len(t, h.Devices(), 1)
	assert.Equal(t, "Desk", h.Devices()[0].Name)
	assert.False(t, closed)
	assert.Empty(t, v.C)

	h.path = good
	require.NoError(t, h.Remove("a"))
	assert.Empty(t, h.Devices())
	assert.True(t, closed)
	require.Len(t, v.C, 1)
	assert.JSONEq(t, `{"type":"removed"}`, string(<-v.C))
}
