#!/usr/bin/env python3
"""QEMU boot tests for Tushi OS NEXT (Milestone 1).

1. Positive boot: ESP with BOOTX64.EFI + kernel.elf must emit the exact
   serial markers and draw a non-blank identity screen (screendump PPM
   pixel checks). Saves build/first-boot.ppm and build/first-boot.png
   (PNG only if PIL is available; PPM always).
2. Negative: kernel.elf missing  -> TUSHI-NEXT-ERROR kernel-missing.
3. Negative: kernel.elf corrupt  -> TUSHI-NEXT-ERROR kernel-invalid.
   In both cases TUSHI-NEXT-BOOT-OK must NOT appear.

Exit code non-zero on any failure. SKIP is reported, never counted PASS.
Requires qemu-system-x86_64, OVMF and mtools (see BUILDING.md)."""
import os
import re
import shutil
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
passed = failed = skipped = 0


def check(name, cond, detail=""):
    global passed, failed
    if cond:
        passed += 1
        print(f"PASS {name}")
    else:
        failed += 1
        print(f"FAIL {name} {detail}")


def find_ovmf():
    for code, vars_ in [
        ("/usr/share/OVMF/OVMF_CODE_4M.fd", "/usr/share/OVMF/OVMF_VARS_4M.fd"),
        ("/usr/share/OVMF/OVMF_CODE.fd", "/usr/share/OVMF/OVMF_VARS.fd"),
    ]:
        if os.path.exists(code) and os.path.exists(vars_):
            return code, vars_
    return None, None


def run_qemu(esp_img, serial_log, screendump=None, wait_marker=None,
             timeout=30):
    """Boot QEMU, wait for wait_marker in serial log (or timeout), then
    optionally screendump via the monitor and quit. Returns serial text."""
    code, vars_src = find_ovmf()
    vars_copy = os.path.join(BUILD, "OVMF_VARS.test.fd")
    shutil.copy(vars_src, vars_copy)
    mon_path = os.path.join(BUILD, "monitor.sock")
    if os.path.exists(mon_path):
        os.unlink(mon_path)
    if os.path.exists(serial_log):
        os.unlink(serial_log)
    cmd = [
        "qemu-system-x86_64", "-machine", "q35", "-m", "256",
        "-cpu", "qemu64",
        "-drive", f"if=pflash,format=raw,readonly=on,file={code}",
        "-drive", f"if=pflash,format=raw,file={vars_copy}",
        "-drive", f"format=raw,file={esp_img}",
        "-serial", f"file:{serial_log}",
        "-display", "none", "-no-reboot",
        "-monitor", f"unix:{mon_path},server,nowait",
    ]
    err_log = open(serial_log + ".qemu-stderr", "wb")
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=err_log)
    text = ""
    deadline = time.time() + timeout
    try:
        while time.time() < deadline:
            if os.path.exists(serial_log):
                with open(serial_log, "rb") as f:
                    text = f.read().decode("utf-8", "replace")
                if wait_marker and wait_marker in text:
                    break
            if proc.poll() is not None:
                break
            time.sleep(0.25)
        # Give the framebuffer a moment to finish drawing.
        time.sleep(1.0)
        if screendump and proc.poll() is None:
            try:
                with socket.socket(socket.AF_UNIX) as s:
                    s.settimeout(5)
                    s.connect(mon_path)
                    s.recv(4096)
                    s.sendall(f"screendump {screendump}\n".encode())
                    time.sleep(1.0)
                    s.sendall(b"quit\n")
                    time.sleep(0.5)
            except OSError as e:
                print(f"monitor error: {e}")
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
    if os.path.exists(serial_log):
        with open(serial_log, "rb") as f:
            text = f.read().decode("utf-8", "replace")
    return text


def read_ppm(path):
    with open(path, "rb") as f:
        data = f.read()
    # Parse P6 header (whitespace separated, optional comments).
    tokens, i = [], 0
    while len(tokens) < 4:
        while i < len(data) and chr(data[i]) in " \t\r\n":
            i += 1
        if data[i:i + 1] == b"#":
            while data[i:i + 1] != b"\n":
                i += 1
            continue
        start = i
        while i < len(data) and chr(data[i]) not in " \t\r\n":
            i += 1
        tokens.append(data[start:i].decode())
    i += 1  # single whitespace after maxval
    assert tokens[0] == "P6", tokens
    w, h = int(tokens[1]), int(tokens[2])
    return w, h, data[i:i + w * h * 3]


def main():
    global skipped
    if not shutil.which("qemu-system-x86_64") or not find_ovmf()[0]:
        print("SKIP qemu/ovmf not installed (see BUILDING.md)")
        print("BOOT-TESTS PASS=0 FAIL=0 SKIP=1")
        return 1  # a skipped boot test is not a passing boot test

    esp = os.path.join(BUILD, "esp.img")
    ppm = os.path.join(BUILD, "first-boot.ppm")
    for stale in (ppm, os.path.join(BUILD, "first-boot.png")):
        if os.path.exists(stale):
            os.unlink(stale)  # never let a stale screendump pass
    serial = run_qemu(esp, os.path.join(BUILD, "serial.log"),
                      screendump=ppm, wait_marker="TUSHI-NEXT-BOOT-OK")
    print("--- serial (positive boot) ---")
    print(serial.strip())
    print("------------------------------")
    check("boot marker TUSHI-NEXT-BOOT-OK exactly once",
          serial.count("TUSHI-NEXT-BOOT-OK") == 1)
    check("no panic marker", "TUSHI-NEXT-PANIC" not in serial)
    m = re.search(r"FB=(\d+)x(\d+) STRIDE=(\d+)", serial)
    check("framebuffer marker", bool(m) and int(m.group(1)) >= 640
          and int(m.group(2)) >= 480, serial[-200:])
    m = re.search(r"RAM_MIB=(\d+)", serial)
    check("ram marker plausible (256 MiB VM)",
          bool(m) and 100 <= int(m.group(1)) <= 256,
          m.group(0) if m else "missing")
    check("rsdp marker", "RSDP=present" in serial)
    check("mem regions marker", bool(re.search(r"MEM_REGIONS=[1-9]\d*", serial)))

    if os.path.exists(ppm):
        w, h, px = read_ppm(ppm)
        nonblack = sum(1 for i in range(0, len(px), 3 * 997)
                       if px[i] or px[i + 1] or px[i + 2])
        samples = len(range(0, len(px), 3 * 997))
        check("screendump dimensions", w >= 640 and h >= 480, f"{w}x{h}")
        check("screendump mostly non-black", nonblack > samples * 0.8,
              f"{nonblack}/{samples}")
        # Top-left pixel is the signature gradient top (dark blue 0x0b1e4b).
        r, g, b = px[0], px[1], px[2]
        check("screendump gradient corner is dark blue",
              b > 40 and b > r and r < 60, f"rgb=({r},{g},{b})")
        try:
            from PIL import Image
            Image.frombytes("RGB", (w, h), px).save(
                os.path.join(BUILD, "first-boot.png"))
            print("saved build/first-boot.png")
        except ImportError:
            skipped += 1
            print("SKIP png export (PIL not installed); PPM kept")
    else:
        check("screendump exists", False, ppm)

    # Negative tests: build variant ESP images.
    efi = os.path.join(BUILD, "BOOTX64.EFI")
    for name, kernel_arg, marker in [
        ("missing", None, "TUSHI-NEXT-ERROR kernel-missing"),
        ("corrupt", os.path.join(BUILD, "corrupt-kernel.elf"),
         "TUSHI-NEXT-ERROR kernel-invalid"),
    ]:
        if name == "corrupt":
            with open(kernel_arg, "wb") as f:
                f.write(b"this is not an ELF file" * 16)
        img = os.path.join(BUILD, f"esp-{name}.img")
        cmd = [os.path.join(ROOT, "scripts", "make-esp.sh"), img, efi]
        if kernel_arg:
            cmd.append(kernel_arg)
        subprocess.run(cmd, check=True, capture_output=True)
        serial = run_qemu(img, os.path.join(BUILD, f"serial-{name}.log"),
                          wait_marker="TUSHI-NEXT-ERROR", timeout=20)
        check(f"negative {name}: controlled error", marker in serial,
              serial.strip()[-200:])
        check(f"negative {name}: no boot-ok",
              "TUSHI-NEXT-BOOT-OK" not in serial)

    print(f"BOOT-TESTS PASS={passed} FAIL={failed} SKIP={skipped}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
