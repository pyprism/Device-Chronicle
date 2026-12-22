package controllers

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/url"
	"regexp"
	"slices"
	"strings"
	"time"
	"unicode/utf8"

	"device-chronicle-server/hub"

	"github.com/gin-gonic/gin"
	"github.com/gorilla/websocket"
	"go.uber.org/zap"
)

const (
	maxFrame  = 256 << 10
	writeWait = 10 * time.Second
)

var deviceIDPattern = regexp.MustCompile(`^[A-Za-z0-9_-]{1,64}$`)

// Server serves the dashboard, the agent and viewer WebSockets and the REST API.
type Server struct {
	hub            *hub.Hub
	logger         *zap.Logger
	allowedOrigins []string
	pongWait       time.Duration
	upgrader       websocket.Upgrader
}

// NewServer creates a server. allowedOrigins lists extra browser origins that
// are accepted besides the server's own host.
func NewServer(h *hub.Hub, logger *zap.Logger, allowedOrigins []string) *Server {
	s := &Server{hub: h, logger: logger, allowedOrigins: allowedOrigins, pongWait: 30 * time.Second}
	s.upgrader = websocket.Upgrader{CheckOrigin: s.originAllowed}
	return s
}

// originAllowed accepts non-browser clients (no Origin header), same-host pages
// and configured origins. It stops other websites from using a LAN browser to
// reach this server; it is not authentication.
func (s *Server) originAllowed(r *http.Request) bool {
	origin := r.Header.Get("Origin")
	if origin == "" || slices.Contains(s.allowedOrigins, origin) {
		return true
	}
	u, err := url.Parse(origin)
	return err == nil && strings.EqualFold(u.Host, r.Host)
}

func validName(name string) bool {
	return utf8.RuneCountInString(name) <= 64 && strings.TrimSpace(name) != ""
}

func reject(conn *websocket.Conn, reason string) {
	_ = conn.SetWriteDeadline(time.Now().Add(writeWait))
	_ = conn.WriteJSON(gin.H{"type": "error", "reason": reason})
}

// keepAlive sets the read deadline and pings until done is closed.
func (s *Server) keepAlive(conn *websocket.Conn, done <-chan struct{}) {
	_ = conn.SetReadDeadline(time.Now().Add(s.pongWait))
	conn.SetPongHandler(func(string) error {
		return conn.SetReadDeadline(time.Now().Add(s.pongWait))
	})
	go func() {
		ticker := time.NewTicker(s.pongWait / 3)
		defer ticker.Stop()
		for {
			select {
			case <-done:
				return
			case <-ticker.C:
				// WriteControl may run concurrently with other writes.
				if conn.WriteControl(websocket.PingMessage, nil, time.Now().Add(writeWait)) != nil {
					return
				}
			}
		}
	}()
}

// HandleAgent handles an agent connection on /ws.
func (s *Server) HandleAgent(c *gin.Context) {
	conn, err := s.upgrader.Upgrade(c.Writer, c.Request, nil)
	if err != nil {
		s.logger.Warn("agent upgrade failed", zap.Error(err))
		return
	}
	defer conn.Close()
	conn.SetReadLimit(maxFrame)

	done := make(chan struct{})
	defer close(done)
	s.keepAlive(conn, done)

	var hello hub.Hello
	if err := conn.ReadJSON(&hello); err != nil {
		reject(conn, "expected a hello message")
		return
	}
	switch {
	case hello.Type != "hello":
		reject(conn, "expected a hello message")
		return
	case hello.Protocol != hub.ProtocolVersion:
		reject(conn, "unsupported protocol version")
		return
	case !deviceIDPattern.MatchString(hello.DeviceID):
		reject(conn, "invalid device_id")
		return
	case !validName(hello.Name):
		reject(conn, "invalid name")
		return
	}

	session := &hub.Session{Close: func() { _ = conn.Close() }}
	if err := s.hub.Connect(hello, session); err != nil {
		reject(conn, err.Error())
		return
	}
	defer s.hub.Disconnect(hello.DeviceID, session)
	s.logger.Info("agent connected", zap.String("device", hello.DeviceID), zap.String("name", hello.Name))

	for {
		_, data, err := conn.ReadMessage()
		if err != nil {
			s.logger.Info("agent disconnected", zap.String("device", hello.DeviceID), zap.Error(err))
			return
		}
		_ = conn.SetReadDeadline(time.Now().Add(s.pongWait))

		var head struct {
			Type string `json:"type"`
			TS   int64  `json:"ts"`
		}
		var compact bytes.Buffer
		if json.Unmarshal(data, &head) != nil || head.Type != "sample" || head.TS <= 0 ||
			json.Compact(&compact, data) != nil {
			s.logger.Warn("dropped invalid sample", zap.String("device", hello.DeviceID))
			continue
		}
		s.hub.Publish(hello.DeviceID, session, compact.Bytes())
	}
}

// HandleDashboard streams one device to a browser on /ws/dashboard/:id.
func (s *Server) HandleDashboard(c *gin.Context) {
	viewer, snapshot, err := s.hub.Subscribe(c.Param("id"))
	if err != nil {
		c.JSON(http.StatusNotFound, gin.H{"error": err.Error()})
		return
	}
	defer s.hub.Unsubscribe(viewer)

	conn, err := s.upgrader.Upgrade(c.Writer, c.Request, nil)
	if err != nil {
		s.logger.Warn("dashboard upgrade failed", zap.Error(err))
		return
	}
	defer conn.Close()
	conn.SetReadLimit(1024)

	done := make(chan struct{})
	pings := make(chan struct{})
	defer close(pings)
	s.keepAlive(conn, pings)
	go func() {
		defer close(done)
		for {
			if _, _, err := conn.ReadMessage(); err != nil {
				return
			}
		}
	}()

	// This goroutine is the only writer of data frames on conn.
	write := func(msg []byte) bool {
		_ = conn.SetWriteDeadline(time.Now().Add(writeWait))
		return conn.WriteMessage(websocket.TextMessage, msg) == nil
	}
	if !write(snapshot) {
		return
	}
	for {
		select {
		case <-done:
			return
		case msg := <-viewer.C:
			if !write(msg) {
				return
			}
		}
	}
}
