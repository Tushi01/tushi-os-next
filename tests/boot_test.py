#!/usr/bin/env python3
"""QEMU boot tests for Tushi OS NEXT (Milestones 1-4).

1. Positive boot: ESP with BOOTX64.EFI + kernel.elf must emit the exact
   serial markers and draw a non-blank identity screen (screendump PPM
   pixel checks). Saves build/first-boot.ppm and build/first-boot.png
   (PNG only if PIL is available; PPM always).
2. Negative: kernel.elf missing  -> TUSHI-NEXT-ERROR kernel-missing.
3. Negative: kernel.elf corrupt  -> TUSHI-NEXT-ERROR kernel-invalid.
   In both cases TUSHI-NEXT-BOOT-OK must NOT appear.
4. M2 markers (GDT/IDT/PMM/VMM/HEAP/TIMER) exactly once, PMM accounting
   coherent at 128/256/512 MiB RAM.
5. Induced-fault kernels (unmapped/RO-write/NX-exec/div0/guard page):
   exception dump with expected CR2/error bits + controlled panic,
   no BOOT-OK, no triple-fault reset loop.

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
             timeout=30, mem_mib=256, disk_img=None):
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
        "qemu-system-x86_64", "-machine", "q35", "-m", str(mem_mib),
        "-cpu", "qemu64",
        "-drive", f"if=pflash,format=raw,readonly=on,file={code}",
        "-drive", f"if=pflash,format=raw,file={vars_copy}",
        "-drive", f"format=raw,file={esp_img}",
        "-serial", f"file:{serial_log}",
        "-display", "none", "-no-reboot",
        "-monitor", f"unix:{mon_path},server,nowait",
    ]
    if disk_img:
        cmd += ["-drive", f"if=none,format=raw,file={disk_img},id=vd0",
                "-device", "virtio-blk-pci,drive=vd0"]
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
    for marker in ["GDT-OK", "IDT-OK", "PMM-OK", "VMM-OK", "HEAP-OK",
                   "TIMER-OK", "TUSHI-NEXT-M2-OK",
                   "SCHED-OK", "MUTEX-OK", "SEM-OK", "USER-OK",
                   "EXIT-OK", "SYSCALL-OK", "IPC-OK", "ISOLATION-OK",
                   "REVIEW-M3-OK", "IPC-FILL-OK", "FPU-OK-1", "FPU-OK-2",
                   "TUSHI-NEXT-M3-OK"]:
        check(f"marker {marker} exactly once",
              serial.count(marker + "\n") + serial.count(marker + "\r") == 1,
              f"count={serial.count(marker)}")
    mt = re.search(r"PMM_USABLE_PAGES=(\d+)", serial)
    mf = re.search(r"PMM_FREE_PAGES=(\d+)", serial)
    check("pmm accounting coherent (256 MiB)",
          bool(mt and mf) and 0 < int(mf.group(1)) <= int(mt.group(1))
          and 100 <= int(mt.group(1)) * 4096 // (1024 * 1024) <= 256,
          f"total={mt.group(1) if mt else '?'} free={mf.group(1) if mf else '?'}")
    check("no disk: M4 skipped cleanly", "M4-SKIP-NODISK" in serial
          and "TUSHI-NEXT-M4-OK" not in serial)
    check("user hello from ring3", serial.count("USER-HELLO pid=") >= 2)
    check("hostile syscall args rejected", "HOSTILE-OK" in serial)
    check("ipc ping-pong verified in user", "IPC-PINGPONG-OK" in serial)
    check("same-VA data isolation", "DATA-OK-17" in serial
          and "DATA-OK-119" in serial)
    check("user faults terminated x4", serial.count("USER-FAULT pid=") == 4)
    mk = re.search(r"TIMER_TICKS=(\d+)", serial)
    check("timer ticks advanced", bool(mk) and int(mk.group(1)) >= 30,
          mk.group(0) if mk else "missing")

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
        ci = ((h // 2) * w + w // 2) * 3
        check("screendump panel centre is panel colour",
              abs(px[ci] - 0x10) < 24 and abs(px[ci + 2] - 0x3f) < 32,
              f"rgb=({px[ci]},{px[ci+1]},{px[ci+2]})")
        check("screendump gradient corner is dark blue",
              b > 40 and b > r and r < 60, f"rgb=({r},{g},{b})")
        try:
            from PIL import Image
            Image.frombytes("RGB", (w, h), px).save(
                os.path.join(BUILD, "first-boot.png"))
            Image.frombytes("RGB", (w, h), px).save(
                os.path.join(BUILD, "m3-boot.png"))
            print("saved build/first-boot.png and build/m3-boot.png")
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

    # PMM accounting must scale with VM RAM.
    free_by_mem = {}
    for mem in (128, 512):
        serial = run_qemu(esp, os.path.join(BUILD, f"serial-{mem}m.log"),
                          wait_marker="TUSHI-NEXT-M3-OK", mem_mib=mem)
        mf = re.search(r"PMM_FREE_PAGES=(\d+)", serial)
        free_mib = int(mf.group(1)) * 4096 // (1024 * 1024) if mf else -1
        free_by_mem[mem] = free_mib
        check(f"boot {mem} MiB: M3-OK + free RAM plausible",
              "TUSHI-NEXT-M3-OK" in serial and "TUSHI-NEXT-PANIC" not in serial
              and mem // 3 <= free_mib <= mem,
              f"free_mib={free_mib}")
    check("pmm free scales with RAM", free_by_mem[512] > free_by_mem[128] + 200,
          str(free_by_mem))

    # Induced faults: each must dump + panic controllably, never BOOT-OK.
    fault_expect = [
        # name, cr2 hex or None, error-bit predicate description
        ("pf-unmapped", "0x400000000000", lambda e: e & 1 == 0),
        ("pf-ro", None, lambda e: e & 0b11 == 0b11),          # present+write
        ("pf-nx", None, lambda e: e & 0b10001 == 0b10001),    # present+ifetch
        ("div0", None, None),
        ("pf-guard", "0xffffb00000000000", lambda e: e & 1 == 0),
        ("pf-identity", "0x100000", lambda e: e & 1 == 0),
    ]
    for name, want_cr2, err_pred in fault_expect:
        img = os.path.join(BUILD, f"esp-fault-{name}.img")
        subprocess.run([os.path.join(ROOT, "scripts", "make-esp.sh"), img,
                        efi, os.path.join(BUILD, f"kernel-fault-{name}.elf")],
                       check=True, capture_output=True)
        serial = run_qemu(img, os.path.join(BUILD, f"serial-fault-{name}.log"),
                          wait_marker="TUSHI-NEXT-PANIC", timeout=25)
        check(f"fault {name}: armed + controlled panic",
              "FAULT-ARMED" in serial
              and serial.count("TUSHI-NEXT-PANIC") == 1
              and "TUSHI-NEXT-BOOT-OK" not in serial
              and "TUSHI-NEXT-M2-OK" not in serial,
              serial.strip()[-300:])
        if name == "div0":
            check("fault div0: #DE dump", "#DE divide error" in serial,
                  serial.strip()[-300:])
        else:
            mc = re.search(r"FAULT-CR2=(0x[0-9a-f]+)", serial)
            me = re.search(r"FAULT-ERR=(0x[0-9a-f]+)", serial)
            check(f"fault {name}: CR2/error bits",
                  bool(mc and me)
                  and (want_cr2 is None or mc.group(1) == want_cr2)
                  and (name != "pf-ro" or mc.group(1).startswith("0xffffffff800"))
                  and (name != "pf-nx" or mc.group(1).startswith("0xffffa000"))
                  and err_pred(int(me.group(1), 16)),
                  f"cr2={mc.group(1) if mc else '?'} err={me.group(1) if me else '?'}")

    # M4: virtio-blk disk, persistence across two boots + corrupt.
    disk = os.path.join(BUILD, "test-disk.img")
    with open(disk, "wb") as f:
        f.truncate(16 * 1024 * 1024)
    serial = run_qemu(esp, os.path.join(BUILD, "serial-disk1.log"),
                      wait_marker="TUSHI-NEXT-M4-OK", timeout=40,
                      disk_img=disk)
    check("disk boot1: pci+virtio+format+persist wrote",
          all(m in serial for m in ["PCI-OK", "VIRTIO-BLK-OK",
              "PERSIST-WROTE", "TUSHIFS-OK", "VFS-OK",
              "FILE-RING3-OK", "TUSHI-NEXT-M4-OK",
              "TUSHI-NEXT-BOOT-OK"])
          and "TUSHI-NEXT-PANIC" not in serial,
          serial.strip()[-300:])
    ppm4 = os.path.join(BUILD, "m4-boot.ppm")
    if os.path.exists(ppm4):
        os.unlink(ppm4)
    serial = run_qemu(esp, os.path.join(BUILD, "serial-disk2.log"),
                      screendump=ppm4, wait_marker="TUSHI-NEXT-M4-OK",
                      timeout=40, disk_img=disk)
    check("disk boot2: persistence verified",
          "PERSIST-OK" in serial and "PERSIST-WROTE" not in serial
          and "TUSHI-NEXT-M4-OK" in serial
          and "TUSHI-NEXT-PANIC" not in serial,
          serial.strip()[-300:])
    if os.path.exists(ppm4):
        w, h, px = read_ppm(ppm4)
        ci = ((h // 2) * w + w // 2) * 3
        check("m4 screendump panel", w >= 640
              and abs(px[ci] - 0x10) < 24 and abs(px[ci + 2] - 0x3f) < 32,
              f"{w}x{h} rgb=({px[ci]},{px[ci+1]},{px[ci+2]})")
        try:
            from PIL import Image
            Image.frombytes("RGB", (w, h), px).save(
                os.path.join(BUILD, "m4-boot.png"))
            print("saved build/m4-boot.png")
        except ImportError:
            skipped += 1
            print("SKIP m4 png export (PIL not installed); PPM kept")
    else:
        check("m4 screendump exists", False, ppm4)

    corrupt = os.path.join(BUILD, "corrupt-disk.img")
    with open(corrupt, "wb") as f:
        f.write(b"TUSHIFS1" + b"\xde\xad\xbe\xef" * 1024)
        f.truncate(16 * 1024 * 1024)
    serial = run_qemu(esp, os.path.join(BUILD, "serial-corrupt.log"),
                      wait_marker="TUSHIFS-CORRUPT-REJECTED", timeout=40,
                      disk_img=corrupt)
    check("corrupt fs: mount refused, kernel alive",
          "TUSHIFS-CORRUPT-REJECTED" in serial
          and "TUSHI-NEXT-BOOT-OK" in serial
          and "TUSHI-NEXT-M4-OK" not in serial
          and "TUSHI-NEXT-PANIC" not in serial,
          serial.strip()[-300:])

    print(f"BOOT-TESTS PASS={passed} FAIL={failed} SKIP={skipped}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
