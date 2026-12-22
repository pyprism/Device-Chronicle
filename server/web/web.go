// Package web holds the dashboard, embedded so the server is a single binary.
package web

import (
	"embed"
	"html/template"
	"io/fs"
	"net/http"

	"github.com/gin-gonic/gin"
)

//go:embed templates static
var assets embed.FS

// Register loads the page templates and serves /static on router.
func Register(router *gin.Engine) error {
	templates, err := template.ParseFS(assets, "templates/*.html")
	if err != nil {
		return err
	}
	static, err := fs.Sub(assets, "static")
	if err != nil {
		return err
	}
	router.SetHTMLTemplate(templates)
	// gin.Dir-style: serve files, never directory listings.
	router.StaticFS("/static", filesOnly{http.FS(static)})
	return nil
}

type filesOnly struct{ fs http.FileSystem }

func (f filesOnly) Open(name string) (http.File, error) {
	file, err := f.fs.Open(name)
	if err != nil {
		return nil, err
	}
	if info, err := file.Stat(); err != nil || info.IsDir() {
		_ = file.Close()
		return nil, fs.ErrNotExist
	}
	return file, nil
}
