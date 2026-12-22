package controllers

import (
	"encoding/json"
	"errors"
	"mime"
	"net/http"
	"strings"

	"device-chronicle-server/hub"

	"github.com/gin-gonic/gin"
)

const maxBody = 4 << 10

// ServeIndexPage serves the device list.
func (s *Server) ServeIndexPage(c *gin.Context) {
	c.HTML(http.StatusOK, "index.html", nil)
}

// ServeDevicePage serves the dashboard of one device.
func (s *Server) ServeDevicePage(c *gin.Context) {
	c.HTML(http.StatusOK, "device.html", gin.H{"id": c.Param("id")})
}

// CheckOrigin rejects state changes sent by other websites.
func (s *Server) CheckOrigin(c *gin.Context) {
	if !s.originAllowed(c.Request) {
		c.AbortWithStatusJSON(http.StatusForbidden, gin.H{"error": "origin not allowed"})
	}
}

func readJSON(c *gin.Context, v any) bool {
	media, _, err := mime.ParseMediaType(c.GetHeader("Content-Type"))
	if err != nil || media != "application/json" {
		c.JSON(http.StatusUnsupportedMediaType, gin.H{"error": "Content-Type must be application/json"})
		return false
	}
	if err := json.NewDecoder(http.MaxBytesReader(c.Writer, c.Request.Body, maxBody)).Decode(v); err != nil {
		c.JSON(http.StatusBadRequest, gin.H{"error": "invalid JSON body"})
		return false
	}
	return true
}

func fail(c *gin.Context, err error) {
	status := http.StatusInternalServerError
	switch {
	case errors.Is(err, hub.ErrNotFound):
		status = http.StatusNotFound
	case errors.Is(err, hub.ErrRetention):
		status = http.StatusBadRequest
	}
	c.JSON(status, gin.H{"error": err.Error()})
}

// Health reports that the server is up.
func (s *Server) Health(c *gin.Context) {
	c.JSON(http.StatusOK, gin.H{"status": "ok", "protocol": hub.ProtocolVersion})
}

// ListDevices lists online and buffered offline devices.
func (s *Server) ListDevices(c *gin.Context) {
	c.JSON(http.StatusOK, gin.H{"devices": s.hub.Devices()})
}

// RenameDevice changes a display name.
func (s *Server) RenameDevice(c *gin.Context) {
	var body struct {
		Name *string `json:"name"`
	}
	if !readJSON(c, &body) {
		return
	}
	if body.Name == nil || (*body.Name != "" && !validName(*body.Name)) {
		c.JSON(http.StatusBadRequest, gin.H{"error": "name must be 0-64 characters"})
		return
	}
	d, err := s.hub.Rename(c.Param("id"), strings.TrimSpace(*body.Name))
	if err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusOK, d)
}

// RemoveDevice forgets a device.
func (s *Server) RemoveDevice(c *gin.Context) {
	if err := s.hub.Remove(c.Param("id")); err != nil {
		fail(c, err)
		return
	}
	c.Status(http.StatusNoContent)
}

// History returns buffered samples.
func (s *Server) History(c *gin.Context) {
	samples, err := s.hub.History(c.Param("id"))
	if err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusOK, gin.H{"samples": samples})
}

// GetSettings returns server settings.
func (s *Server) GetSettings(c *gin.Context) {
	c.JSON(http.StatusOK, s.hub.Settings())
}

// PutSettings changes server settings.
func (s *Server) PutSettings(c *gin.Context) {
	var body hub.Settings
	if !readJSON(c, &body) {
		return
	}
	if err := s.hub.SetRetention(body.RetentionSeconds); err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusOK, s.hub.Settings())
}

// Routes registers every route.
func (s *Server) Routes(r *gin.Engine) {
	r.GET("/", s.ServeIndexPage)
	r.GET("/devices/:id", s.ServeDevicePage)
	r.GET("/healthz", s.Health)
	r.GET("/ws", s.HandleAgent)
	r.GET("/ws/dashboard/:id", s.HandleDashboard)

	api := r.Group("/api/v1")
	api.GET("/devices", s.ListDevices)
	api.GET("/devices/:id/history", s.History)
	api.GET("/settings", s.GetSettings)
	api.PATCH("/devices/:id", s.CheckOrigin, s.RenameDevice)
	api.DELETE("/devices/:id", s.CheckOrigin, s.RemoveDevice)
	api.PUT("/settings", s.CheckOrigin, s.PutSettings)
}
