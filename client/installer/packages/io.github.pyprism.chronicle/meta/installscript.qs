// Windows only: the Linux packages and the macOS disk image do not use this installer.
function Component() {}

Component.prototype.createOperations = function () {
    component.createOperations();

    const agent = "@TargetDir@/bin/chronicle-agent.exe";
    component.addOperation("CreateShortcut", "@TargetDir@/bin/chronicle-gui.exe",
        "@StartMenuDir@/Device Chronicle.lnk", "workingDirectory=@TargetDir@/bin");

    // Uninstalling stops the agent and removes its autostart entry. The config is kept.
    // The install step runs --show-config, which changes nothing. Exit code 1 (an
    // unreadable old config) must not abort the installation.
    component.addOperation("Execute", "{0,1}", agent, "--show-config", "UNDOEXECUTE", agent, "--uninstall-service");
};
