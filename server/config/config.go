package config

import (
	"net"
	"os"
	"strings"
	"time"

	"device-chronicle-server/controllers"
	"device-chronicle-server/hub"
	"device-chronicle-server/logger"
	"device-chronicle-server/utils"
	"device-chronicle-server/web"

	"github.com/gin-contrib/gzip"
	ginzap "github.com/gin-contrib/zap"
	"github.com/gin-gonic/gin"
	"go.uber.org/zap"
)

// NewRouter builds the HTTP router.
func NewRouter() *gin.Engine {
	if utils.GetEnv("DEBUG", "false") == "false" {
		gin.SetMode(gin.ReleaseMode)
	}
	router := gin.New()
	router.Use(ginzap.Ginzap(logger.Logger, time.RFC3339, true))
	router.Use(ginzap.RecoveryWithZap(logger.Logger, true))
	router.Use(gzip.Gzip(gzip.DefaultCompression))
	if err := router.SetTrustedProxies([]string{"127.0.0.1"}); err != nil {
		logger.Logger.Warn("trusted proxies", zap.Error(err))
	}
	if err := web.Register(router); err != nil {
		logger.Logger.Fatal("embedded dashboard", zap.Error(err))
	}

	// Fail at start, not on the first save: the default is relative to the working
	// directory, which service managers often set to a system folder.
	if err := os.MkdirAll(utils.DataDir(), 0o755); err != nil {
		logger.Logger.Fatal("cannot create the data directory, set DATA_DIR to a writable path", zap.Error(err))
	}
	probe, err := os.CreateTemp(utils.DataDir(), ".write-test-*")
	if err != nil {
		logger.Logger.Fatal("data directory is not writable, set DATA_DIR to a writable path", zap.Error(err))
	}
	_ = probe.Close()
	_ = os.Remove(probe.Name())

	h, err := hub.New(utils.SettingsPath())
	if err != nil {
		logger.Logger.Warn("could not load settings, using defaults", zap.Error(err))
	}
	var origins []string
	for _, o := range strings.Split(utils.GetEnv("ALLOWED_ORIGINS", ""), ",") {
		if o = strings.TrimSpace(o); o != "" {
			origins = append(origins, o)
		}
	}
	controllers.NewServer(h, logger.Logger, origins).Routes(router)
	return router
}

// Init runs the server until it fails.
func Init() {
	r := NewRouter()
	serverPort := utils.GetEnv("SERVER_PORT", "8000")
	// Empty means every interface.
	address := net.JoinHostPort(utils.GetEnv("BIND_ADDR", ""), serverPort)
	logger.Logger.Info("Server listening on " + address)
	if err := r.Run(address); err != nil {
		logger.Logger.Fatal("server stopped", zap.Error(err))
	}
}
