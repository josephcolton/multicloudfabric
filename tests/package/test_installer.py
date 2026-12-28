"""Installs, upgrades and removes MCFabric in a scratch folder, on Windows.

Build the "installer" target first. This makes test copies of the installer that
leave the real Start menu, documents and list of installed programs alone.

    python tests/package/test_installer.py [BUILD_FOLDER]
"""
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import time
import winreg

SOURCE = pathlib.Path(__file__).resolve().parents[2]
BUILD = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else SOURCE / "build/mingw").resolve()
STAGE = BUILD / "package/files"
KEY = r"Software\MCFabric-installer-test"
# Only Windows itself, so that a library missing from the installer is noticed.
SYSTEM = os.path.join(os.environ["SystemRoot"], "System32")
ENVIRONMENT = {k: v for k, v in os.environ.items() if not k.upper().startswith(("QT", "MCF"))}
ENVIRONMENT["PATH"] = SYSTEM


def check(ok, what):
    print(("ok      " if ok else "FAILED  ") + what, flush=True)
    if not ok:
        raise SystemExit(1)


def registered():
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, KEY) as key:
            return {name: winreg.QueryValueEx(key, name)[0]
                    for name in ("DisplayVersion", "InstallLocation", "UninstallString")}
    except FileNotFoundError:
        return None


def make(scratch, name, version, stage, lists):
    makensis = re.search(r"^MAKENSIS:\w+=(.*)$", (BUILD / "CMakeCache.txt").read_text(), re.M)[1]
    output = scratch / name
    subprocess.run([makensis, "-V2", "-WX", f"-DVERSION={version}", f"-DSTAGE={stage}", f"-DSOURCE={SOURCE}",
                    f"-DLISTS={lists}", f"-DOUTPUT={output}", f"-DUNINSTALL_KEY={KEY}",
                    f"-DMENU={scratch / 'menu'}", f"-DDESKTOP_FOLDER={scratch / 'desktop'}", f"-DTOPOLOGIES={scratch / 'documents'}",
                    str(SOURCE / "packaging/windows/installer.nsi")], check=True)
    return output


def install(installer, folder=None):
    # NSIS wants /D last and without quotes, even if the folder has spaces.
    command = f'"{installer}" /S' + (f" /D={folder}" if folder else "")
    return subprocess.run(command, timeout=60).returncode


def files(folder):
    return {str(p.relative_to(folder)) for p in folder.rglob("*") if p.is_file()}


def main(scratch):
    folder = scratch / "Program Files é"
    documents = scratch / "documents"
    (scratch / "menu").mkdir()
    (scratch / "desktop").mkdir()
    icon = scratch / "desktop/MCFabric.lnk"

    # An earlier version, with a file that later versions do not have.
    old = scratch / "old"
    old.mkdir()
    (old / "old.txt").write_text("old")
    shutil.copy(STAGE / "mcfabric-cli.exe", old)
    (scratch / "uninstall.nsh").write_text('Delete "$INSTDIR\\old.txt"\nDelete "$INSTDIR\\mcfabric-cli.exe"\n')
    first = make(scratch, "first.exe", "0.0.0", old, scratch)
    second = make(scratch, "second.exe", "9.8.7", STAGE, BUILD / "package")

    check(install(first, folder) == 0 and (folder / "old.txt").exists(), "an earlier version installs")
    check({p.name for p in documents.iterdir()} == {"small-lan.topology", "small-network.topology", "three-routers.topology", "cross-traffic.topology", "egress-costs.topology", "failures.topology", "firewall.topology", "missing-route.topology", "relay.topology", "three-clouds.topology", "vlans.topology", "link_sweep.py", "made-up-day"} and len(list((documents / "made-up-day").iterdir())) == 24,
          "the example networks are in the documents")
    (documents / "small-lan.topology").write_text("edited")
    (folder / "mine.txt").write_text("mine")

    check(install(second) == 0, "a new version installs over it, in the same folder")
    expected = files(STAGE) | {"uninstall.exe", "mine.txt"}
    check(files(folder) == expected, "it has every file, and none of the earlier version's")
    check(registered()["DisplayVersion"] == "9.8.7" and registered()["InstallLocation"] == str(folder),
          "Windows lists the new version")
    check((scratch / "menu/MCFabric.lnk").exists(), "it is in the Start menu")
    check((documents / "small-lan.topology").read_text() == "edited", "an edited topology is kept")
    check(not icon.exists(), "nothing is put on the desktop unasked")
    shutil.copy(scratch / "menu/MCFabric.lnk", icon)  # as if it had been chosen

    home = scratch / "home"
    cli = [str(folder / "mcfabric-cli.exe"), "--home", str(home)]

    def run(*words):
        return subprocess.run(cli + list(words), env=ENVIRONMENT, capture_output=True, text=True,
                              encoding="utf-8", timeout=30)

    topology = str(documents / "small-network.topology")
    started = run("net", "start", topology)
    check(started.returncode == 0, "the installed program starts a network " + started.stderr)
    try:
        check(install(second) == 2 and files(folder) == expected, "it is not replaced while a network runs")
    finally:
        run("net", "stop", "small-network")

    # The window is not shown: Qt's "offscreen" plugin comes from the build folder.
    gui = subprocess.Popen([str(folder / "mcfabric.exe"), "--home", str(home)], stderr=subprocess.PIPE,
                           env=ENVIRONMENT | {"QT_QPA_PLATFORM": "offscreen", "QT_FORCE_STDERR_LOGGING": "1",
                                              "QT_QPA_PLATFORM_PLUGIN_PATH": str(BUILD / "platforms")})
    try:
        time.sleep(4)
        check(gui.poll() is None, "the installed graphical program runs")
        check(install(second) == 2, "it is not replaced while that runs")
    finally:
        # With the QEMU that it may have started to check the computer.
        subprocess.run(["taskkill", "/T", "/F", "/PID", str(gui.pid)], capture_output=True)
        gui.kill()
        messages = "".join(line for line in gui.communicate()[1].decode(errors="replace").splitlines()
                           if "propagateSizeHints" not in line)  # only "offscreen" says this
    check(not messages, "it reports no problems " + messages)

    check(install(second) == 0 and files(folder) == expected, "it installs again over itself")
    check(icon.exists(), "and keeps the icon on the desktop")
    subprocess.run(registered()["UninstallString"] + " /S", check=True)
    for _ in range(100):  # the uninstaller continues in a copy of itself
        if not registered() and files(folder) == {"mine.txt"}:
            break
        time.sleep(0.2)
    check(not registered() and files(folder) == {"mine.txt"}, "removing it leaves only the user's own file")
    check([p.name for p in folder.iterdir()] == ["mine.txt"], "and no empty folders")
    check(not (scratch / "menu/MCFabric.lnk").exists(), "and nothing in the Start menu")
    check(not icon.exists(), "and nothing on the desktop")
    check((documents / "small-lan.topology").exists() and (home / "vms").is_dir(),
          "topologies and virtual machines stay")


if __name__ == "__main__":
    if registered():
        winreg.DeleteKey(winreg.HKEY_CURRENT_USER, KEY)  # from a test that was interrupted
    with tempfile.TemporaryDirectory(prefix="mcfabric-", ignore_cleanup_errors=True) as name:
        try:
            main(pathlib.Path(name).resolve())
        finally:
            if registered():
                winreg.DeleteKey(winreg.HKEY_CURRENT_USER, KEY)
    print("PASSED")
