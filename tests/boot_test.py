#!/usr/bin/env python3
"""QEMU boot tests for Tushi OS NEXT (Milestones 1-10).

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

# Sessions booting the populated disk run the whole gated
# self-test chain (M3-M6 incl. CPython/GNU tools/glibc2/
# timestamps, then M9) before BOOT-OK/M7/desktop markers.
# PR #19 CI: 4 boot runs truncated mid-M6 at the old 180 s
# (gui/m9 waits were 60 s) under TCG -- the guest was still
# progressing, just slower than the budget. All such waits
# are marker-driven and exit as soon as the marker lands, so
# a generous cap costs nothing on a passing run and only
# bounds a real hang (CI boot job cap is 60 min). Short
# post-boot interaction waits and no-selftest boots
# (installed/corrupt/m5/negative/fault) keep their budgets.
# Round 2 (420 s in place, still red): the remaining failure
# was NOT a timeout at all -- local repro boot1+boot2 in
# 33 s/31 s, M6 aborting at TOOLS-FAIL tar-mtime-restore
# (BusyBox test -ot compares whole seconds; see
# tools-test.sh), BOOT-OK/desktop still reached, explorer
# pid=326 exactly as in CI. Raising this cap further would
# have hidden nothing and fixed nothing; run_qemu now logs
# marker-vs-timeout and elapsed per session, and the disk
# checks print the guest FAIL lines, so the next red run
# is diagnosable from the CI log alone.
FULL_BOOT_TIMEOUT = 420


def check(name, cond, detail=""):
    global passed, failed
    if cond:
        passed += 1
        print(f"PASS {name}")
    else:
        failed += 1
        print(f"FAIL {name} {detail}")


def fail_excerpt(serial):
    """Check-failure detail: guest FAIL/ERROR lines plus the
    serial tail. The tail alone hid the actual failure in
    PR #19 round 2 (M6 aborted mid-chain, then BOOT-OK and
    the desktop filled the last 300 chars, so the log showed
    APP-LAUNCHED explorer instead of TOOLS-FAIL ...)."""
    bad = [ln.strip() for ln in serial.splitlines()
           if ("FAIL" in ln and not ln.rstrip().endswith("-OK"))
           or "[ERROR]" in ln]
    return (" | ".join(bad[-6:]) + " || tail: "
            + serial.strip()[-200:])


def find_ovmf():
    for code, vars_ in [
        ("/usr/share/OVMF/OVMF_CODE_4M.fd", "/usr/share/OVMF/OVMF_VARS_4M.fd"),
        ("/usr/share/OVMF/OVMF_CODE.fd", "/usr/share/OVMF/OVMF_VARS.fd"),
    ]:
        if os.path.exists(code) and os.path.exists(vars_):
            return code, vars_
    return None, None


def run_qemu(esp_img, serial_log, screendump=None, wait_marker=None,
             timeout=30, mem_mib=256, disk_img=None, extra_args=None):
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
        "-cpu", "qemu64,+rdrand,+rdseed,+smap,+smep",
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
    if extra_args:
        cmd += extra_args
    err_log = open(serial_log + ".qemu-stderr", "wb")
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=err_log)
    # Continuous drain of the serial log: only the bytes
    # appended since the last poll are read, so the host
    # keeps up with the guest burst for the whole session
    # instead of re-reading ~100 KB every 250 ms. The serial
    # backend is a regular file on purpose: QEMU write()s it
    # synchronously in the vCPU thread, so it can never
    # back-pressure the guest UART the way an undrained
    # socket chardev did (Wayland byte-loss, see
    # run_qemu_shell); no drain thread is needed or wanted.
    # Exit is marker-driven: as soon as wait_marker lands,
    # however generous the deadline. The outcome line makes
    # timeout-vs-marker-vs-exit visible in the CI log.
    text = ""
    offset = 0
    started = time.time()
    deadline = started + timeout
    outcome = "timeout"
    try:
        while time.time() < deadline:
            if os.path.exists(serial_log):
                with open(serial_log, "rb") as f:
                    f.seek(offset)
                    chunk = f.read()
                if chunk:
                    offset += len(chunk)
                    text += chunk.decode("utf-8", "replace")
                if wait_marker and wait_marker in text:
                    outcome = "marker"
                    break
            if proc.poll() is not None:
                outcome = "exited"
                break
            time.sleep(0.25)
        print(f"run_qemu {os.path.basename(serial_log)}: "
              f"{outcome} after {time.time() - started:.1f}s "
              f"(wait={wait_marker!r} cap={timeout}s "
              f"bytes={offset})", flush=True)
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



def esp_variant(esp, name, files):
    """Copy the ESP image and add small files to its FAT partition
    (offset 1 MiB, see scripts/make-esp.sh) via mtools."""
    img = os.path.join(BUILD, f"esp-{name}.img")
    shutil.copy(esp, img)
    for fname, content in files.items():
        tmp = os.path.join(BUILD, f".variant-{fname}")
        with open(tmp, "w") as f:
            f.write(content)
        subprocess.run(["mcopy", "-o", "-i", f"{img}@@1048576", tmp,
                        f"::/{fname}"], check=True, capture_output=True)
        os.unlink(tmp)
    return img


def run_qemu_shell(esp_img, disk_img, timeout=600):
    """Boot with serial on a unix socket, drive the interactive
    native shell with real UART input, return the transcript.

    M12 CI fix (run 51831626310: PASS=156 FAIL=2, both checks from
    this session): the transcript reached win-gui completion but
    the exit command and the single F2 sendkey never took effect
    before the 120 s deadline. Root cause class: one-shot,
    prompt-count-only driving on a slow TCG runner -- a prompt
    split/dropped in the serial chardev stalls every later
    command, and one lost PS/2 F2 is never retried. The driver is
    now marker/event driven with bounded recovery, assertions
    unchanged:
    - each command has a completion marker; the next command goes
      out on a fresh prompt, or after the marker + an idle serial
      line (a bare newline first elicits a fresh prompt, so a lost
      prompt byte cannot deadlock the session);
    - F2 is re-sent every 4 s until THEME-LIGHT appears, max 6
      sends, only while the desktop is demonstrably alive
      (WINDOW-DEAD seen, no DESKTOP-RESPAWN/panic). The toggle
      is NOT idempotent: if an F2 took effect but its marker
      byte was lost, a re-send toggles back to dark and the
      next re-send to light again -- bounded oscillation, each
      toggle emits a marker, and the count is logged. It can
      never fake the check: THEME-LIGHT must still appear.
    - `exit` is re-sent (max 3, counted/logged) only on a fresh
      prompt after the win-gui completion marker with no
      SHELL-RESPAWN seen. Honest residual risk: if exit worked
      but the SHELL-RESPAWN marker itself was lost, a re-send
      exits the respawned shell too (init respawns it again);
      the bound keeps that from looping, and the check still
      requires a real SHELL-RESPAWN marker.
    - prompt counting tolerates a dropped trailing space
      ("tushi>" instead of "tushi> ").
    Wayland CI fix (runs 51883857316/51883847941, boot 167/1):
    reproduced locally 3/3 -- the desktop's back-to-back
    WINDOW-OPEN / WAYLAND-WINDOW-OPEN printf burst lost ~11
    contiguous bytes early in the second line ("WAW-OPEN ..."),
    so the check failed although the window, configure, input
    and screendump all worked. The guest UART putc waits for
    THRE with a bounded poll and then writes anyway; when the
    QEMU chardev stops draining (host driver blind-sleeping in
    monitor ops / after a command instead of recv-ing the
    serial socket, screendump blocking QEMU's main loop), the
    TX FIFO stays full past the bound and bytes are dropped.
    The driver now drains the serial socket continuously
    (every former blind sleep is a drain wait), takes the
    Wayland screendump BEFORE injecting the key so INPUT-OK
    cannot race the screendump, and the guest putc poll bound
    is raised with pause (drivers/serial.c). Assertions
    unchanged; no marker is duplicated.
    Timeout 600 s (was 180, before 120): the session first
    traverses the full gated self-test boot (see
    FULL_BOOT_TIMEOUT), then nine shell commands including a
    desktop crash client and a Win32 GUI app under CI TCG; the
    per-event idle bounds below remain the real anti-hang guard.
    """
    code, vars_src = find_ovmf()
    vars_copy = os.path.join(BUILD, "OVMF_VARS.shell.fd")
    shutil.copy(vars_src, vars_copy)
    ser_path = os.path.join(BUILD, "serial-shell.sock")
    mon_path = os.path.join(BUILD, "monitor-shell.sock")
    for p in (ser_path, mon_path):
        if os.path.exists(p):
            os.unlink(p)
    cmd = [
        "qemu-system-x86_64", "-machine", "q35", "-m", "256",
        "-cpu", "qemu64,+rdrand,+rdseed,+smap,+smep",
        "-drive", f"if=pflash,format=raw,readonly=on,file={code}",
        "-drive", f"if=pflash,format=raw,file={vars_copy}",
        "-drive", f"format=raw,file={esp_img}",
        "-drive", f"if=none,format=raw,file={disk_img},id=vd0",
        "-device", "virtio-blk-pci,drive=vd0",
        "-serial", f"unix:{ser_path},server,nowait",
        "-display", "none", "-no-reboot",
        "-monitor", f"unix:{mon_path},server,nowait",
    ]
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    transcript = b""
    sock = None
    deadline = time.time() + timeout
    # (command, completion marker that proves it ran)
    commands = [(b"help\n", "comandi:"),
                (b"ls /bin\n", "linux-hello"),
                (b"cat /etc/motd\n", "Benvenuto su Tushi OS NEXT"),
                (b"echo ciao-shell\n", "ciao-shell"),
                (b"run /bin/hello world\n", "[exit 42]"),
                (b"hwinfo\n", "HWREPORT-OK"),
                (b"run /bin/crashclient\n", "WINDOW-DEAD CrashTest"),
                (b"run /bin/win-gui.exe\n", "WINDOW-CLOSED Win32App"),
                # Completion = desktop cleanup marker, not client
                # DONE: sending `exit` at DONE races the async
                # UNMAP/WINDOW-CLOSED prints against shell respawn
                # output and can interleave/drop the marker bytes.
                (b"run /bin/musl-wayland\n",
                 "WINDOW-CLOSED WaylandTest"),
                (b"run /bin/musl-wayland-real\n",
                 "WINDOW-CLOSED LibWaylandTest"),
                (b"exit\n", "SHELL-RESPAWN")]
    sent = 0
    prompts_seen = 0
    last_rx = time.time()
    last_send = 0.0
    nudged_at = 0.0
    f2_next = 0.0
    exit_resends = 0
    f2_sends = 0
    wl_key_next = 0.0
    wl_key_sends = 0
    wl_shot_done = False
    wl_ready_at = None
    wl2_shot_done = False
    wl2_ready_at = None
    wl2_key_next = 0.0
    wl2_key_sends = 0
    prompts_at_exit = None
    respawn_at = None

    def drain_for(seconds):
        # Recv serial output for `seconds` instead of blind
        # sleeping: an undrained chardev back-pressures the
        # guest UART FIFO and its bounded THRE poll then drops
        # marker bytes (see docstring).
        nonlocal transcript, last_rx
        end = time.time() + seconds
        while sock is not None:
            left = end - time.time()
            if left <= 0:
                break
            sock.settimeout(left)
            try:
                data = sock.recv(65536)
            except (socket.timeout, OSError):
                break
            if data:
                transcript += data
                last_rx = time.time()
        if sock is not None:
            sock.settimeout(0.5)

    def monitor_cmd(payload, wait=0.5):
        # Keep the monitor socket open while draining: closing
        # it immediately after sendall can make QEMU discard
        # the command before processing it (sendkey lost).
        try:
            with socket.socket(socket.AF_UNIX) as ms:
                ms.settimeout(2)
                ms.connect(mon_path)
                ms.sendall(payload)
                drain_for(wait)
        except OSError:
            drain_for(wait)

    try:
        while time.time() < deadline:
            if sock is None:
                if os.path.exists(ser_path):
                    sock = socket.socket(socket.AF_UNIX)
                    sock.settimeout(0.5)
                    try:
                        sock.connect(ser_path)
                    except OSError:
                        sock.close()
                        sock = None
                        time.sleep(0.25)
                        continue
                else:
                    time.sleep(0.25)
                    continue
            try:
                data = sock.recv(65536)
                if data:
                    transcript += data
                    last_rx = time.time()
            except socket.timeout:
                pass
            except OSError:
                break
            text = transcript.decode("utf-8", "replace")
            now = time.time()
            # Wait for the desktop autostart burst to finish first:
            # concurrent serial bursts can drop bytes in QEMU's
            # chardev and split the shell prompt.
            if "TUSHI-NEXT-M7-OK" not in text:
                continue
            # Desktop-reliability proof: after the crashing client
            # is reaped (WINDOW-DEAD from the desktop itself), F2
            # must still toggle the theme. Re-send until the marker
            # lands: one lost PS/2 packet must not fail the check,
            # and a desktop that never toggles still fails it.
            if "WINDOW-DEAD CrashTest" in text \
                    and "THEME-LIGHT" not in text \
                    and "DESKTOP-RESPAWN" not in text \
                    and "TUSHI-NEXT-PANIC" not in text \
                    and f2_sends < 6 and now >= f2_next:
                f2_next = now + 4.0
                f2_sends += 1
                monitor_cmd(b"sendkey f2\n")
                text = transcript.decode("utf-8", "replace")
                now = time.time()
            # Wayland client: screendump while its window is up
            # for the magenta/cyan pattern assert, THEN inject a
            # real PS/2 'a' via the monitor (re-send bounded, the
            # client marker WAYLAND-INPUT-OK must still appear).
            # Sequencing matters: key-first made the client's
            # INPUT-OK/DONE burst race the screendump blocking
            # QEMU's main loop. The 5 s fallback keeps the key
            # flowing if CLIENT-OK itself was lost (the check
            # then fails honestly on the missing marker).
            if "WAYLAND-READY" in text and wl_ready_at is None:
                wl_ready_at = now
            if "WAYLAND-CLIENT-OK" in text and not wl_shot_done:
                wl_shot_done = True
                shot = os.path.join(BUILD, "wayland.ppm")
                monitor_cmd(f"screendump {shot}\n".encode())
                text = transcript.decode("utf-8", "replace")
                now = time.time()
            if "WAYLAND-READY" in text \
                    and "WAYLAND-INPUT-OK" not in text \
                    and (wl_shot_done
                         or (wl_ready_at is not None
                             and now - wl_ready_at > 5.0)) \
                    and wl_key_sends < 6 and now >= wl_key_next:
                wl_key_next = now + 4.0
                wl_key_sends += 1
                monitor_cmd(b"sendkey a\n")
                text = transcript.decode("utf-8", "replace")
                now = time.time()
            # Real libwayland client: same screendump-then-key
            # sequencing at its maximized size (checker +
            # yellow subsurface pattern assert).
            if "LIBWAYLAND-READY" in text and wl2_ready_at is None:
                wl2_ready_at = now
            if "LIBWAYLAND-READY" in text and not wl2_shot_done:
                wl2_shot_done = True
                shot = os.path.join(BUILD, "wayland-real.ppm")
                monitor_cmd(f"screendump {shot}\n".encode())
                text = transcript.decode("utf-8", "replace")
                now = time.time()
            if "LIBWAYLAND-READY" in text \
                    and "LIBWAYLAND-INPUT-OK" not in text \
                    and (wl2_shot_done
                         or (wl2_ready_at is not None
                             and now - wl2_ready_at > 5.0)) \
                    and wl2_key_sends < 6 and now >= wl2_key_next:
                wl2_key_next = now + 4.0
                wl2_key_sends += 1
                monitor_cmd(b"sendkey a\n")
                text = transcript.decode("utf-8", "replace")
                now = time.time()
            prompts = text.count("tushi>")
            prev_done = sent == 0 or commands[sent - 1][1] in text
            if sent < len(commands) and prev_done \
                    and prompts > prompts_seen:
                prompts_seen = prompts
                sock.sendall(commands[sent][0])
                if commands[sent][0] == b"exit\n":
                    prompts_at_exit = prompts
                sent += 1
                last_send = now
                drain_for(0.3)
            elif sent < len(commands) and prev_done and sent > 0 \
                    and now - last_rx > 6.0 and now - last_send > 6.0:
                # Completion marker seen, serial idle, but no fresh
                # prompt: the prompt bytes were lost. A bare newline
                # makes the shell print a new prompt; if even that
                # produces nothing, send the command directly (the
                # shell is at its prompt, input is line based).
                if now - nudged_at > 6.0:
                    nudged_at = now
                    sock.sendall(b"\n")
                elif now - nudged_at > 3.0:
                    prompts_seen = prompts
                    sock.sendall(commands[sent][0])
                    if commands[sent][0] == b"exit\n":
                        prompts_at_exit = prompts
                    sent += 1
                    last_send = now
            if sent >= len(commands) and "SHELL-RESPAWN" not in text \
                    and "WINDOW-CLOSED Win32App" in text \
                    and prompts_at_exit is not None \
                    and prompts > prompts_at_exit \
                    and exit_resends < 3 and now - last_send > 3.0:
                # Fresh prompt after win-gui + `exit`, no respawn
                # marker: the exit line was probably lost. Bounded
                # re-send (see docstring for the residual risk).
                exit_resends += 1
                prompts_at_exit = prompts
                sock.sendall(b"exit\n")
                last_send = now
            if "SHELL-RESPAWN" in text and respawn_at is None:
                respawn_at = now
            if respawn_at is not None and "THEME-LIGHT" in text:
                # Drain the respawned shell prompt, then stop.
                drain_for(1.0)
                break
            if respawn_at is not None and now - respawn_at > 30.0:
                break  # THEME-LIGHT never came: fail honestly
            if proc.poll() is not None:
                break
    finally:
        if sock is not None:
            sock.close()
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
    # Driver accounting, appended for the log: how many recovery
    # re-sends were needed. Contains no check marker strings.
    return (transcript.decode("utf-8", "replace") +
            f"\nSHELL-DRIVER f2_sends={f2_sends} "
            f"exit_resends={exit_resends} "
            f"wl_key_sends={wl_key_sends}\n")


class GuiSession:
    """One QEMU boot driven through the monitor: PS/2 keyboard and
    mouse injection (relative deltas, calibrated by clamping the
    cursor into the top-left corner in <=100px steps, since larger
    deltas overflow PS/2 packets) + screendumps."""

    def __init__(self, esp_img, disk_img, serial_log,
                 width=1280, height=800):
        code, vars_src = find_ovmf()
        vars_copy = os.path.join(BUILD, "OVMF_VARS.gui.fd")
        shutil.copy(vars_src, vars_copy)
        self.mon_path = os.path.join(BUILD, "monitor-gui.sock")
        if os.path.exists(self.mon_path):
            os.unlink(self.mon_path)
        if os.path.exists(serial_log):
            os.unlink(serial_log)
        self.serial_log = serial_log
        cmd = [
            "qemu-system-x86_64", "-machine", "q35", "-m", "256",
            "-cpu", "qemu64,+rdrand,+rdseed,+smap,+smep",
            "-drive", f"if=pflash,format=raw,readonly=on,file={code}",
            "-drive", f"if=pflash,format=raw,file={vars_copy}",
            "-drive", f"format=raw,file={esp_img}",
            "-drive", f"if=none,format=raw,file={disk_img},id=vd0",
            "-device", "virtio-blk-pci,drive=vd0",
            "-serial", f"file:{serial_log}",
            "-display", "none", "-no-reboot",
            "-monitor", f"unix:{self.mon_path},server,nowait",
        ]
        err_log = open(serial_log + ".qemu-stderr", "wb")
        self.proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL,
                                     stderr=err_log)
        self.mon = None
        for _ in range(50):
            try:
                self.mon = socket.socket(socket.AF_UNIX)
                self.mon.connect(self.mon_path)
                break
            except OSError:
                time.sleep(0.2)
        self.mon.settimeout(0.2)
        self.width, self.height = width, height
        self.pos = [width // 2, height // 2]  # cursor centred

    def cmd(self, c):
        self.mon.sendall((c + "\n").encode())
        time.sleep(0.12)
        try:
            while self.mon.recv(65536):
                pass
        except socket.timeout:
            pass

    def serial(self):
        try:
            with open(self.serial_log, "rb") as f:
                return f.read().decode("utf-8", "replace")
        except FileNotFoundError:
            return ""

    def wait(self, marker, timeout=30):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if marker in self.serial():
                return True
            time.sleep(0.25)
        return False

    def dump(self, name):
        path = os.path.join(BUILD, name + ".ppm")
        if os.path.exists(path):
            os.unlink(path)
        self.cmd(f"screendump {path}")
        time.sleep(0.6)
        if not os.path.exists(path):
            return None
        w, h, px = read_ppm(path)
        try:
            from PIL import Image
            Image.frombytes("RGB", (w, h), px).save(
                os.path.join(BUILD, name + ".png"))
        except ImportError:
            pass
        return w, h, px

    def calibrate(self):
        steps = max(self.width, self.height) // 100 + 4
        for _ in range(steps):
            self.cmd("mouse_move -100 -100")
        time.sleep(0.4)
        self.pos = [0, 0]

    def move_to(self, x, y):
        dx, dy = x - self.pos[0], y - self.pos[1]
        while dx or dy:
            sx = max(-100, min(100, dx))
            sy = max(-100, min(100, dy))
            self.cmd(f"mouse_move {sx} {sy}")
            dx -= sx
            dy -= sy
        self.pos = [x, y]
        time.sleep(0.15)

    def click(self, x, y):
        self.move_to(x, y)
        self.cmd("mouse_button 1")
        time.sleep(0.25)
        self.cmd("mouse_button 0")
        time.sleep(0.4)

    def dock_click(self, i):
        # Dock geometry (apps/desktop.c): 7 apps, icon centres
        # x=W/2-186+i*62, y=H-56 (454+i*62, 744 at 1280x800).
        self.click(self.width // 2 - 186 + i * 62, self.height - 56)

    def key(self, k):
        self.cmd(f"sendkey {k}")
        time.sleep(0.16)

    def type_text(self, text):
        for ch in text:
            if ch == " ":
                self.key("spc")
            elif ch.isupper():
                self.key(f"shift-{ch.lower()}")
            else:
                self.key(ch)

    def close(self):
        try:
            self.cmd("quit")
        except OSError:
            pass
        time.sleep(0.5)
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()


def run_gui_scenario(esp):
    """M7 desktop + M8 native apps, driven by injected input.
    Boot 1: theme toggle, dock launches, terminal echo, text save,
    calculator 7x6=42, task manager, settings theme, drag, close.
    Boot 2 (same disk): light theme persisted, saved text reread."""
    disk = os.path.join(BUILD, "test-disk-gui.img")
    shutil.copy(os.path.join(BUILD, "disk.img"), disk)
    g = GuiSession(esp, disk, os.path.join(BUILD, "serial-gui1.log"))
    try:
        check("gui boot: desktop+welcome+explorer (M7)",
              g.wait("TUSHI-NEXT-M7-OK", FULL_BOOT_TIMEOUT)
              and g.wait("APP-WELCOME-OK", 10)
              and g.wait("APP-EXPLORER-OK", 10)
              and "GFX-OK" in g.serial()
              and "DESKTOP-OK theme=dark" in g.serial()
              and "WM-OK" in g.serial(),
              g.serial().strip()[-300:])
        time.sleep(1.5)
        shot = g.dump("m7-desktop")
        ok = False
        if shot:
            w, h, px = shot
            ti = (17 * w + 30) * 3          # top bar, dark navy
            di = (744 * w + 454) * 3        # dock Welcome icon, teal
            wi = (200 * w + 200) * 3        # Welcome window body
            ok = (w == 1280 and h == 800 and px[ti] < 60
                  and px[di + 1] > 120 and px[wi + 2] > px[wi])
        check("gui screendump: topbar+dock+window pixels", ok)
        # Keyboard theme toggle F2, verified by marker + pixels.
        g.key("f2")
        light = g.wait("THEME-LIGHT", 10)
        time.sleep(0.8)
        shot = g.dump("m7-light")
        bright = False
        if shot:
            w, h, px = shot
            ti = (17 * w + 300) * 3  # empty top bar (x=30 is logo)
            bright = px[ti] > 180  # light top bar
        check("gui F2 theme light (marker+pixel)", light and bright)
        g.key("f2")
        check("gui F2 theme dark + INPUT-OK",
              g.wait("THEME-DARK", 10) and "INPUT-OK" in g.serial())
        g.calibrate()
        # Terminal via dock click + typed command.
        g.dock_click(2)
        term = g.wait("APP-TERMINAL-OK", 15)
        g.type_text("echo ciao42")
        g.key("ret")
        check("m8 terminal dock launch + echo",
              term and g.wait("TERM-ECHO ciao42", 10),
              g.serial().strip()[-200:])
        # Text: type + Ctrl+S save to TushiFS.
        g.dock_click(3)
        text_ok = g.wait("APP-TEXT-OK", 15) and g.wait("TEXT-LOADED", 5)
        g.type_text("X")
        g.key("ctrl-s")
        saved = g.wait("TEXT-SAVED", 10)
        m = re.search(r"TEXT-SAVED \S+ bytes=(\d+)", g.serial())
        check("m8 text edit + save", text_ok and saved and m
              and int(m.group(1)) >= 75, g.serial().strip()[-200:])
        # Calculator 7x6=42 by keyboard.
        g.dock_click(4)
        calc = g.wait("APP-CALCULATOR-OK", 15)
        g.type_text("7x6")
        g.key("ret")
        check("m8 calculator 7x6=42",
              calc and g.wait("CALC-RESULT=42", 10))
        # Task manager lists real processes.
        g.dock_click(5)
        tm = g.wait("APP-TASKMGR-OK", 15)
        check("m8 task manager real process list",
              tm and "TASKMGR-LIST" in g.serial()
              and "desktop" in g.serial()
              and "calculator" in g.serial())
        # Settings theme buttons.
        g.dock_click(6)
        sett = g.wait("APP-SETTINGS-OK", 15)
        check("m8 all native apps seen",
              sett and g.wait("TUSHI-NEXT-M8-OK", 15))
        g.click(660 + 190 + 75, 200 + 36 + 108 + 22)   # Chiaro
        s_light = g.wait("SETTINGS-THEME light", 10)
        g.click(660 + 28 + 75, 200 + 36 + 108 + 22)    # Scuro
        check("m8 settings theme light/dark",
              s_light and g.wait("SETTINGS-THEME dark", 10))
        # Curated M8 screenshot: close Settings, minimise Task
        # Manager, focus Explorer then Calculator, park cursor.
        g.click(660 + 20, 200 + 18)        # Settings close button
        g.wait("WINDOW-CLOSED Settings", 10)
        g.click(330 + 44, 210 + 18)        # Task Manager minimise
        g.dock_click(1)                    # Explorer focus
        g.dock_click(4)                    # Calculator focus
        g.move_to(640, 650)
        time.sleep(0.8)
        shot = g.dump("m8-desktop")
        check("m8 screendump saved", shot is not None
              and shot[0] == 1280 and shot[1] == 800)
        # Drag Calculator titlebar, then close it.
        g.move_to(1050, 168)
        g.cmd("mouse_button 1")
        time.sleep(0.3)
        for _ in range(5):
            g.cmd("mouse_move -20 8")
            time.sleep(0.12)
        g.pos = [950, 208]
        g.cmd("mouse_button 0")
        time.sleep(0.5)
        check("gui window drag", g.wait("WM-DRAG-OK Calculator", 10))
        g.click(820, 208)                  # close button after drag
        check("gui window close",
              g.wait("WINDOW-CLOSED Calculator", 10))
        # Persist light theme for boot 2.
        g.key("f2")
        g.wait("THEME-LIGHT", 10)
        time.sleep(0.5)
    finally:
        g.close()
    # Boot 2: same disk — theme + text persistence.
    g = GuiSession(esp, disk, os.path.join(BUILD, "serial-gui2.log"))
    try:
        check("gui reboot: light theme persisted",
              g.wait("DESKTOP-OK theme=light", FULL_BOOT_TIMEOUT),
              g.serial().strip()[-200:])
        g.calibrate()
        g.dock_click(3)
        loaded = g.wait("TEXT-LOADED", 20)
        m = re.search(r"TEXT-LOADED \S+ bytes=(\d+)", g.serial())
        check("m8 text persistence across reboot",
              loaded and m and int(m.group(1)) >= 75,
              g.serial().strip()[-200:])
        g.key("f2")  # restore dark in the test image
        g.wait("THEME-DARK", 10)
    finally:
        g.close()


def run_hw_scenarios(esp):
    """M11 fase 4/6: SMP -smp 4, PIC+PIT fallback, GOP resolutions
    with scaled dock input + screendump assertions."""
    # SMP: 4 CPUs online, AP counters/IPI/jobs proven in-kernel.
    disk = os.path.join(BUILD, "test-disk-smp.img")
    shutil.copy(os.path.join(BUILD, "disk.img"), disk)
    serial = run_qemu(esp, os.path.join(BUILD, "serial-smp4.log"),
                      wait_marker="TUSHI-NEXT-M7-OK",
                      timeout=FULL_BOOT_TIMEOUT,
                      disk_img=disk, extra_args=["-smp", "4"])
    m = re.search(r"SMP-OK cpus=4 ap_timer_ticks=(\d+) ipi=ok jobs=(\d+)",
                  serial)
    check("m11 smp4: SMP-OK cpus=4 counters+ipi+jobs",
          bool(m) and int(m.group(1)) > 0 and int(m.group(2)) >= 3
          and "APIC-OK" in serial and "HWREPORT" in serial
          and "cpus=4/4" in serial
          and "TUSHI-NEXT-M7-OK" in serial
          and "TUSHI-NEXT-PANIC" not in serial,
          serial.strip()[-400:])

    # Fallback: \NOAPIC forces PIC+PIT, desktop still comes up.
    img = esp_variant(esp, "noapic", {"NOAPIC": "1\n"})
    disk = os.path.join(BUILD, "test-disk-noapic.img")
    shutil.copy(os.path.join(BUILD, "disk.img"), disk)
    serial = run_qemu(img, os.path.join(BUILD, "serial-noapic.log"),
                      wait_marker="TUSHI-NEXT-M7-OK",
                      timeout=FULL_BOOT_TIMEOUT, disk_img=disk)
    check("m11 fallback: NOAPIC -> PIC+PIT, desktop ok",
          "APIC-FALLBACK reason=forced-noapic pic-pit" in serial
          and "SMP-SKIP reason=apic-inactive" in serial
          and "irq=pic-pit" in serial
          and "TUSHI-NEXT-M7-OK" in serial
          and "TUSHI-NEXT-PANIC" not in serial,
          serial.strip()[-400:])

    # Multi-resolution GOP via \video.cfg.
    for w, h in [(1024, 768), (1920, 1080)]:
        img = esp_variant(esp, f"video{w}",
                          {"video.cfg": f"{w}x{h}\n"})
        disk = os.path.join(BUILD, f"test-disk-video{w}.img")
        shutil.copy(os.path.join(BUILD, "disk.img"), disk)
        g = GuiSession(img, disk,
                       os.path.join(BUILD, f"serial-video{w}.log"),
                       width=w, height=h)
        try:
            ok = g.wait("TUSHI-NEXT-M7-OK", FULL_BOOT_TIMEOUT)
            serial = g.serial()
            m = re.search(rf"GFX-OK {w}x{h} frame_ticks_x10=(\d+)",
                          serial)
            check(f"m11 gop {w}x{h}: mode+desktop+frame cost",
                  ok and f"GOP-MODE {w}x{h}" in serial
                  and f"FB={w}x{h}" in serial and bool(m)
                  and "DESKTOP-FAIL" not in serial
                  and "TUSHI-NEXT-PANIC" not in serial,
                  serial.strip()[-300:])
            if m:
                print(f"INFO compositor {w}x{h} frame_ticks_x10="
                      f"{m.group(1)} (tenths of 10ms tick/frame)")
            time.sleep(1.0)
            shot = g.dump(f"desktop-{w}x{h}")
            pix_ok = False
            if shot:
                sw, sh, px = shot
                ti = (17 * sw + 300) * 3       # top bar
                di = ((h - 56) * sw + (w // 2 - 186)) * 3  # dock icon
                pix_ok = (sw == w and sh == h and px[ti] < 80
                          and px[di + 1] > 100)
            check(f"m11 gop {w}x{h}: screendump dims+pixels", pix_ok,
                  f"shot={shot[:2] if shot else None}")
            # Scaled dock input: launch Terminal from the dock.
            g.calibrate()
            g.dock_click(2)
            check(f"m11 gop {w}x{h}: scaled dock click launches app",
                  g.wait("APP-TERMINAL-OK", 20),
                  g.serial().strip()[-300:])
        finally:
            g.close()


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
    check("m11 apic: LAPIC+IOAPIC tick, single-cpu SMP skip",
          "APIC-OK lapic_id=" in serial
          and "SMP-SKIP reason=single-cpu cpus=1" in serial
          and "APIC-FALLBACK" not in serial,
          serial.strip()[-300:])
    check("m11 hwreport marker",
          "HWREPORT cpu=" in serial and "HWREPORT-OK" in serial
          and "irq=apic" in serial, serial.strip()[-300:])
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
    check("no disk: M5/M6 skipped cleanly",
          "M5-SKIP-NODISK" in serial and "M6-SKIP-NOFILES" in serial
          and "TUSHI-NEXT-M5-OK" not in serial
          and "TUSHI-NEXT-M6-OK" not in serial)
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
        fault_elf = os.path.join(BUILD, f"kernel-fault-{name}.elf")
        fault_sig = os.path.join(BUILD, f"kernel-fault-{name}.sig")
        # Bootloader refuses unsigned kernels (M11): sign the fault
        # kernel with the published test key so it can run and fault.
        subprocess.run([sys.executable,
                        os.path.join(ROOT, "tools", "update_pkg.py"),
                        "sign-file", "--signing-key-file",
                        os.path.join(BUILD, "update-test-seed.hex"),
                        "--in", fault_elf, "--out", fault_sig, "--force"],
                       check=True, capture_output=True)
        subprocess.run([os.path.join(ROOT, "scripts", "make-esp.sh"), img,
                        efi, fault_elf, fault_sig],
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

    # M4-M6: populated TushiFS disk (mkimage), persistence across
    # two boots, M5 userspace + M6 Linux/Windows apps, corrupt.
    disk = os.path.join(BUILD, "test-disk.img")
    shutil.copy(os.path.join(BUILD, "disk.img"), disk)
    # Review: wait for BOOT-OK (end of M5/M6 self-tests), not
    # M4-OK: the checks below assert M6 markers that only appear
    # seconds after M4, so the old marker raced the 1s grace.
    # Timeout FULL_BOOT_TIMEOUT (was 180, before 60): M6
    # grew CPython/tools/glibc2/timestamps and PR #19 CI
    # truncated this session mid-M6 4 runs in a row.
    serial = run_qemu(esp, os.path.join(BUILD, "serial-disk1.log"),
                      wait_marker="TUSHI-NEXT-BOOT-OK",
                      timeout=FULL_BOOT_TIMEOUT, disk_img=disk)
    check("disk boot1: pci+virtio+persist wrote",
          all(m in serial for m in ["PCI-OK", "VIRTIO-BLK-OK",
              "PERSIST-WROTE", "TUSHIFS-OK", "VFS-OK",
              "FILE-RING3-OK", "TUSHI-NEXT-M4-OK",
              "TUSHI-NEXT-BOOT-OK"])
          and "TUSHI-NEXT-PANIC" not in serial,
          fail_excerpt(serial))
    check("disk boot1: M5 userspace markers",
          all(m in serial for m in ["HELLO-OK", "MMAP-OK",
              "EXEC-FS-OK", "SHELL-OK", "PERM-DENIED-OK",
              "SECURITY-USER-OK", "KERNEL-SIG-OK slot=a",
              "SELFTEST-GATE-OK",
              "EXEC-REJECT-OK", "PE-REJECT-OK",
              "TUSHI-NEXT-M5-OK"])
          and "M5-SELFTEST-FAIL" not in serial
          and "WIN-BAD-RAN" not in serial,
          fail_excerpt(serial))
    check("disk boot1: M6 linux+windows app markers",
          all(m in serial for m in ["LINUX-HELLO", "LINUX-AUXV-OK",
              "LINUX-FILE-OK", "LINUX-BRK-OK", "LINUX-MMAP-OK",
              "LINUX-ENOSYS-OK", "LINUX-APP-OK", "WIN-HELLO",
              "WIN-TICK-OK", "WIN-HEAP-OK", "WIN-FILE-OK",
              "WIN-VALLOC-OK", "WINDOWS-APP-OK", "PE-RELOC-OK",
              "COMPAT-REAP-OK", "TUSHI-NEXT-M6-OK"])
          and serial.count("WINDOWS-APP-OK") == 2
          and serial.count("LINUX-APP-OK") == 1
          and "M6-SELFTEST-FAIL" not in serial
          and "LINUX-FAIL" not in serial
          and "WIN-FAIL" not in serial,
          fail_excerpt(serial))
    check("m12 linux foundation: execve/fs/mem/signal/thread markers",
          all(m in serial for m in ["M12-EXEC-ROLLBACK-OK",
              "M12-EXEC-TARGET-OK", "M12-EXEC-OK",
              "M12-EXEC-THREAD-OK", "M12-EXEC-DEEXEC-OK",
              "M12-DEEXEC-HOSTILE-OK",
              "M12-EXEC-ROLLBACK-INTACT-OK", "M12-NNP-OK",
              "M12-FS-OK", "M12-CWD-OK", "M12-PRCTL-OK",
              "M12-HOSTILE-FD-OK", "M12-MEM-OK", "M12-CONC-OK",
              "M12-SIGNAL-OK", "M12-THREAD-OK", "M12-APP-OK",
              "COMPAT-LINUX-M12-OK",
              "COMPAT-LINUX-CAPS-EXEC-OK"])
          and "M12-FAIL" not in serial,
          fail_excerpt(serial))
    check("m13 musl static: named apps markers",
          all(m in serial for m in ["MUSL-HELLO-OK",
              "MUSL-FILEIO-OK", "MUSL-STRESS-OK",
              "MUSL-TIME-SIGNAL-OK", "MUSL-PROC-OK",
              "MUSL-PTHREAD-OK", "MUSL-SYSCALL-OK",
              "MUSL-EPOLL-OK", "MUSL-UNIX-OK", "MUSL-INET-OK",
              "COMPAT-MUSL-STATIC-OK"])
          and "MUSL-FAIL" not in serial,
          fail_excerpt(serial))
    check("hardening: random source + smap/smep + aslr app",
          all(m in serial for m in ["RANDOM source=",
              "HARDENING smap=on smep=on",
              "MUSL-HARDENING-OK", "HARDENING-ADDR stack=",
              "HARDENING-ADDR-CHILD stack="])
          and "MUSL-FAIL" not in serial,
          fail_excerpt(serial))
    check("m13 musl dynamic: ld-musl/lib/dlopen/tls markers",
          all(m in serial for m in ["MUSL-DYN-HELLO-OK",
              "MUSL-LIB-CTOR-OK", "MUSL-EXE-CTOR-OK",
              "MUSL-DYN-LIB-OK", "MUSL-LIB-DTOR-OK",
              "MUSL-DLOPEN-OK", "MUSL-DYN-TLS-OK", "MUSL-STATIC-PIE-OK",
              "COMPAT-MUSL-DYNAMIC-OK"])
          and "MUSL-FAIL" not in serial
          and "Error relocating" not in serial
          and "Error loading" not in serial,
          fail_excerpt(serial))
    check("m13 interp negatives: foreign/malformed/nonexec/relative",
          "COMPAT-MUSL-INTERP-NEG-OK" in serial
          and "M6-SELFTEST-FAIL" not in serial,
          fail_excerpt(serial))
    check("apps lua+sqlite: musl static third-party markers",
          all(m in serial for m in ["Lua 5.4", "LUA-APP-OK",
              "3.50.4", "SQLITE-INTEGRITY-OK",
              "SQLITE-LOCK-OK", "SQLITE-APP-OK",
              "COMPAT-APPS-OK"])
          and "LUA-FAIL" not in serial
          and "SQLITE-FAIL" not in serial,
          fail_excerpt(serial))

    # BusyBox 1.37.0 real upstream (static musl): argv0 dispatch
    # plus /etc/busybox-test.sh asserting output/exit per applet
    # on real files; exit 48 gated in the M6 self-test.
    check("busybox: argv0 dispatch + applet script markers",
          all(m in serial for m in ["BUSYBOX-ARGV0-OK",
              "BUSYBOX-SH-OK", "BUSYBOX-SH-PIPE-OK",
              "BUSYBOX-ECHO-OK", "BUSYBOX-PRINTF-OK",
              "BUSYBOX-MKDIR-OK", "BUSYBOX-PWD-OK",
              "BUSYBOX-CAT-OK", "BUSYBOX-HEAD-OK",
              "BUSYBOX-TAIL-OK", "BUSYBOX-WC-OK",
              "BUSYBOX-GREP-OK", "BUSYBOX-GREP-NOMATCH-OK",
              "BUSYBOX-SED-OK", "BUSYBOX-CP-OK",
              "BUSYBOX-MV-OK", "BUSYBOX-LS-OK",
              "BUSYBOX-LS-L-OK", "BUSYBOX-TEST-OK",
              "BUSYBOX-TRUE-FALSE-OK", "BUSYBOX-ENV-OK",
              "BUSYBOX-ID-OK", "BUSYBOX-ID-FULL-OK",
              "BUSYBOX-UNAME-OK", "BUSYBOX-UNAME-M-OK",
              "BUSYBOX-UNAME-R-OK", "BUSYBOX-DATE-OK",
              "BUSYBOX-DATE-S-OK", "BUSYBOX-TOUCH-OK",
              "BUSYBOX-TOUCH-T-OK", "BUSYBOX-TOUCH-NOW-OK",
              "BUSYBOX-TOUCH-R-OK", "BUSYBOX-RM-OK",
              "BUSYBOX-RM-RF-OK", "BUSYBOX-ALL-OK",
              "COMPAT-BUSYBOX-OK"])
          and "BUSYBOX-FAIL" not in serial
          and "M6-SELFTEST-FAIL" not in serial,
          fail_excerpt(serial))
    # SWARM2 track D + SWARM3 F: GNU make/tar/gzip + curl
    # (mbedTLS) static musl; /etc/tools-test.sh asserts per
    # tool on real files + loopback HTTP, exit 54 gated in M6.
    check("tools: gnu make/tar/gzip + curl http markers",
          all(m in serial for m in ["TOOLS-MAKE-VERSION-OK",
              "TOOLS-TAR-VERSION-OK", "TOOLS-GZIP-VERSION-OK",
              "TOOLS-CURL-VERSION-OK", "TOOLS-MAKE-BUILD-OK",
              "TOOLS-MAKE-UPTODATE-OK", "TOOLS-MAKE-MTIME-OK",
              "TOOLS-MAKE-REBUILD-OK", "TOOLS-MAKE-UPTODATE2-OK",
              "TOOLS-MAKE-PARALLEL-OK", "TOOLS-MAKE-FAILPROP-OK",
              "TOOLS-TAR-CREATE-OK", "TOOLS-GZIP-OK",
              "TOOLS-GZIP-CORRUPT-OK", "TOOLS-TAR-MTIME-OK", "TOOLS-TAR-EXTRACT-OK",
              "TOOLS-TAR-GZIP-OK", "TOOLS-CURL-HTTP-OK",
              "TOOLS-CURL-CA-BUNDLE-OK", "TOOLS-ALL-OK",
              "COMPAT-TOOLS-OK"])
          and "TOOLS-FAIL" not in serial
          and "M6-SELFTEST-FAIL" not in serial,
          fail_excerpt(serial))
    # SWARM3 track B: real git 2.47.1 + zlib 1.3.1 static musl
    # (NO_CURL/NO_EXPAT/NO_OPENSSL); /etc/git-test.sh asserts
    # init/config/add/commit/log/status/diff/branch/checkout/
    # merge/fsck on TushiFS + https refused, exit 55 in M6.
    check("git: real git init/commit/log/branch/merge markers",
          all(m in serial for m in ["GIT-VERSION-OK",
              "GIT-INIT-OK", "GIT-CONFIG-OK", "GIT-ADD-OK",
              "GIT-COMMIT-OK", "GIT-LOG-OK",
              "GIT-STATUS-CLEAN-OK", "GIT-DIFF-OK",
              "GIT-BRANCH-OK", "GIT-CHECKOUT-MERGE-OK",
              "GIT-FSCK-OK", "GIT-NO-HTTPS-OK", "GIT-ALL-OK",
              "COMPAT-GIT-OK"])
          and "GIT-FAIL" not in serial
          and "M6-SELFTEST-FAIL" not in serial,
          fail_excerpt(serial))
    # SWARM3 track C: cairo/pixman/fontconfig/freetype stack
    # static musl; /bin/cairo-test asserts fontconfig match,
    # exact pixels, PNG roundtrip + deterministic hash on
    # TushiFS, exit 55 gated in M6. GTK NOT TESTED.
    check("cairo stack: fontconfig/pixel/png markers",
          all(m in serial for m in ["cairo 1.16.0 pixman 0.42.2",
              "CAIRO-FONTCONFIG-OK", "CAIRO-PIXEL-OK",
              "CAIRO-PNG-OK", "CAIRO-APP-OK",
              "COMPAT-CAIRO-OK"])
          and "CAIRO-FAIL" not in serial
          and "M6-SELFTEST-FAIL" not in serial,
          fail_excerpt(serial))
    check("m14 userspace: FHS/dev/proc/symlink/sticky markers",
          all(m in serial for m in ["MUSL-USERSPACE-TTY",
              "MUSL-USERSPACE-CHILD-OK", "MUSL-USERSPACE-OK",
              "COMPAT-MUSL-USERSPACE-OK"])
          and "MUSL-FAIL" not in serial,
          fail_excerpt(serial))
    check("timestamps: musl utimensat/statx + busybox touch + "
          "gnu make mtime rebuild markers",
          all(m in serial for m in ["MUSL-TIMESTAMPS-OK",
              "COMPAT-MUSL-TIMESTAMPS-OK", "BUSYBOX-TOUCH-OK",
              "TOOLS-MAKE-MTIME-OK", "TOOLS-TAR-MTIME-OK"])
          and "MUSL-FAIL" not in serial
          and "M6-SELFTEST-FAIL" not in serial,
          fail_excerpt(serial))
    check("m16 processi: job control/groups/tty/shm musl markers",
          all(m in serial for m in ["MUSL-JOBCTL-OK",
              "COMPAT-MUSL-JOBCTL-OK"])
          and "MUSL-FAIL" not in serial,
          fail_excerpt(serial))
    # SWARM2 track C (HOTSPOT boot_test.py): real CPython
    # 3.12.12 musl static + stdlib-subset zip; script asserts
    # core/json/re/os-io/math/hashlib/subprocess, exit 54
    # gated in the M6 self-test.
    check("python: cpython musl static selftest markers",
          all(m in serial for m in ["PYTHON-VERSION 3.12.12",
              "PYTHON-CORE-OK", "PYTHON-JSON-RE-OK",
              "PYTHON-OS-IO-OK", "PYTHON-STDLIB-OK",
              "PYTHON-SUBPROCESS-OK", "PYTHON-APP-OK",
              "COMPAT-PYTHON-OK"])
          and "PYTHON-FAIL" not in serial
          and "Traceback" not in serial
          and "M6-SELFTEST-FAIL" not in serial,
          fail_excerpt(serial))
    # SWARM track C (HOTSPOT boot_test.py): real glibc dynamic
    # apps via host ld-linux/libc.so.6 + unmodified system
    # sed/grep stretch, named apps only.
    check("glibc dynamic: ld-linux hello/fileio/pthread markers",
          all(m in serial for m in ["GLIBC-UNAME TushiOS 0.14.0 x86_64",
              "GLIBC-HELLO-OK",
              "GLIBC-FILEIO-OK", "GLIBC-PTHREAD-OK",
              "COMPAT-GLIBC-OK"])
          and "GLIBC-FAIL" not in serial
          and "error while loading shared libraries" not in serial,
          fail_excerpt(serial))
    check("glibc system stretch: unmodified sed/grep markers",
          all(m in serial for m in ["Benvenuto su GLIBC-SED-OK",
              "Benvenuto su Tushi OS NEXT",
              "COMPAT-GLIBC-SYS-OK"])
          and "M6-SELFTEST-FAIL" not in serial,
          fail_excerpt(serial))
    # SWARM2 track E (glibc2): dlopen/NSS, statfs/sendfile/
    # sigaltstack/C.UTF-8, advanced pthread (exit 54-56).
    check("glibc2 apps: dlopen/NSS syscall pthread2 markers",
          all(m in serial for m in [
              "GLIBC-DLOPEN-OK pw=tushi uid=1000 home=/home",
              "GLIBC-STATFS type=54555348 bsize=4096",
              "namelen=48",
              "GLIBC-LOCALE C.UTF-8 codeset=UTF-8",
              "GLIBC-SYSCALL-OK",
              "GLIBC-PTHREAD2-OK barrier=50 spin=40000 once=1 "
              "dtor=4 sem=100"])
          and "GLIBC-FAIL" not in serial
          and "error while loading shared libraries" not in serial,
          fail_excerpt(serial))
    # Unmodified Ubuntu ls/cat/head/wc/mkdir/cp/mawk/rm:
    # ls -1 /etc lists passwd+nsswitch.conf, head prints the
    # root passwd line, wc counts motd bytes, mawk prints
    # passwd user names, mkdir/cp/cat/rm mutate /home.
    check("glibc2 system: unmodified coreutils/mawk markers",
          all(m in serial for m in ["nsswitch.conf", "passwd",
              "root:x:0:0:root:/root:/bin/sh",
              "27 /etc/motd",
              "COMPAT-GLIBC2-SYS-OK"])
          and "M6-SELFTEST-FAIL" not in serial,
          fail_excerpt(serial))
    check("m11 fase5 compat: posix/dynamic/win32 markers",
          all(m in serial for m in ["LINUX-SIGNAL-OK",
              "LINUX-PIPE-OK", "LINUX-SIGPIPE-OK", "LINUX-FORK-OK",
              "LINUX-SIGSEGV-OK", "LINUX-EINTR-OK",
              "LINUX-CLONE-FUTEX-OK", "LINUX-DIRENT-MPROTECT-OK",
              "LINUX-POSIX-APP-OK", "COMPAT-LINUX-POSIX-OK",
              "LD-TUSHI-OK", "LINUX-DYNAMIC-OK",
              "COMPAT-LINUX-DYNAMIC-OK", "WIN-MODULE-OK",
              "TESTDLL-ATTACH", "WIN-LOADLIBRARY-OK",
              "WIN-THREAD-OK", "TESTDLL-DETACH", "WIN-POSIX-APP-OK",
              "COMPAT-WIN-POSIX-OK"])
          and "POSIX-FAIL" not in serial
          and "WINPOSIX-FAIL" not in serial
          and "LD-FAIL" not in serial,
          fail_excerpt(serial))
    ppm4 = os.path.join(BUILD, "m6-boot.ppm")
    if os.path.exists(ppm4):
        os.unlink(ppm4)
    serial = run_qemu(esp, os.path.join(BUILD, "serial-disk2.log"),
                      screendump=ppm4, wait_marker="TUSHI-NEXT-M7-OK",
                      timeout=FULL_BOOT_TIMEOUT, disk_img=disk)
    check("disk boot2: persistence verified",
          "PERSIST-OK" in serial and "PERSIST-WROTE" not in serial
          and "TUSHI-NEXT-M4-OK" in serial
          and "TUSHI-NEXT-PANIC" not in serial,
          fail_excerpt(serial))
    # Boot2 reruns the whole gated chain on the same disk;
    # assert M6 completes there too. Without this, an M6
    # abort on boot2 (PR #19 round 2: tools tar-mtime) was
    # invisible -- BOOT-OK/M7/desktop still launch and the
    # only boot2 checks were persist/sqlite/screendump.
    check("disk boot2: sqlite db persisted across reboot, M6 complete",
          "SQLITE-PERSIST-OK" in serial
          and "SQLITE-APP-OK" in serial
          and "SQLITE-FAIL" not in serial
          and "TUSHI-NEXT-M6-OK" in serial
          and "M6-SELFTEST-FAIL" not in serial,
          fail_excerpt(serial))
    if os.path.exists(ppm4):
        w, h, px = read_ppm(ppm4)
        ci = ((h // 2) * w + w // 2) * 3
        # Main disk autostarts the M7 desktop: centre is a window,
        # top bar is dark navy, dock icon is teal.
        ti = ((17) * w + 30) * 3
        di = ((744) * w + 454) * 3
        check("m7 desktop screendump (topbar+dock+window)",
              w == 1280 and h == 800 and px[ti] < 60 and px[ti + 2] > 30
              and px[di + 1] > 120,
              f"{w}x{h} top=({px[ti]},{px[ti+1]},{px[ti+2]}) "
              f"dock=({px[di]},{px[di+1]},{px[di+2]}) "
              f"centre=({px[ci]},{px[ci+1]},{px[ci+2]})")
        try:
            from PIL import Image
            Image.frombytes("RGB", (w, h), px).save(
                os.path.join(BUILD, "m6-boot.png"))
            print("saved build/m6-boot.png")
        except ImportError:
            skipped += 1
            print("SKIP m6 png export (PIL not installed); PPM kept")
    else:
        check("m7 screendump exists", False, ppm4)

    corrupt = os.path.join(BUILD, "corrupt-disk.img")
    with open(corrupt, "wb") as f:
        f.write(b"TUSHIFS1" + b"\xde\xad\xbe\xef" * 1024)
        f.truncate(16 * 1024 * 1024)
    serial = run_qemu(esp, os.path.join(BUILD, "serial-corrupt.log"),
                      wait_marker="TUSHI-NEXT-BOOT-OK", timeout=60,
                      disk_img=corrupt)
    check("corrupt fs: mount refused, kernel alive",
          "TUSHIFS-CORRUPT-REJECTED" in serial
          and "TUSHI-NEXT-BOOT-OK" in serial
          and "TUSHI-NEXT-M4-OK" not in serial
          and "TUSHI-NEXT-M5-OK" not in serial
          and "TUSHI-NEXT-M6-OK" not in serial
          and "TUSHI-NEXT-PANIC" not in serial,
          serial.strip()[-300:])

    # M5-only disk (no compat apps): M5 screen + M6 skip.
    disk5 = os.path.join(BUILD, "test-disk-m5.img")
    shutil.copy(os.path.join(BUILD, "disk-m5.img"), disk5)
    ppm5 = os.path.join(BUILD, "m5-boot.ppm")
    if os.path.exists(ppm5):
        os.unlink(ppm5)
    serial = run_qemu(esp, os.path.join(BUILD, "serial-disk-m5.log"),
                      screendump=ppm5, wait_marker="TUSHI-NEXT-M5-OK",
                      timeout=60, disk_img=disk5)
    check("m5 disk: M5 ok, M6 skipped, shell prompt",
          "TUSHI-NEXT-M5-OK" in serial
          and "M6-SKIP-NOFILES" in serial
          and "TUSHI-NEXT-M6-OK" not in serial
          and "SHELL-OK" in serial
          and "tushi> " in serial
          and "TUSHI-NEXT-PANIC" not in serial,
          serial.strip()[-300:])
    if os.path.exists(ppm5):
        w, h, px = read_ppm(ppm5)
        ci = ((h // 2) * w + w // 2) * 3
        check("m5 screendump panel", w >= 640
              and abs(px[ci] - 0x10) < 24 and abs(px[ci + 2] - 0x3f) < 32,
              f"{w}x{h} rgb=({px[ci]},{px[ci+1]},{px[ci+2]})")
        try:
            from PIL import Image
            Image.frombytes("RGB", (w, h), px).save(
                os.path.join(BUILD, "m5-boot.png"))
            print("saved build/m5-boot.png")
        except ImportError:
            skipped += 1
            print("SKIP m5 png export (PIL not installed); PPM kept")
    else:
        check("m5 screendump exists", False, ppm5)

    # Interactive shell over the serial socket (real UART input).
    serial = run_qemu_shell(esp, disk)
    check("interactive shell: help/ls/cat/echo/run/exit+respawn",
          all(m in serial for m in ["comandi:", "linux-hello",
              "Benvenuto su Tushi OS NEXT", "ciao-shell",
              "HELLO-OK", "[exit 42]", "SHELL-RESPAWN"])
          and serial.count("tushi> ") >= 2
          and "TUSHI-NEXT-PANIC" not in serial,
          serial.strip()[-400:])
    check("m11 hwinfo shell: cpu/pci/driver report",
          "CPU " in serial and "core presenti=" in serial
          and "PCI dispositivi=" in serial and "driver=" in serial
          and "HWREPORT-OK" in serial,
          serial.strip()[-400:])
    check("m11 win32 gui app: user32 window in compositor",
          "WIN-GUI-CREATE" in serial
          and "WIN-GUI-PAINT" in serial
          and "WIN-GUI-DESTROY" in serial
          and "WIN-GUI-APP-OK" in serial
          and "WINDOW-OPEN Win32App" in serial
          and "WINDOW-CLOSED Win32App" in serial,
          serial.strip()[-400:])
    check("wayland subset: musl client window+configure+input",
          "WAYLAND-CLIENT-CONNECT" in serial
          and "WAYLAND-CONFIGURE" in serial
          and "WAYLAND-WINDOW-OPEN WaylandTest" in serial
          and "WAYLAND-CLIENT-OK" in serial
          and "WAYLAND-INPUT-OK key=30" in serial
          and "WAYLAND-CLIENT-DONE" in serial
          and "WINDOW-CLOSED WaylandTest" in serial
          and "WAYLAND-PROTO-ERROR" not in serial
          and "MUSL-FAIL musl-wayland" not in serial,
          serial.strip()[-400:])
    wl_ppm = os.path.join(BUILD, "wayland.ppm")
    if os.path.exists(wl_ppm):
        w, h, px = read_ppm(wl_ppm)
        magenta = sum(1 for i in range(0, len(px) - 2, 3)
                      if px[i] > 200 and px[i + 1] < 60
                      and px[i + 2] > 200)
        cyan = sum(1 for i in range(0, len(px) - 2, 3)
                   if px[i] < 60 and px[i + 1] > 200
                   and px[i + 2] > 200)
        check("wayland screendump: magenta/cyan checker pattern",
              magenta > 500 and cyan > 500,
              f"{w}x{h} magenta={magenta} cyan={cyan}")
    else:
        check("wayland screendump exists", False, wl_ppm)
    check("wayland2 libwayland client: output/keymap/clipboard/"
          "subsurface/resize/input",
          "LIBWAYLAND-GLOBALS n=7" in serial
          and "LIBWAYLAND-CLIENT-OK" in serial
          and "keymap=ok" in serial
          and "LIBWAYLAND-CLIPBOARD-OK tushi-clip-42" in serial
          and "LIBWAYLAND-RESIZE-OK" in serial
          and "LIBWAYLAND-INPUT-OK key=30" in serial
          and "LIBWAYLAND-RESTORE-OK" in serial
          and "LIBWAYLAND-DONE" in serial
          and "WINDOW-CLOSED LibWaylandTest" in serial
          and "MUSL-FAIL musl-wayland-real" not in serial,
          serial.strip()[-400:])
    wl2_ppm = os.path.join(BUILD, "wayland-real.ppm")
    if os.path.exists(wl2_ppm):
        w, h, px = read_ppm(wl2_ppm)
        magenta = sum(1 for i in range(0, len(px) - 2, 3)
                      if px[i] > 200 and px[i + 1] < 60
                      and px[i + 2] > 200)
        cyan = sum(1 for i in range(0, len(px) - 2, 3)
                   if px[i] < 60 and px[i + 1] > 200
                   and px[i + 2] > 200)
        yellow = sum(1 for i in range(0, len(px) - 2, 3)
                     if px[i] > 200 and px[i + 1] > 200
                     and px[i + 2] < 60)
        check("wayland2 screendump: checker + yellow subsurface",
              magenta > 500 and cyan > 500 and yellow > 1000,
              f"{w}x{h} magenta={magenta} cyan={cyan} "
              f"yellow={yellow}")
    else:
        check("wayland2 screendump exists", False, wl2_ppm)
    check("m11 desktop survives crashing client",
          "APP-CRASHCLIENT-OK" in serial
          and "WINDOW-DEAD CrashTest" in serial
          and "CRASHCLIENT-SURVIVED" not in serial
          and "DESKTOP-RESPAWN" not in serial
          and "THEME-LIGHT" in serial,
          serial.strip()[-400:])

    # M9+M10: hardware/networking devices, GPT, installer, update.
    from boot_m9m10 import run_m9_m10
    run_m9_m10(check, BUILD, find_ovmf, read_ppm, esp, disk)

    # M7+M8: desktop interaction via injected PS/2 input.
    run_gui_scenario(esp)

    # M11 fase 4/6: SMP, fallback, multi-resolution.
    run_hw_scenarios(esp)

    # M11 Secure Boot: signed bootloader boots under OVMF Secure
    # Boot (snakeoil TEST key), unsigned is refused. SKIP declared
    # only when the environment lacks secboot OVMF/sbsigntool.
    sb = subprocess.run(
        [os.path.join(ROOT, "scripts", "secure-boot-test.sh"), BUILD],
        capture_output=True, text=True, timeout=180)
    if sb.returncode == 2:
        skipped += 1
        print(f"SKIP secure boot: {sb.stdout.strip()}")
    else:
        check("m11: secure boot signed boots, unsigned refused",
              sb.returncode == 0 and "SECURE-BOOT-OK" in sb.stdout
              and "SECURE-BOOT-REJECT-OK" in sb.stdout,
              sb.stdout.strip()[-400:] + sb.stderr.strip()[-200:])

    print(f"BOOT-TESTS PASS={passed} FAIL={failed} SKIP={skipped}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
