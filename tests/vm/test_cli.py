#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Takes two real Ubuntu VMs through the mcfabric-cli commands.

    python tests/vm/test_cli.py

Uses its own home folder, so it never touches your VMs. The folder's name has
a space, a comma and an accent, because users' folders do too.
"""
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WINDOWS = os.name == "nt"
BASE = Path("D:/vm/mcfabric") if WINDOWS else Path.home() / "mcfabric-vms"
IMAGE = BASE / "images" / "ubuntu-26.04-server-cloudimg-amd64.img"
CLI = ROOT / "build" / ("mingw/mcfabric-cli.exe" if WINDOWS else "linux/mcfabric-cli")
HOME = BASE / "runs" / "cli test, é"
FAR = Path(tempfile.gettempdir()).resolve() / "mcfabric far, away"  # where some keep their disks, maybe on another drive
NEW_KEYS = "Generating public/private"  # only when a disk starts for the first time
started = time.monotonic()


def cli(*args, ok=True, says="", answer=None):
    r = subprocess.run([str(CLI), "--home", str(HOME), *args], input=answer, timeout=120,
                       capture_output=True, text=True, encoding="utf-8")
    text = r.stdout + r.stderr
    assert (r.returncode == 0) == ok and says in text, f"{args} gave {r.returncode}: {text}"
    return text


def step(text):
    print(f"{time.monotonic() - started:5.1f} s  {PART}: {text}", flush=True)


def console(vm):
    log = HOME / "vms" / vm / "console.log"
    return log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""


def wait_ready(vm):
    """Waits for the login prompt and for first-time setup to end."""
    deadline = time.monotonic() + 90
    while not (f"{vm} login:" in console(vm) and "finished at" in console(vm)):
        assert time.monotonic() < deadline, f"{vm} did not start; see {HOME}"
        time.sleep(0.5)
    return console(vm)


def state(vm):
    return next(x for x in cli("vm", "list").splitlines() if x.startswith(vm + " "))


def clean():
    if HOME.exists():
        for vm in ("vm-a", "vm-b", "vm-c"):
            subprocess.run([str(CLI), "--home", str(HOME), "vm", "stop", vm], capture_output=True)
        for path in HOME.rglob("*"):
            if path.is_file():
                path.chmod(0o666)
        shutil.rmtree(HOME)
    if FAR.exists():
        shutil.rmtree(FAR)


def lifecycle():
    for vm in ("vm-a", "vm-b"):
        cli("vm", "create", vm, "--base", "ubuntu.img", "--memory", "1024", "--password", PASSWORD)
    cli("vm", "create", "vm-a", "--base", "ubuntu.img", ok=False, says="already exists")
    macs = {x for vm in ("vm-a", "vm-b") for x in
            (HOME / "vms" / vm / "vm.conf").read_text().splitlines() if x.startswith("mac=")}
    assert len(macs) == 2
    cli("vm", "start", "vm-a", "--headless")
    cli("vm", "start", "vm-b", "--headless")
    for command in (["start"], ["delete", "--yes"], ["reset", "--yes"]):
        cli("vm", command[0], "vm-a", *command[1:], ok=False, says="is running")
    for vm in ("vm-a", "vm-b"):
        text = wait_ready(vm)
        assert NEW_KEYS in text and "10.0.2.15" in text
    step("two VMs started, with their own names and an address")

    cli("vm", "screenshot", "vm-a", str(HOME / "screen.png"))
    assert (HOME / "screen.png").read_bytes()[:4] == b"\x89PNG"
    cli("vm", "shutdown", "vm-a")
    assert "stopped" in state("vm-a") and "running" in state("vm-b")
    cli("vm", "stop", "vm-a", ok=False, says="is not running")
    step("vm-a shut down cleanly, vm-b kept running")

    cli("vm", "stop", "vm-b")
    cli("vm", "reset", "vm-b", ok=False, says="Nothing was changed", answer="n\n")
    cli("vm", "reset", "vm-b", "--yes")
    cli("vm", "start", "vm-a", "--headless")
    cli("vm", "start", "vm-b", "--headless")
    assert NEW_KEYS not in wait_ready("vm-a"), "vm-a lost its changes"
    assert NEW_KEYS in wait_ready("vm-b"), "vm-b was not reset"
    step("vm-a kept its changes, vm-b went back to its image")

    cli("vm", "stop", "vm-a")
    cli("vm", "stop", "vm-b")
    (HOME / "vms" / "vm-b" / "notes.txt").write_text("mine")
    cli("vm", "delete", "vm-b", "--yes", ok=False, says="did not create")
    assert (HOME / "vms" / "vm-b" / "notes.txt").exists()
    cli("vm", "delete", "vm-a", "--yes")
    assert not (HOME / "vms" / "vm-a").exists()
    cli("vm", "list", says="There are no VMs yet")
    step("VMs deleted, and a file that was not ours was kept")


def images():
    cli("vm", "create", "vm-a", "--base", "ubuntu.img", "--memory", "1024", "--password", PASSWORD, "--folder", str(FAR))
    assert (FAR / "vm-a" / "disk.qcow2").exists() and not (HOME / "vms" / "vm-a" / "disk.qcow2").exists()
    cli("vm", "start", "vm-a", "--headless")
    wait_ready("vm-a")
    cli("image", "save", "vm-a", "class", ok=False, says="is running")
    cli("vm", "shutdown", "vm-a")
    cli("image", "save", "vm-a", "class")
    cli("image", "save", "vm-a", "class", ok=False, says="already exists")
    step("image saved from a VM")
    cli("image", "add", str(HOME / "images" / "class.qcow2"), "copy")
    cli("image", "add", str(FAR / "vm-a" / "disk.qcow2"), "bad", ok=False,
        says="depends on another file")
    assert "bad" not in cli("image", "list", says="copy.qcow2")
    step("image copied, and an unsafe one refused")
    cli("vm", "create", "vm-c", "--base", "class", "--memory", "1024", "--password", PASSWORD)
    cli("vm", "start", "vm-c", "--headless")
    assert "10.0.2.15" in wait_ready("vm-c")
    step("a VM made from the saved image started, with its own name and an address")


def snapshots():
    cli("vm", "create", "vm-a", "--base", "ubuntu.img", "--memory", "1024", "--password", PASSWORD)
    cli("snapshot", "list", "vm-a", says="no snapshots yet")
    cli("snapshot", "take", "vm-a", "Before it ever started")
    cli("vm", "start", "vm-a", "--headless")
    assert NEW_KEYS in wait_ready("vm-a")
    cli("snapshot", "list", "vm-a", says="Before it ever started")
    for command in (["take", "vm-a", "x"], ["restore", "vm-a", "Before it ever started", "--yes"], ["delete", "vm-a", "Before it ever started", "--yes"]):
        cli("snapshot", *command, ok=False, says="is running")
    cli("vm", "shutdown", "vm-a")
    cli("snapshot", "take", "vm-a", "Working")
    cli("snapshot", "take", "vm-a", "Working", ok=False, says="already has")
    step("snapshots taken before the first start and after it")

    # Going back to the first makes it new again. Forward to the second, it is set up.
    cli("snapshot", "restore", "vm-a", "Before it ever started", ok=False, says="Nothing was changed", answer="n\n")
    cli("snapshot", "restore", "vm-a", "Before it ever started", "--yes")
    cli("vm", "start", "vm-a", "--headless")
    assert NEW_KEYS in wait_ready("vm-a"), "vm-a still had its changes"
    cli("vm", "stop", "vm-a")  # its disk is replaced, so the power can be cut
    cli("snapshot", "restore", "vm-a", "Working", "--yes")
    cli("vm", "start", "vm-a", "--headless")
    assert NEW_KEYS not in wait_ready("vm-a"), "vm-a was not set up"
    cli("vm", "shutdown", "vm-a")
    step("the VM went back to its first snapshot, and forward to its second")

    cli("snapshot", "delete", "vm-a", "Working", "--yes")
    cli("snapshot", "restore", "vm-a", "Working", "--yes", ok=False, says="no snapshot named")
    assert "Working" not in cli("snapshot", "list", "vm-a", says="Before it ever started")
    qemu_img = "C:/Program Files/qemu/qemu-img.exe" if WINDOWS else "qemu-img"
    subprocess.run([qemu_img, "check", "-q", "disk.qcow2"], cwd=HOME / "vms" / "vm-a", check=True)
    cli("vm", "reset", "vm-a", "--yes")
    cli("snapshot", "list", "vm-a", says="no snapshots yet")
    cli("snapshot", "take", "vm-a", "last")
    cli("vm", "delete", "vm-a", "--yes")
    step("a snapshot was deleted, the disk had no errors, and the others went with the VM")


# Runs early in every start: uses the second disk as a student would, and counts the starts on it.
DISK_TEST = """#cloud-config
bootcmd:
  - |
    d=$(lsblk -dpno NAME,SIZE | grep ' 1G' | cut -d' ' -f1)
    [ -b ${d}1 ] || { printf 'n\\np\\n1\\n\\n\\nw\\n' | fdisk $d; udevadm settle; mkfs.ext2 -q ${d}1; tune2fs -j ${d}1; }
    mkdir -p /data; mount -t ext3 ${d}1 /data; echo x >>/data/starts; sync
    echo "MCF disk=$d root=$(findmnt -no SOURCE /) starts=$(wc -l </data/starts) type=$(findmnt -no FSTYPE /data) nic=$(ls /sys/class/net | grep -v lo)." >/dev/console
"""


def disks(vm, kind, letter, *where):
    def seen(starts):
        """Starts it, and checks what it says."""
        cli("vm", "start", vm, "--headless")
        deadline = time.monotonic() + 90
        while "MCF disk=" not in console(vm):
            assert time.monotonic() < deadline, f"{vm} did not start; see {HOME}"
            time.sleep(0.5)
        line = console(vm).split("MCF ")[-1].split(".")[0]
        assert f"disk=/dev/{letter}db root=/dev/{letter}da1 starts={starts} type=ext3 nic=enp0s1" in line, line

    cli("vm", "create", vm, "--base", "ubuntu.img", "--memory", "1024", "--password", PASSWORD, "--disk-type", kind, *where)
    (HOME / "vms" / vm / "seed" / "user-data").write_text(DISK_TEST, newline="\n")
    cli("vm", "disk", "add", vm, "1")
    cli("vm", "disk", "list", vm, says=f"/dev/{letter}db")
    seen(1)
    cli("vm", "disk", "add", vm, "1", ok=False, says="is running")
    cli("vm", "disk", "remove", vm, "2", "--yes", ok=False, says="is running")
    cli("vm", "shutdown", vm)  # cutting its power could damage its partitions: it enlarges one when new
    cli("snapshot", "take", vm, "one")
    if not where:  # its second disk, snapshots and image must still be found from the other folder
        cli("vm", "move", vm, str(FAR), says="Moved")
        assert (FAR / vm / "disk2.qcow2").exists() and not (HOME / "vms" / vm / "disk.qcow2").exists()
    seen(2)
    cli("vm", "move", vm, str(FAR), ok=False, says="is running")
    cli("vm", "stop", vm)
    cli("snapshot", "restore", vm, "one", "--yes")
    cli("vm", "move", vm, "--back", says="Moved")
    assert not (FAR / vm).exists() and (HOME / "vms" / vm / "disk2.qcow2").exists()
    seen(2)
    cli("vm", "stop", vm)
    cli("vm", "reset", vm, "--yes")
    seen(1)
    cli("vm", "shutdown", vm)
    cli("vm", "disk", "remove", vm, "2", ok=False, says="Nothing was changed", answer="n\n")
    cli("vm", "disk", "remove", vm, "2", "--yes")
    cli("vm", "delete", vm, "--yes")
    assert not (FAR / vm).exists()
    step(f"/dev/{letter}db was used, went back with a snapshot, and was emptied by a reset")


# Whenever a USB drive appears, checks its file system, runs the script on it, and says so until it is unplugged.
USB_TEST = """#cloud-config
bootcmd:
  - |
    cat >/run/usb.sh <<'END'
    d=/dev/disk/by-label/MCFABRIC
    mkdir -p /usb
    while sleep 0.5; do
      [ -b $d ] || continue
      fsck.vfat -n $d >/run/usb.fsck 2>&1; bad=$?
      mount $d /usb; cd /usb
      { echo "fsck=$bad root=$(findmnt -no SOURCE /) usb=$(findmnt -no SOURCE /usb) removable=$(lsblk -ndo RM $d)"; cat /run/usb.fsck; } >"report $(hostname).txt"
      . ./todo.sh
      cd /; [ $stay ] || umount /usb
      while [ -b $d ]; do echo "MCF-DONE-$(hostname)-$round-" >/dev/console; sleep 1; done
      umount /usb 2>/dev/null
    done
    END
    systemd-run --no-block sh /run/usb.sh
"""


def usb():
    folder = FAR / "my files, é"
    folder.mkdir(parents=True)

    def put(name, text):
        (folder / name).parent.mkdir(exist_ok=True)
        (folder / name).write_text(text, encoding="utf-8", newline="\n")

    def text(name):
        return (folder / name).read_text(encoding="utf-8")

    def todo(count, commands, stay=""):
        put("todo.sh", f"round={count}\nstay={stay}\n{commands}\n")

    def wait_done(vm, count):
        deadline = time.monotonic() + 90
        while f"MCF-DONE-{vm}-{count}-" not in console(vm):
            assert time.monotonic() < deadline, f"{vm} did not use its USB drive; see {HOME}"
            time.sleep(0.5)

    for vm, kind in (("vm-a", "scsi"), ("vm-b", "virtio")):
        cli("vm", "create", vm, "--base", "ubuntu.img", "--memory", "1024", "--password", PASSWORD, "--disk-type", kind)
        (HOME / "vms" / vm / "seed" / "user-data").write_text(USB_TEST, newline="\n")
    for name in ("both.txt", "gone.txt", "same.txt", "Long folder name/éß 你好.txt"):
        put(name, "from here\n")
    (folder / "big.bin").write_bytes(bytes(range(256)) * 40000)
    todo(1, """hostname >>both.txt; rm -f gone.txt; hostname >"new from $(hostname).txt"
        grep -q here Long*/* && sha256sum big.bin | cut -c1-64 >"sum $(hostname).txt"; mkdir -p "made there/deep"; cp big.bin "made there/deep/$(hostname).bin" """)
    cli("vm", "usb", "plug", "vm-a", str(folder), says="has a USB drive")  # one while it is off
    cli("vm", "start", "vm-a", "--headless")
    cli("vm", "start", "vm-b", "--headless")
    wait_ready("vm-b")
    cli("vm", "usb", "plug", "vm-b", str(folder), says="lsblk")  # and one while it runs
    cli("vm", "usb", "plug", "vm-b", str(folder), ok=False, says="already has")
    wait_done("vm-a", 1)
    wait_done("vm-b", 1)
    cli("vm", "usb", "show", "vm-b", says="my files")
    cli("vm", "usb", "unplug", "vm-a", "--delete", says="Deleted in the folder: 1")
    cli("vm", "usb", "unplug", "vm-b", "--delete", says="new name")
    assert text("both.txt") == "from here\nvm-a\n" and text("both (from vm-b).txt") == "from here\nvm-b\n"
    assert text("new from vm-a.txt") == "vm-a\n" and text("new from vm-b.txt") == "vm-b\n" and not (folder / "gone.txt").exists()
    big = (folder / "big.bin").read_bytes()
    for vm in ("vm-a", "vm-b"):
        assert text(f"sum {vm}.txt").strip() == hashlib.sha256(big).hexdigest(), "a file came to the VM damaged"
        assert (folder / "made there" / "deep" / f"{vm}.bin").read_bytes() == big, "a file came back damaged"
        report = text(f"report {vm}.txt")
        assert "fsck=0" in report and "removable=1" in report, report
    # The system must keep the names of its disks.
    assert "root=/dev/sda1 usb=/dev/sdb1" in text("report vm-a.txt") and "root=/dev/vda1 usb=/dev/sda1" in text("report vm-b.txt")
    step("two VMs used the same folder at the same time, and nothing was lost")

    todo(2, "echo more >>same.txt; rm both.txt; sync", stay="yes")
    cli("vm", "usb", "plug", "vm-a", str(folder))
    wait_done("vm-a", 2)
    cli("vm", "usb", "unplug", "vm-a", ok=False, says="still using")
    cli("vm", "usb", "unplug", "vm-a", "--anyway", says="was not unmounted")
    assert text("same.txt") == "from here\n" and text("same (from vm-a).txt") == "from here\nmore\n" and (folder / "both.txt").exists()
    step("a drive that was still mounted was refused, then unplugged without replacing a file")

    todo(3, "echo 3 >three.txt")
    cli("vm", "usb", "plug", "vm-a", str(folder))
    wait_done("vm-a", 3)
    cli("vm", "shutdown", "vm-a")
    cli("vm", "delete", "vm-a", "--yes", ok=False, says="Unplug it first")
    cli("vm", "usb", "unplug", "vm-a")
    assert text("three.txt") == "3\n"
    cli("vm", "usb", "plug", "vm-b", str(folder))
    cli("vm", "usb", "unplug", "vm-b", "--discard", says="Nothing was copied")
    cli("vm", "usb", "show", "vm-b", says="No USB drive")
    cli("vm", "stop", "vm-b")
    cli("vm", "delete", "vm-a", "--yes")
    cli("vm", "delete", "vm-b", "--yes")
    step("a drive was unplugged after its VM was shut down, and one was thrown away")


def make_iso(path, files):
    """Writes the smallest CD that Linux can read, with files in its only folder."""
    def both(n, size):
        return n.to_bytes(size, "little") + n.to_bytes(size, "big")

    def entry(name, sector, size, folder):
        r = both(sector, 4) + both(size, 4) + bytes([126, 1, 1, 0, 0, 0, 0, 2 if folder else 0, 0, 0]) + both(1, 2)
        r += bytes([len(name)]) + name + b"\0" * (len(name) % 2 == 0)
        return bytes([len(r) + 2, 0]) + r

    def pad(data):
        return data + b"\0" * (-len(data) % 2048)

    root, contents = entry(b"\0", 20, 2048, True) + entry(b"\1", 20, 2048, True), b""
    for name, data in sorted(files.items()):
        root += entry(name.upper().encode() + b";1", 21 + len(contents) // 2048, len(data), False)
        contents += pad(data)
    table = b"\1\0" + (20).to_bytes(4, "little") + b"\1\0\0\0", b"\1\0" + (20).to_bytes(4, "big") + b"\0\1\0\0"
    disc = b"\1CD001\1\0" + b" " * 32 + b"TEST".ljust(32) + b"\0" * 8 + both(21 + len(contents) // 2048, 4) + b"\0" * 32
    disc += both(1, 2) * 2 + both(2048, 2) + both(10, 4) + (18).to_bytes(4, "little") + b"\0" * 4 + (19).to_bytes(4, "big") + b"\0" * 4
    disc += entry(b"\0", 20, 2048, True) + b" " * 623 + (b"0" * 16 + b"\0") * 4 + b"\1"
    path.write_bytes(b"\0" * 32768 + pad(disc) + pad(b"\xffCD001\1") + pad(table[0]) + pad(table[1]) + pad(root) + contents)


# Shows what is on each disc. One that says "stay" remains mounted. One that says "hold" does too, and nothing answers the button.
CD_TEST = """#cloud-config
bootcmd:
  - |
    cat >/run/cd.sh <<'END'
    mkdir -p /cd
    while sleep 0.5; do
      mount -o ro /dev/sr0 /cd 2>/dev/null || continue
      read what </cd/what.txt
      [ $what != hold ] || systemctl stop systemd-udevd systemd-udevd-kernel.socket systemd-udevd-control.socket systemd-udevd-varlink.socket
      echo "MCF-CD-$(hostname)-$what-$(sha256sum /cd/data.bin | cut -c1-16)-" >/dev/console
      [ $what != hold ] || exit
      [ $what != stay ] || while dd if=/dev/sr0 of=/dev/null iflag=direct count=4 2>/dev/null; do sleep 0.5; done
      umount -l /cd
    done
    END
    systemd-run --no-block sh /run/cd.sh
"""


def cd():
    folder = FAR / "my discs, all"
    folder.mkdir(parents=True)
    sums = {}

    def disc(what):
        return str(folder / f"{what}.iso")

    def wait_disc(vm, what):
        deadline = time.monotonic() + 90
        while f"MCF-CD-{vm}-{what}-{sums[what]}-" not in console(vm):
            assert time.monotonic() < deadline, f"{vm} did not read its disc '{what}'; see {HOME}"
            time.sleep(0.5)

    for what in ("one", "two", "stay", "hold"):
        data = os.urandom(3000001)
        sums[what] = hashlib.sha256(data).hexdigest()[:16]
        make_iso(folder / f"{what}.iso", {"what.txt": what.encode() + b"\n", "data.bin": data})
    for vm in ("vm-a", "vm-b"):
        cli("vm", "create", vm, "--base", "ubuntu.img", "--memory", "1024", "--password", PASSWORD)
        (HOME / "vms" / vm / "seed" / "user-data").write_text(CD_TEST, newline="\n")
    cli("vm", "cd", "show", "vm-a", says="empty")
    cli("vm", "cd", "eject", "vm-a", ok=False, says="no disc")
    cli("vm", "cd", "insert", "vm-a", str(IMAGE), ok=False, says="ISO")
    cli("vm", "cd", "insert", "vm-a", disc("one"), says="Put the disc")  # while it is off
    cli("vm", "start", "vm-a", "--headless")
    cli("vm", "start", "vm-b", "--headless")
    wait_ready("vm-b")
    cli("vm", "cd", "insert", "vm-b", disc("one"))  # the same one, while it runs
    wait_disc("vm-a", "one")
    wait_disc("vm-b", "one")
    cli("vm", "cd", "show", "vm-b", says="one.iso")
    cli("vm", "cd", "insert", "vm-a", disc("two"))
    wait_disc("vm-a", "two")
    step("two VMs read the same disc, and another one was put in while a VM ran")

    cli("vm", "cd", "insert", "vm-a", disc("stay"))
    wait_disc("vm-a", "stay")
    cli("vm", "cd", "eject", "vm-a", says="Ejected")  # Ubuntu lets go when asked
    cli("vm", "cd", "show", "vm-a", says="empty")
    cli("vm", "cd", "insert", "vm-a", disc("hold"))
    wait_disc("vm-a", "hold")
    cli("vm", "cd", "eject", "vm-a", ok=False, says="still using")
    cli("vm", "cd", "insert", "vm-a", disc("two"), ok=False, says="--anyway")
    cli("vm", "cd", "show", "vm-a", says="hold.iso")
    cli("vm", "cd", "insert", "vm-a", disc("two"), "--anyway")
    cli("vm", "cd", "show", "vm-a", says="two.iso")
    step("a mounted disc was ejected, and one that the VM held was refused first")

    cli("vm", "shutdown", "vm-b")
    cli("vm", "cd", "show", "vm-b", says="one.iso")
    cli("vm", "cd", "eject", "vm-b")
    cli("vm", "stop", "vm-a")
    for vm in ("vm-a", "vm-b"):
        cli("vm", "delete", vm, "--yes")
        assert not (HOME / "vms" / vm).exists()
    assert (folder / "two.iso").exists()
    step("discs stayed in when the VMs were turned off, and their files were kept")


PARTS = {"lifecycle": lifecycle, "images": images, "snapshots": snapshots,
         "scsi-disks": lambda: disks("vm-a", "scsi", "s"), "virtio-disks": lambda: disks("vm-b", "virtio", "v", "--folder", str(FAR)), "usb": usb, "cd": cd}
PASSWORD = 'a "b" \\c'
if len(sys.argv) == 1:
    # The parts share nothing, so run some together. Needs about 4 GB of memory. More VMs at the
    # same time start too slowly.
    failed = []
    for some in (list(PARTS)[:3], list(PARTS)[3:5], list(PARTS)[5:]):
        runs = [subprocess.Popen([sys.executable, __file__, part]) for part in some]
        failed += [r.args[-1] for r in runs if r.wait() != 0]
    print("FAILED: " + ", ".join(failed) if failed else "PASSED")
    sys.exit(bool(failed))

PART = sys.argv[1]
HOME = HOME / PART
FAR = FAR / PART
clean()
(HOME / "images").mkdir(parents=True)
os.link(IMAGE, HOME / "images" / "ubuntu.img")
passed = False
try:
    PARTS[PART]()
    passed = True
finally:
    for vm in ("vm-a", "vm-b", "vm-c"):
        subprocess.run([str(CLI), "--home", str(HOME), "vm", "stop", vm], capture_output=True)
    if passed:
        clean()  # after a failure, the logs stay for inspection
