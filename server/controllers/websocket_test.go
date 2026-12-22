package controllers

import (
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"
	"time"

	"device-chronicle-server/hub"
	"device-chronicle-server/web"

	"github.com/gin-gonic/gin"
	"github.com/gorilla/websocket"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
	"go.uber.org/zap"
)

type fixture struct {
	app    *Server
	server *httptest.Server
}

// newFixture uses the real route table, so tests cannot drift from it.
func newFixture(t *testing.T) fixture {
	t.Helper()
	gin.SetMode(gin.TestMode)
	h, err := hub.New("")
	require.NoError(t, err)
	app := NewServer(h, zap.NewNop(), []string{"http://allowed.example"})
	router := gin.New()
	require.NoError(t, web.Register(router))
	app.Routes(router)
	server := httptest.NewServer(router)
	t.Cleanup(server.Close)
	return fixture{app, server}
}

func (f fixture) dial(t *testing.T, path string, header http.Header) (*websocket.Conn, error) {
	t.Helper()
	conn, _, err := websocket.DefaultDialer.Dial("ws"+strings.TrimPrefix(f.server.URL, "http")+path, header)
	if conn != nil {
		t.Cleanup(func() { _ = conn.Close() })
	}
	return conn, err
}

func (f fixture) agent(t *testing.T, id string) *websocket.Conn {
	t.Helper()
	conn, err := f.dial(t, "/ws", nil)
	require.NoError(t, err)
	require.NoError(t, conn.WriteJSON(hub.Hello{Type: "hello", Protocol: 2, DeviceID: id, Name: "name-" + id}))
	require.Eventually(t, func() bool {
		for _, d := range f.app.hub.Devices() {
			if d.ID == id && d.Online {
				return true
			}
		}
		return false
	}, time.Second, 5*time.Millisecond)
	return conn
}

func read(t *testing.T, conn *websocket.Conn) map[string]any {
	t.Helper()
	var m map[string]any
	require.NoError(t, conn.SetReadDeadline(time.Now().Add(2*time.Second)))
	require.NoError(t, conn.ReadJSON(&m))
	return m
}

func (f fixture) do(t *testing.T, method, path, body string, header map[string]string) (int, string) {
	t.Helper()
	req, err := http.NewRequest(method, f.server.URL+path, strings.NewReader(body))
	require.NoError(t, err)
	for k, v := range header {
		req.Header.Set(k, v)
	}
	res, err := http.DefaultClient.Do(req)
	require.NoError(t, err)
	defer res.Body.Close()
	data, err := io.ReadAll(res.Body)
	require.NoError(t, err)
	return res.StatusCode, string(data)
}

var asJSON = map[string]string{"Content-Type": "application/json"}

func TestAgentSampleReachesViewerAndHistory(t *testing.T) {
	f := newFixture(t)
	agent := f.agent(t, "a")

	viewer, err := f.dial(t, "/ws/dashboard/a", nil)
	require.NoError(t, err)
	assert.Equal(t, "snapshot", read(t, viewer)["type"])

	require.NoError(t, agent.WriteMessage(websocket.TextMessage, []byte("junk")))
	require.NoError(t, agent.WriteMessage(websocket.TextMessage, []byte(`{"type":"sample","ts":1}`)))
	msg := read(t, viewer)
	assert.Equal(t, "sample", msg["type"])

	code, body := f.do(t, "GET", "/api/v1/devices/a/history", "", nil)
	assert.Equal(t, http.StatusOK, code)
	assert.JSONEq(t, `{"samples":[{"type":"sample","ts":1}]}`, body)

	require.NoError(t, agent.Close())
	msg = read(t, viewer)
	assert.Equal(t, "device", msg["type"])
	assert.Equal(t, false, msg["device"].(map[string]any)["online"])
}

func TestAgentRejected(t *testing.T) {
	f := newFixture(t)
	for name, hello := range map[string]hub.Hello{
		"old protocol": {Type: "hello", Protocol: 1, DeviceID: "a", Name: "a"},
		"bad id":       {Type: "hello", Protocol: 2, DeviceID: "../x", Name: "a"},
		"empty name":   {Type: "hello", Protocol: 2, DeviceID: "a", Name: " "},
		"not hello":    {Type: "sample", Protocol: 2, DeviceID: "a", Name: "a"},
	} {
		t.Run(name, func(t *testing.T) {
			conn, err := f.dial(t, "/ws", nil)
			require.NoError(t, err)
			require.NoError(t, conn.WriteJSON(hello))
			assert.Equal(t, "error", read(t, conn)["type"])
		})
	}
	assert.Empty(t, f.app.hub.Devices())
}

func TestDeadAgentGoesOffline(t *testing.T) {
	f := newFixture(t)
	f.app.pongWait = 150 * time.Millisecond
	f.agent(t, "a") // never reads, so it never answers pings
	assert.Eventually(t, func() bool { return !f.app.hub.Devices()[0].Online }, 2*time.Second, 10*time.Millisecond)
}

func TestConcurrentAgentsAndViewers(t *testing.T) {
	f := newFixture(t)
	agents := []*websocket.Conn{f.agent(t, "a"), f.agent(t, "b")}
	for _, id := range []string{"a", "a", "b"} {
		viewer, err := f.dial(t, "/ws/dashboard/"+id, nil)
		require.NoError(t, err)
		go func() {
			for {
				if _, _, err := viewer.ReadMessage(); err != nil {
					return
				}
			}
		}()
	}
	var wg sync.WaitGroup
	for _, agent := range agents {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := 1; i <= 200; i++ {
				data, _ := json.Marshal(map[string]any{"type": "sample", "ts": i})
				assert.NoError(t, agent.WriteMessage(websocket.TextMessage, data))
			}
		}()
	}
	wg.Wait()
	assert.Eventually(t, func() bool {
		a, _ := f.app.hub.History("a")
		b, _ := f.app.hub.History("b")
		return len(a) == 200 && len(b) == 200
	}, 2*time.Second, 10*time.Millisecond)
}

func TestOriginChecks(t *testing.T) {
	f := newFixture(t)
	_, err := f.dial(t, "/ws", http.Header{"Origin": {"http://evil.example"}})
	assert.Error(t, err)
	_, err = f.dial(t, "/ws", http.Header{"Origin": {f.server.URL}})
	assert.NoError(t, err)

	for origin, want := range map[string]int{
		"http://evil.example":    http.StatusForbidden,
		"http://allowed.example": http.StatusOK,
	} {
		code, _ := f.do(t, "PUT", "/api/v1/settings", `{"retention_seconds":120}`,
			map[string]string{"Content-Type": "application/json", "Origin": origin})
		assert.Equal(t, want, code, origin)
	}
}

func TestSettingsAndDeviceAPI(t *testing.T) {
	f := newFixture(t)
	f.agent(t, "a")

	code, _ := f.do(t, "PUT", "/api/v1/settings", `{"retention_seconds":1}`, asJSON)
	assert.Equal(t, http.StatusBadRequest, code)
	code, _ = f.do(t, "PUT", "/api/v1/settings", `{"retention_seconds":120}`, nil)
	assert.Equal(t, http.StatusUnsupportedMediaType, code)

	code, body := f.do(t, "PATCH", "/api/v1/devices/a", `{"name":"Desk"}`, asJSON)
	assert.Equal(t, http.StatusOK, code)
	assert.Contains(t, body, `"name":"Desk"`)
	code, _ = f.do(t, "PATCH", "/api/v1/devices/missing", `{"name":"x"}`, asJSON)
	assert.Equal(t, http.StatusNotFound, code)

	viewer, err := f.dial(t, "/ws/dashboard/a", nil)
	require.NoError(t, err)
	assert.Equal(t, "snapshot", read(t, viewer)["type"])
	code, _ = f.do(t, "DELETE", "/api/v1/devices/a", "", nil)
	assert.Equal(t, http.StatusNoContent, code)
	assert.Equal(t, "removed", read(t, viewer)["type"])
	code, body = f.do(t, "GET", "/api/v1/devices", "", nil)
	assert.Equal(t, http.StatusOK, code)
	assert.JSONEq(t, `{"devices":[]}`, body)
}

func TestPagesRender(t *testing.T) {
	f := newFixture(t)
	for _, path := range []string{"/", "/devices/a"} {
		code, body := f.do(t, "GET", path, "", nil)
		assert.Equal(t, http.StatusOK, code)
		assert.Contains(t, body, "Device Chronicle")
	}
	for _, path := range []string{"/static/app.css", "/static/common.js", "/static/index.js", "/static/dashboard.js", "/static/libs/echarts.min.js"} {
		code, body := f.do(t, "GET", path, "", nil)
		assert.Equal(t, http.StatusOK, code, path)
		assert.NotEmpty(t, body, path)
	}
	for _, path := range []string{"/static/", "/static/libs/"} {
		code, _ := f.do(t, "GET", path, "", nil)
		assert.Equal(t, http.StatusNotFound, code, path)
	}
	code, _ := f.do(t, "GET", "/ws/dashboard/missing", "", nil)
	assert.Equal(t, http.StatusNotFound, code)
}
