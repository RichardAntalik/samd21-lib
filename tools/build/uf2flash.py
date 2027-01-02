#!/usr/bin/env python3
"""uf2flash.py - flash SAMD21 firmware through the UF2 USB mass-storage bootloader.

Converts the .bin to .uf2 with the bundled uf2conv.py, then copies the image
onto the bootloader's virtual disk. The bootloader flashes it and reboots
into the new firmware.

Usage: uf2flash.py <firmware.bin>
       UF2_SERIAL=<chip-serial> uf2flash.py <firmware.bin>

The UF2 volume is identified by kernel topology, not by guessing: the SCSI
host of a USB mass-storage interface is registered as a child of that
interface's sysfs node, so a block device found under the interfaces of the
239a:001e device provably belongs to it. The chip's USB serial (derived from
its unique ID, identical in the app and bootloader firmware) proves the
volume is the same chip we touched; set UF2_SERIAL to pin a specific board
when several are connected.
"""

import glob
import os
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
UF2CONV = os.path.join(HERE, "uf2conv.py")

# VID:PID pairs: app firmware vs UF2 bootloader
APP_VID, APP_PID = "0666", "0666"
BL_VID, BL_PID = "239a", "001e"

USB_DEVICES = "/sys/bus/usb/devices"
BLOCK_DEVICES = "/sys/block"


def die(msg):
    print(f"Error: {msg}", file=sys.stderr)
    sys.exit(1)


def check(cmd):
    r = subprocess.run(cmd)
    if r.returncode != 0:
        die(f"command failed ({r.returncode}): {' '.join(cmd)}")


def read_sysfs(path):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return None


def find_usb_dev(vid, pid, serial=None):
    """Return the sysfs path of the USB device with the given VID/PID
    (serial must match if given), or None."""
    for d in glob.glob(os.path.join(USB_DEVICES, "*")):
        v = read_sysfs(os.path.join(d, "idVendor"))
        if v is None:
            continue
        p = read_sysfs(os.path.join(d, "idProduct"))
        if v != vid:
            continue
        if p != pid:
            continue
        if serial is not None:
            s = read_sysfs(os.path.join(d, "serial"))
            if s != serial:
                continue
        return d
    return None


def find_blk_of_usb_dev(usbd):
    """Return the block-device name owned by the given USB device, or None."""
    ifaces = [os.path.realpath(p) for p in glob.glob(usbd + ":*")]
    for blk in glob.glob(os.path.join(BLOCK_DEVICES, "*")):
        name = os.path.basename(blk)
        dev_link = os.path.join(blk, "device")
        if not os.path.exists(dev_link):
            continue
        real = os.path.realpath(dev_link)
        for iface in ifaces:
            if real.startswith(iface + os.sep):
                return name
    return None


def find_uf2_vol_fallback():
    """Last-resort volume detection: first removable vfat disk."""
    try:
        r = subprocess.run(["lsblk", "-ln", "-o", "NAME,RM,FSTYPE,TYPE"],
                           capture_output=True, text=True)
    except OSError:
        return None
    for line in r.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 4 and parts[1] == "1" and parts[2] == "vfat" and parts[3] == "disk":
            return "/dev/" + parts[0]
    return None


def find_port(vid, pid):
    """Return the ttyACM device with the given VID/PID, or None."""
    for dev in sorted(glob.glob("/dev/ttyACM*")):
        try:
            out = subprocess.run(["udevadm", "info", "--query=property",
                                  "--name=" + dev],
                                 capture_output=True, text=True).stdout
        except OSError:
            continue
        props = dict(line.split("=", 1) for line in out.splitlines() if "=" in line)
        vp = props.get("ID_VENDOR_ID", "").lower() + ":" + props.get("ID_MODEL_ID", "").lower()
        if vp == vid + ":" + pid:
            return dev
    return None


def touch(port):
    """1200-baud DTR touch to reset the app into the bootloader."""
    try:
        import serial
    except ImportError:
        die("pyserial is required for the 1200-baud touch (pip install pyserial)")
    try:
        s = serial.Serial(port, 1200)
        s.dtr = False
        time.sleep(0.1)
        s.close()
    except Exception:
        pass  # device resets mid-call; the touch itself worked


def main():
    if len(sys.argv) != 2:
        die(f"usage: {os.path.basename(sys.argv[0])} <firmware.bin>")
    firmware = sys.argv[1]
    if not os.path.isfile(firmware):
        die(f"{firmware} not found")
    if not os.path.isfile(UF2CONV):
        die(f"{UF2CONV} not found")

    # Serial the bootloader must present (chip unique ID). Empty = no check.
    expected_serial = os.environ.get("UF2_SERIAL", "")

    # 1. Convert bin -> uf2 (uf2conv.py defaults to base address 0x2000,
    #    which is where this bootloader expects the application)
    uf2 = firmware[:-4] + ".uf2" if firmware.lower().endswith(".bin") else firmware + ".uf2"
    check([sys.executable, UF2CONV, firmware, "-o", uf2, "-c"])

    # 2. Get the board into the UF2 bootloader
    if not find_port(BL_VID, BL_PID):
        app_port = find_port(APP_VID, APP_PID)
        if app_port is None:
            if find_usb_dev(BL_VID, BL_PID, expected_serial) is None:
                die("no board found on /dev/ttyACM* or USB "
                    f"(app {APP_VID}:{APP_PID} or bootloader {BL_VID}:{BL_PID}). "
                    "If the board has no firmware yet, put it in bootloader mode "
                    "manually (double-tap reset).")
        else:
            if expected_serial:
                if find_usb_dev(APP_VID, APP_PID, expected_serial) is None:
                    die(f"no {APP_VID}:{APP_PID} device with serial "
                        f"{expected_serial} is present")
            else:
                app_usbdev = find_usb_dev(APP_VID, APP_PID)
                if app_usbdev is not None:
                    expected_serial = read_sysfs(os.path.join(app_usbdev, "serial")) or ""
            touch(app_port)

    # 3. Wait for the bootloader's UF2 volume, identified via the USB topology
    uf2dev = None
    for _ in range(100):
        bl_usbdev = find_usb_dev(BL_VID, BL_PID, expected_serial)
        if bl_usbdev is not None:
            blk = find_blk_of_usb_dev(bl_usbdev)
            if blk:
                uf2dev = "/dev/" + blk
                break
        elif not expected_serial:
            blk = find_uf2_vol_fallback()
            if blk:
                uf2dev = blk
                break
        time.sleep(0.1)
    if uf2dev is None:
        extra = ""
        if expected_serial:
            extra = f"No {BL_VID}:{BL_PID} device with serial {expected_serial} showed up. "
        die("UF2 volume did not appear. " + extra +
            "The board may not be in bootloader mode - try double-tapping its reset button.")

    # 4. Mount the volume and copy the firmware onto it
    r = subprocess.run(["findmnt", "-rn", "-o", "TARGET", "--source", uf2dev],
                       capture_output=True, text=True)
    mnt = r.stdout.strip()
    own_mnt = True
    if mnt:
        own_mnt = False
    else:
        mnt = tempfile.mkdtemp(prefix="uf2flash.")
        subprocess.run(["sudo", "-n", "mkdir", "-p", mnt])
        subprocess.run(["sudo", "-n", "umount", mnt], capture_output=True)
        r = subprocess.run(["sudo", "-n", "mount", "-t", "vfat", uf2dev, mnt],
                           capture_output=True, text=True)
        if r.returncode != 0:
            r = subprocess.run(["sudo", "-n", "mount", uf2dev, mnt],
                               capture_output=True, text=True)
            if r.returncode != 0:
                die(f"failed to mount {uf2dev}")

    info_ok = os.path.isfile(os.path.join(mnt, "INFO_UF2.TXT"))
    if not info_ok:
        if own_mnt:
            subprocess.run(["sudo", "umount", mnt], capture_output=True)
            os.rmdir(mnt)
        die(f"{uf2dev} has no INFO_UF2.TXT - not a UF2 volume, refusing to write.")

    check(["sudo", "cp", uf2, mnt + "/"])
    check(["sudo", "sync"])

    # 5. Unmount our own mount and wait for the board to reboot into the app
    if own_mnt:
        subprocess.run(["sudo", "umount", mnt], capture_output=True)
        try:
            os.rmdir(mnt)
        except OSError:
            pass

    for _ in range(60):
        if find_port(APP_VID, APP_PID):
            return
        time.sleep(0.5)
    die(f"board did not come back as {APP_VID}:{APP_PID}. Check the cable/power.")


if __name__ == "__main__":
    main()