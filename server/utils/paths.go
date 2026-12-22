package utils

import (
	"os"
	"path/filepath"
)

// DataDir is the one directory the server writes to.
func DataDir() string {
	return GetEnv("DATA_DIR", "storage")
}

// SettingsPath is where runtime settings are saved.
func SettingsPath() string {
	return GetEnv("SETTINGS_PATH", filepath.Join(DataDir(), "settings.json"))
}

// LogPath is the log file. Setting LOG_FILE to an empty value turns it off.
func LogPath() string {
	if path, set := os.LookupEnv("LOG_FILE"); set {
		return path
	}
	return filepath.Join(DataDir(), "logs", "server.log")
}
