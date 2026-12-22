package cmd

import (
	"device-chronicle-server/logger"
	"github.com/spf13/cobra"
	"go.uber.org/zap"
	"os"
)

// RootCmd represents the base command when called without any subcommands
var RootCmd = &cobra.Command{
	Use:   "device-chronicle",
	Short: "device-chronicle is a tool to store and display device metrics",
	Long:  `device-chronicle is a tool to store and display device metrics`,
}

func Execute() {
	if err := RootCmd.Execute(); err != nil {
		// Cobra has printed the error. Only "server" sets the logger up.
		if logger.Logger != nil {
			logger.Logger.Error("Execution error:", zap.Error(err))
		}
		os.Exit(1)
	}
}
