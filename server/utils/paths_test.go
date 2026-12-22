package utils

import (
	"os"
	"path/filepath"
	"testing"

	"github.com/stretchr/testify/assert"
)

func TestPaths(t *testing.T) {
	t.Setenv("DATA_DIR", "/data")
	t.Setenv("SETTINGS_PATH", "")
	t.Setenv("LOG_FILE", "x") // restored after the test
	assert.NoError(t, os.Unsetenv("LOG_FILE"))
	assert.Equal(t, filepath.Join("/data", "settings.json"), SettingsPath())
	assert.Equal(t, filepath.Join("/data", "logs", "server.log"), LogPath())

	t.Setenv("LOG_FILE", "")
	assert.Empty(t, LogPath())
	t.Setenv("SETTINGS_PATH", "/etc/s.json")
	assert.Equal(t, "/etc/s.json", SettingsPath())
}
