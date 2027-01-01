#!/usr/bin/env python3
"""用 VHD 模拟 U 盘（避免反复插拔磨损真 U 盘）。

用法：
    python tools/vhd_sim/vhd.py create     # 建 64MB FAT32 虚拟盘并挂到 Z:（已有则跳过）
    python tools/vhd_sim/vhd.py detach     # 拔掉（模拟拔出 U 盘）
    python tools/vhd_sim/vhd.py attach     # 挂上（模拟插入 U 盘）
    python tools/vhd_sim/vhd.py status     # 看当前状态/序列号/卷标

配合 `build.ps1 -TestDrive` 构建的测试版客户端使用：
    set USBCOPY_TEST_REMOVABLE=Z:\
    out\\bin\\release-testdrive\\UsbCopy.exe            # 启动补扫 / 插拔事件都会认这块盘

说明：VHD 的 GetDriveTypeW 是 DRIVE_FIXED（3），不是 DRIVE_REMOVABLE（2）。
所以**只有**带 /DUSBCopy_TEST_FIXED_DRIVE 的测试构建才会把它当可移动盘
（且必须由环境变量 USBCOPY_TEST_REMOVABLE 点名，见 src/common/volume.cpp）。
生产构建完全不读该环境变量 —— 模拟只是验证手段，不改变产品行为。

需要管理员权限（diskpart 建盘/挂载）。
"""
import ctypes
import os
import string
import subprocess
import sys
import tempfile

VHD_DIR = os.path.join(tempfile.gettempdir(), "usbcopy_vhd")
VHD_PATH = os.path.join(VHD_DIR, "usbtest.vhd")
LETTER = "Z"
SIZE_MB = 64
LABEL = "USBSTICK"


def run_diskpart(script_text):
    path = os.path.join(VHD_DIR, "dp.txt")
    with open(path, "w", encoding="ascii") as handle:
        handle.write(script_text)
    proc = subprocess.run(["diskpart", "/s", path], capture_output=True)
    out = proc.stdout.decode("gbk", errors="replace")
    return proc.returncode, out


def volume_info():
    k32 = ctypes.windll.kernel32
    root = LETTER + ":\\"
    if not os.path.exists(root):
        return None
    serial = ctypes.c_ulong(0)
    label = ctypes.create_unicode_buffer(261)
    fs = ctypes.create_unicode_buffer(261)
    if not k32.GetVolumeInformationW(root, label, 261, ctypes.byref(serial), None, None, fs, 261):
        return None
    return {"serial": "%08X" % serial.value, "label": label.value, "fs": fs.value,
            "drive_type": k32.GetDriveTypeW(root)}


def cmd_create():
    os.makedirs(VHD_DIR, exist_ok=True)
    if os.path.exists(VHD_PATH):
        print("VHD 已存在:", VHD_PATH)
    else:
        code, out = run_diskpart(
            'create vdisk file="%s" maximum=%d type=fixed\n' % (VHD_PATH, SIZE_MB))
        if code != 0:
            print(out)
            return 1
        print("已创建 VHD:", VHD_PATH, "(%d MB)" % SIZE_MB)
    if volume_info() is None:
        code, out = run_diskpart(
            'select vdisk file="%s"\nattach vdisk\ncreate partition primary\n'
            'format fs=fat32 label=%s quick\nassign letter=%s\nexit\n'
            % (VHD_PATH, LABEL, LETTER))
        if code != 0:
            print(out)
            return 1
    info = volume_info()
    print("已挂载 %s:  label=%s  fs=%s  serial=%s  driveType=%s"
          % (LETTER, info["label"], info["fs"], info["serial"], info["drive_type"]))
    return 0


def cmd_attach():
    code, out = run_diskpart('select vdisk file="%s"\nattach vdisk\nexit\n' % VHD_PATH)
    if code != 0:
        print(out)
        return 1
    info = volume_info()
    print("已挂载 %s: serial=%s" % (LETTER, info["serial"]) if info else "挂载后取不到卷信息")
    return 0 if info else 1


def cmd_detach():
    code, out = run_diskpart('select vdisk file="%s"\ndetach vdisk\nexit\n' % VHD_PATH)
    if code != 0:
        print(out)
        return 1
    print("已分离（模拟拔盘）")
    return 0


def cmd_status():
    info = volume_info()
    if info is None:
        print("%s: 未挂载" % LETTER)
        return 1
    print("%s: label=%s fs=%s serial=%s driveType=%s"
          % (LETTER, info["label"], info["fs"], info["serial"], info["drive_type"]))
    return 0


COMMANDS = {"create": cmd_create, "attach": cmd_attach, "detach": cmd_detach, "status": cmd_status}

if __name__ == "__main__":
    if len(sys.argv) != 2 or sys.argv[1] not in COMMANDS:
        print(__doc__)
        sys.exit(2)
    sys.exit(COMMANDS[sys.argv[1]]())
