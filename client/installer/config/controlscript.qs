// Windows only. Qt Installer Framework refuses to install into a directory that already
// holds an installation, so the old version is removed first. The agent config lives
// outside the installation directory and is kept.
function Controller() {}

Controller.prototype.TargetDirectoryPageCallback = function () {
    // The maintenance tool runs this script too, and must not remove anything.
    if (!installer.isInstaller())
        return;

    const page = gui.currentPageWidget();
    if (!this.watching) {
        this.watching = true;
        const controller = this;
        page.TargetDirectoryLineEdit.textChanged.connect(function (dir) {
            controller.offerUpgrade(dir);
        });
    }
    this.offerUpgrade(page.TargetDirectoryLineEdit.text);
};

Controller.prototype.offerUpgrade = function (dir) {
    const tool = dir + "/maintenancetool.exe";
    if (this.busy || !installer.fileExists(tool))
        return;

    this.busy = true;
    const answer = QMessageBox.question("chronicle.upgrade", "Upgrade Device Chronicle",
        "Device Chronicle is already installed in " + installer.toNativeSeparators(dir) + ".\n\n"
        + "Remove that version now and install this one? Your settings are kept. "
        + "The agent stops until you open Device Chronicle again.",
        QMessageBox.Yes | QMessageBox.No);
    if (answer === QMessageBox.Yes && !removeInstallation(dir, tool)) {
        QMessageBox.warning("chronicle.upgradeFailed", "Upgrade Device Chronicle",
            "The old version could not be removed. Quit Device Chronicle, uninstall it from "
            + "Windows Settings > Apps, then run this setup again.", QMessageBox.Ok);
    }
    this.busy = false;
};

// Both programs lock their own files and the Qt libraries while they run. Processes are
// matched by path, so a portable copy elsewhere is left alone.
function stopPrograms(dir) {
    const prefix = (installer.toNativeSeparators(dir) + "\\").replace(/'/g, "''");
    installer.execute("powershell", ["-NoProfile", "-NonInteractive", "-Command",
        "Get-Process chronicle-gui, chronicle-agent -ErrorAction SilentlyContinue"
        + " | Where-Object { $_.Path -and $_.Path.StartsWith('" + prefix + "', 'OrdinalIgnoreCase') }"
        + " | Stop-Process -Force -PassThru | Wait-Process -Timeout 10"]);
}

function sleepOneSecond() {
    installer.execute("ping", ["-n", "2", "127.0.0.1"]);
}

function removeInstallation(dir, tool) {
    stopPrograms(dir);

    // execute() returns [output, exit code], or nothing when the program cannot start.
    const result = installer.execute(tool, ["--confirm-command", "--default-answer", "purge"]);
    if (result.length < 2 || result[1] !== 0)
        return false;

    // The maintenance tool cannot delete itself. It leaves uninstall.vbs behind, which
    // deletes the tool, then the directory, then itself. Installing before that script is
    // done would let it delete the new files.
    const temp = installer.environmentVariable("TMP") || installer.environmentVariable("TEMP");
    const script = temp + "/uninstall.vbs";
    for (let i = 0; i < 60; ++i) {
        if (!installer.fileExists(tool) && !installer.fileExists(script))
            break;
        sleepOneSecond();
    }
    if (installer.fileExists(tool) || installer.fileExists(script))
        return false;
    return true;
}
