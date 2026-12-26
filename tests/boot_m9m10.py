"""M9/M10 boot scenarios for Tushi OS NEXT (called by boot_test.py).

M9: one QEMU with AHCI disk + UHCI usb-kbd/usb-mouse + AC97 (WAV
capture) + virtio-net on a socket netdev to a Python network peer
in this harness (DHCP/ARP/ICMP/DNS/TCP server on raw Ethernet).
Why not slirp: this host sandbox blocks UDP egress entirely
(sendto -> EPERM, even loopback), so slirp's DNS proxy and any
guest UDP to the host return ICMP net-unreachable (pcap-verified).
The socket peer keeps every protocol real on the wire. The
kernel self-test must emit every device marker; USB input is
injected via the monitor after USB-READY; the WAV is analysed for
non-silence and ~440 Hz content. A second boot of the same AHCI
image proves raw-pattern persistence.

M10: GPT image boot, installer run from the live system onto a
blank virtual disk (shell commands over the serial socket), reboot
from the installed disk alone, corrupt update rejected, good
update applied to slot B, reboot on slot B, rollback to slot A,
then slot A corrupted host-side and bootloader recovery to slot B.

Only virtual images under build/ are ever written."""
import os
import shutil
import socket
import subprocess
import threading
import time
import wave

# Same budget as boot_test.FULL_BOOT_TIMEOUT: sessions on the
# populated disk traverse the full gated M3-M6+M9 self-test
# chain before their markers; PR #19 CI truncated mid-M6 at
# 180 s (60 s for some waits) under TCG. Marker-driven waits
# exit on the marker, so the cap only bounds a real hang.
# Installed-disk boots (SELFTEST-SKIP, no M6) keep 60/120 s.
FULL_BOOT_TIMEOUT = 420


class Qemu:
    def __init__(self, build, find_ovmf, name, extra_args,
                 serial_socket=False):
        code, vars_src = find_ovmf()
        self.build = build
        self.name = name
        vars_copy = os.path.join(build, f"OVMF_VARS.{name}.fd")
        shutil.copy(vars_src, vars_copy)
        self.mon_path = os.path.join(build, f"monitor-{name}.sock")
        self.ser_path = os.path.join(build, f"serial-{name}.sock")
        self.serial_log = os.path.join(build, f"serial-{name}.log")
        for p in (self.mon_path, self.ser_path, self.serial_log):
            if os.path.exists(p):
                os.unlink(p)
        cmd = [
            "qemu-system-x86_64", "-machine", "q35", "-m", "256",
            "-cpu", "qemu64",
            "-drive", f"if=pflash,format=raw,readonly=on,file={code}",
            "-drive", f"if=pflash,format=raw,file={vars_copy}",
        ] + extra_args + [
            "-display", "none", "-no-reboot",
            "-monitor", f"unix:{self.mon_path},server,nowait",
        ]
        if serial_socket:
            cmd += ["-serial", f"unix:{self.ser_path},server,nowait"]
        else:
            cmd += ["-serial", f"file:{self.serial_log}"]
        err = open(self.serial_log + ".qemu-stderr", "wb")
        self.proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL,
                                     stderr=err)
        self.mon = None
        self.ser = None
        self.transcript = b""
        self._ser_lock = threading.Lock()
        self._ser_thread = None
        for _ in range(50):
            try:
                self.mon = socket.socket(socket.AF_UNIX)
                self.mon.connect(self.mon_path)
                break
            except OSError:
                time.sleep(0.2)
        if self.mon:
            self.mon.settimeout(0.2)
        if serial_socket:
            for _ in range(50):
                try:
                    self.ser = socket.socket(socket.AF_UNIX)
                    self.ser.setsockopt(socket.SOL_SOCKET,
                                        socket.SO_RCVBUF, 1 << 20)
                    self.ser.connect(self.ser_path)
                    break
                except OSError:
                    self.ser = None
                    time.sleep(0.2)
        if self.ser:
            # Drain continuously: polling serial() every 0.25 s let
            # the QEMU chardev/UART FIFO back up during bursts and
            # the guest bounded-wait serial_putc dropped bytes,
            # losing transcript chunks (M11 status lines).
            self.ser.settimeout(0.5)
            self._ser_thread = threading.Thread(
                target=self._drain_serial, daemon=True)
            self._ser_thread.start()

    def mon_cmd(self, c):
        if not self.mon:
            return
        try:
            self.mon.sendall((c + "\n").encode())
            time.sleep(0.15)
            try:
                while self.mon.recv(65536):
                    pass
            except socket.timeout:
                pass
        except OSError:
            pass

    def _drain_serial(self):
        while True:
            try:
                data = self.ser.recv(65536)
            except (socket.timeout, OSError):
                if self.proc.poll() is not None:
                    return
                continue
            if not data:
                return
            with self._ser_lock:
                self.transcript += data

    def serial(self):
        if self.ser:
            with self._ser_lock:
                return self.transcript.decode("utf-8", "replace")
        try:
            with open(self.serial_log, "rb") as f:
                return f.read().decode("utf-8", "replace")
        except FileNotFoundError:
            return ""

    def wait(self, marker, timeout=60):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if marker in self.serial():
                return True
            if self.proc.poll() is not None:
                break
            time.sleep(0.25)
        return marker in self.serial()

    def shell_commands(self, commands, timeout=120):
        """Send shell commands one per fresh prompt (after desktop
        autostart burst), return transcript."""
        deadline = time.time() + timeout
        sent = 0
        prompts_seen = 0
        while time.time() < deadline and sent < len(commands):
            text = self.serial()
            if "TUSHI-NEXT-M7-OK" not in text and \
                    "TUSHI-NEXT-BOOT-OK" not in text:
                time.sleep(0.25)
                continue
            prompts = text.count("tushi> ")
            if prompts > prompts_seen:
                prompts_seen = prompts
                self.ser.sendall(commands[sent].encode() + b"\n")
                sent += 1
                time.sleep(0.4)
            else:
                time.sleep(0.25)
        return self.serial()

    def screendump(self, name):
        path = os.path.join(self.build, name + ".ppm")
        if os.path.exists(path):
            os.unlink(path)
        self.mon_cmd(f"screendump {path}")
        time.sleep(0.8)
        return path if os.path.exists(path) else None

    def close(self):
        self.mon_cmd("quit")
        time.sleep(0.5)
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()



# ---- Python network peer (socket netdev, raw Ethernet frames) ----
# QEMU socket netdev framing: 4-byte big-endian length + frame.
# Peer is gateway 10.0.2.2 + DNS 10.0.2.3, guest gets 10.0.2.15.
_PEER_MAC = bytes([0x52, 0x55, 0x0A, 0x00, 0x02, 0x02])
_GW = bytes([10, 0, 2, 2])
_DNS = bytes([10, 0, 2, 3])
_GUEST = bytes([10, 0, 2, 15])


def _cksum(data):
    if len(data) % 2:
        data += b"\x00"
    total = 0
    for i in range(0, len(data), 2):
        total += (data[i] << 8) + data[i + 1]
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return (~total) & 0xFFFF


def _eth(dst, ethertype, payload):
    return dst + _PEER_MAC + ethertype.to_bytes(2, "big") + payload


def _ipv4(src, dst, proto, payload, ident=1):
    hdr = bytearray(20)
    hdr[0] = 0x45
    hdr[2:4] = (20 + len(payload)).to_bytes(2, "big")
    hdr[4:6] = ident.to_bytes(2, "big")
    hdr[8] = 64
    hdr[9] = proto
    hdr[12:16] = src
    hdr[16:20] = dst
    hdr[10:12] = _cksum(bytes(hdr)).to_bytes(2, "big")
    return bytes(hdr) + payload


def _udp(src_ip, dst_ip, sport, dport, payload):
    seg = bytearray(8 + len(payload))
    seg[0:2] = sport.to_bytes(2, "big")
    seg[2:4] = dport.to_bytes(2, "big")
    seg[4:6] = len(seg).to_bytes(2, "big")
    seg[8:] = payload
    pseudo = src_ip + dst_ip + bytes([0, 17]) + len(seg).to_bytes(2, "big")
    seg[6:8] = _cksum(pseudo + bytes(seg)).to_bytes(2, "big")
    return bytes(seg)


class _TcpConn:
    """One peer-side TCP connection (reliable socket netdev: no
    loss/reorder, so no retransmit; guest window is honoured)."""

    def __init__(self, sport, dport, isn):
        self.sport = sport      # guest port
        self.dport = dport      # service port
        self.seq = isn          # next seq to send
        self.ack = 0            # next guest seq expected
        self.guest_window = 8192
        self.inflight = 0       # sent but unacked bytes
        self.snd = bytearray()  # queued application bytes
        self.peer_fin = False
        self.fin_sent = False
        self.established = False
        self.tls_in = None      # ssl.MemoryBIO pair for TLS ports
        self.tls_out = None
        self.tls_obj = None
        self.tls_plain = bytearray()


class NetPeer(threading.Thread):
    """DHCP + ARP + ICMP + DNS + TCP/UDP services on raw Ethernet.

    Services (gateway 10.0.2.2): TCP 18080 legacy PING/PONG (M9),
    18081 echo, 18082 64 KiB pattern source + FIN, 18083/18084
    TLS (valid / wrong-host cert, ssl.MemoryBIO over this TCP),
    18085 RST after first data, 18086/18087/18088 HTTPS for the
    real curl proof (valid test-CA cert / wrong-host cert /
    untrusted rogue-CA cert, HTTP 200 exact body on GET);
    other TCP ports RST (refused).
    UDP 18053 echo, other UDP ports ICMP port-unreachable.
    DNS at 10.0.2.3:53: peer.test A=10.0.2.2, example.com A,
    AAAA no-data, nx.test NXDOMAIN."""

    TCP_SERVICES = (18080, 18081, 18082, 18083, 18084, 18085,
                    18086, 18087, 18088)

    def __init__(self, port, tls_contexts=None):
        super().__init__(daemon=True)
        self.port = port
        self.ready = threading.Event()
        self.conn = None
        self.guest_mac = None
        self.ip_ident = 1
        self.tcp_conns = {}     # guest sport -> _TcpConn
        self.tls_contexts = tls_contexts or {}
        self._lock = threading.Lock()

    def send_frame(self, frame):
        if self.conn:
            with self._lock:
                self.conn.sendall(
                    len(frame).to_bytes(4, "big") + frame)

    def send_ip(self, src, dst, proto, payload):
        self.ip_ident += 1
        frame = _eth(self.guest_mac or b"\xff" * 6, 0x0800,
                     _ipv4(src, dst, proto, payload, self.ip_ident))
        self.send_frame(frame)

    def run(self):
        srv = socket.socket()
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind(("127.0.0.1", self.port))
        srv.listen(1)
        srv.settimeout(300)
        self.ready.set()
        try:
            self.conn, _ = srv.accept()
        except OSError:
            return
        self.conn.settimeout(300)
        buf = b""
        try:
            while True:
                chunk = self.conn.recv(65536)
                if not chunk:
                    break
                buf += chunk
                while len(buf) >= 4:
                    ln = int.from_bytes(buf[:4], "big")
                    if len(buf) < 4 + ln:
                        break
                    frame, buf = buf[4:4 + ln], buf[4 + ln:]
                    self.handle(frame)
        except OSError:
            pass
        srv.close()

    def handle(self, frame):
        if len(frame) < 14:
            return
        self.guest_mac = frame[6:12]
        ethertype = int.from_bytes(frame[12:14], "big")
        payload = frame[14:]
        if ethertype == 0x0806 and len(payload) >= 28:
            self.handle_arp(payload)
        elif ethertype == 0x0800 and len(payload) >= 20:
            ihl = (payload[0] & 0x0F) * 4
            proto = payload[9]
            src, dst = payload[12:16], payload[16:20]
            body = payload[ihl:]
            if proto == 17:
                self.handle_udp(src, dst, payload, body)
            elif proto == 1:
                self.handle_icmp(src, dst, body)
            elif proto == 6:
                self.handle_tcp(src, dst, body)

    def handle_arp(self, p):
        if int.from_bytes(p[6:8], "big") != 1:
            return
        sender_mac, sender_ip = p[8:14], p[14:18]
        target_ip = p[24:28]
        if target_ip not in (_GW, _DNS):
            return
        reply = (b"\x00\x01\x08\x00\x06\x04\x00\x02" + _PEER_MAC
                 + target_ip + sender_mac + sender_ip)
        self.send_frame(_eth(sender_mac, 0x0806, reply))

    def handle_udp(self, src, dst, ip_packet, seg):
        if len(seg) < 8:
            return
        sport = int.from_bytes(seg[0:2], "big")
        dport = int.from_bytes(seg[2:4], "big")
        data = seg[8:]
        if dport == 67:
            self.handle_dhcp(data)
        elif dport == 53 and dst == _DNS:
            self.handle_dns(src, sport, data)
        elif dport == 18053 and dst == _GW:
            reply = _udp(_GW, src, 18053, sport, data)
            self.send_ip(_GW, src, 17, reply)
        elif dst == _GW:
            # ICMP port-unreachable quoting the original packet.
            total = int.from_bytes(ip_packet[2:4], "big")
            quote = ip_packet[:min(total, 28)]
            icmp = bytearray(8 + len(quote))
            icmp[0] = 3
            icmp[1] = 3
            icmp[8:] = quote
            icmp[2:4] = _cksum(bytes(icmp)).to_bytes(2, "big")
            self.send_ip(_GW, src, 1, bytes(icmp))

    def handle_dhcp(self, data):
        if len(data) < 240 or data[236:240] != b"\x63\x82\x53\x63":
            return
        msg_type = None
        i = 240
        while i < len(data) and data[i] != 255:
            if data[i] == 0:
                i += 1
                continue
            ln = data[i + 1]
            if data[i] == 53 and ln >= 1:
                msg_type = data[i + 2]
            i += 2 + ln
        if msg_type not in (1, 3):
            return
        reply_type = 2 if msg_type == 1 else 5
        bootp = bytearray(240)
        bootp[0] = 2
        bootp[1] = 1
        bootp[2] = 6
        bootp[4:8] = data[4:8]          # xid
        bootp[16:20] = _GUEST            # yiaddr
        bootp[20:24] = _GW               # siaddr
        bootp[28:34] = data[28:34]       # chaddr
        bootp[236:240] = b"\x63\x82\x53\x63"
        opts = (bytes([53, 1, reply_type])
                + bytes([54, 4]) + _GW
                + bytes([51, 4]) + (86400).to_bytes(4, "big")
                + bytes([1, 4, 255, 255, 255, 0])
                + bytes([3, 4]) + _GW
                + bytes([6, 4]) + _DNS
                + bytes([255]))
        payload = bytes(bootp) + opts
        seg = _udp(_GW, b"\xff\xff\xff\xff", 67, 68, payload)
        self.send_ip(_GW, b"\xff\xff\xff\xff", 17, seg)

    def handle_dns(self, src, sport, data):
        if len(data) < 12:
            return
        # Parse qname labels + qtype.
        i = 12
        labels = []
        while i < len(data) and data[i] != 0:
            ln = data[i]
            labels.append(data[i + 1:i + 1 + ln].decode(
                "ascii", "replace"))
            i += ln + 1
        if i + 5 > len(data):
            return
        qname = ".".join(labels).lower()
        qtype = int.from_bytes(data[i + 1:i + 3], "big")
        question = data[12:i + 5]
        answers = b""
        nans = 0
        rcode = 0
        if qname == "nx.test":
            rcode = 3  # NXDOMAIN
        elif qtype == 1 and qname == "peer.test":
            answers = (b"\xc0\x0c\x00\x01\x00\x01\x00\x00\x00\x3c"
                       b"\x00\x04" + _GW)
            nans = 1
        elif qtype == 1 and qname == "example.com":
            answers = (b"\xc0\x0c\x00\x01\x00\x01\x00\x00\x00\x3c"
                       b"\x00\x04" + bytes([93, 184, 216, 34]))
            nans = 1
        elif qname in ("peer.test", "example.com"):
            pass  # AAAA etc.: NOERROR, no data
        else:
            rcode = 3
        flags = 0x8180 | rcode
        header = (data[0:2] + flags.to_bytes(2, "big")
                  + b"\x00\x01" + nans.to_bytes(2, "big")
                  + b"\x00\x00\x00\x00")
        seg = _udp(_DNS, src, 53, sport, header + question + answers)
        self.send_ip(_DNS, src, 17, seg)

    def handle_icmp(self, src, dst, body):
        if len(body) < 8 or body[0] != 8:
            return
        reply = bytearray(body)
        reply[0] = 0
        reply[2:4] = b"\x00\x00"
        reply[2:4] = _cksum(bytes(reply)).to_bytes(2, "big")
        self.send_ip(dst, src, 1, bytes(reply))

    # ---- TCP ----
    def _tcp_seg(self, sport, dport, seq, ack, flags, payload=b""):
        seg = bytearray(20 + len(payload))
        seg[0:2] = sport.to_bytes(2, "big")
        seg[2:4] = dport.to_bytes(2, "big")
        seg[4:8] = (seq & 0xFFFFFFFF).to_bytes(4, "big")
        seg[8:12] = (ack & 0xFFFFFFFF).to_bytes(4, "big")
        seg[12] = 5 << 4
        seg[13] = flags
        seg[14:16] = (65535).to_bytes(2, "big")
        seg[20:] = payload
        pseudo = _GW + _GUEST + bytes([0, 6]) + len(seg).to_bytes(2, "big")
        seg[16:18] = _cksum(pseudo + bytes(seg)).to_bytes(2, "big")
        return bytes(seg)

    def _tcp_send(self, c, flags, payload=b""):
        out = self._tcp_seg(c.dport, c.sport, c.seq, c.ack,
                            flags, payload)
        self.send_ip(_GW, _GUEST, 6, out)
        c.seq += len(payload)
        c.inflight += len(payload)
        if flags & 0x01:  # FIN consumes a sequence number
            c.seq += 1
            c.fin_sent = True

    def _tcp_flush(self, c):
        """Send queued bytes within the guest window; FIN when the
        application is done and the queue drained."""
        SYN, ACK, PSH, FIN, RST = 0x02, 0x10, 0x08, 0x01, 0x04
        while c.snd and c.inflight < c.guest_window:
            room = c.guest_window - c.inflight
            chunk = bytes(c.snd[:min(1460, room)])
            del c.snd[:len(chunk)]
            self._tcp_send(c, PSH | ACK, chunk)
        if (not c.snd and not c.fin_sent and
                (c.peer_fin or c.dport == 18082)):
            self._tcp_send(c, FIN | ACK)

    def _tls_feed(self, c, data):
        """Feed ciphertext to the TLS server; queue ciphertext
        replies; answer plaintext ping with pong."""
        import ssl as _ssl
        if c.tls_obj is None:
            ctx = self.tls_contexts.get(c.dport)
            if ctx is None:
                return
            c.tls_in = _ssl.MemoryBIO()
            c.tls_out = _ssl.MemoryBIO()
            c.tls_obj = ctx.wrap_bio(c.tls_in, c.tls_out,
                                     server_side=True)
        if data:
            c.tls_in.write(data)
        try:
            c.tls_obj.do_handshake()
        except _ssl.SSLWantReadError:
            pass
        except _ssl.SSLError:
            pass
        for _ in range(8):
            try:
                plain = c.tls_obj.read(4096)
            except _ssl.SSLWantReadError:
                break
            except _ssl.SSLError:
                break
            if not plain:
                break
            c.tls_plain += plain
            if b"TUSHI-TLS-PING" in c.tls_plain:
                c.tls_plain = bytearray()
                try:
                    c.tls_obj.write(b"TUSHI-TLS-PONG")
                except _ssl.SSLError:
                    pass
            if b"GET " in c.tls_plain and \
                    b"\r\n\r\n" in c.tls_plain:
                # Real curl HTTPS proof: HTTP/1.1 200, exact
                # body asserted in-guest (curl-https-test.sh).
                c.tls_plain = bytearray()
                body = b"CURL-HTTPS-BODY-42\n"
                try:
                    c.tls_obj.write(
                        b"HTTP/1.1 200 OK\r\n"
                        b"Content-Type: text/plain\r\n"
                        b"Content-Length: " +
                        str(len(body)).encode() + b"\r\n"
                        b"Connection: close\r\n\r\n" + body)
                except _ssl.SSLError:
                    pass
        while True:
            out = c.tls_out.read()
            if not out:
                break
            c.snd += out

    def handle_tcp(self, src, dst, seg):
        if len(seg) < 20 or dst != _GW:
            return
        sport = int.from_bytes(seg[0:2], "big")
        dport = int.from_bytes(seg[2:4], "big")
        seq = int.from_bytes(seg[4:8], "big")
        ack = int.from_bytes(seg[8:12], "big")
        flags = seg[13]
        window = int.from_bytes(seg[14:16], "big")
        doff = (seg[12] >> 4) * 4
        data = seg[doff:]
        SYN, ACK, PSH, FIN, RST = 0x02, 0x10, 0x08, 0x01, 0x04

        if flags & SYN and not flags & ACK:
            if dport not in self.TCP_SERVICES:
                out = self._tcp_seg(dport, sport, 0, seq + 1,
                                    RST | ACK)
                self.send_ip(_GW, src, 6, out)
                return
            c = _TcpConn(sport, dport, isn=1000 + sport)
            c.ack = seq + 1
            c.guest_window = window or 8192
            self.tcp_conns[sport] = c
            out = self._tcp_seg(dport, sport, c.seq, c.ack,
                                SYN | ACK)
            c.seq += 1
            self.send_ip(_GW, src, 6, out)
            if dport == 18082:
                c.snd += bytes(((i * 17 + 3) & 0xFF)
                               for i in range(65536))
            return

        c = self.tcp_conns.get(sport)
        if c is None or c.dport != dport:
            if not flags & RST:
                out = self._tcp_seg(dport, sport, ack, seq + len(data),
                                    RST | ACK)
                self.send_ip(_GW, src, 6, out)
            return
        if flags & RST:
            del self.tcp_conns[sport]
            return
        c.established = True
        c.guest_window = window
        if flags & ACK:
            # Bytes the guest acked leave the inflight count.
            acked = (ack - (c.seq - c.inflight)) & 0xFFFFFFFF
            if acked <= c.inflight:
                c.inflight -= acked
        if data and seq == c.ack:
            c.ack += len(data)
            if c.dport == 18080:
                if b"TUSHI-TCP-PING" in data:
                    c.snd += b"TUSHI-TCP-PONG"
            elif c.dport == 18081:
                c.snd += data
            elif c.dport in (18083, 18084, 18086, 18087, 18088):
                self._tls_feed(c, data)
            elif c.dport == 18085:
                out = self._tcp_seg(dport, sport, c.seq, c.ack,
                                    RST | ACK)
                self.send_ip(_GW, src, 6, out)
                del self.tcp_conns[sport]
                return
            # ACK the data (flush may piggyback).
            if not c.snd:
                self._tcp_send(c, ACK)
        elif data:
            self._tcp_send(c, ACK)  # duplicate/gap: re-ACK
        if flags & FIN and seq + len(data) == c.ack:
            c.ack += 1
            c.peer_fin = True
            if c.dport in (18083, 18084, 18086, 18087, 18088):
                self._tls_feed(c, b"")
            if not c.snd and not c.fin_sent:
                self._tcp_send(c, FIN | ACK)
            else:
                self._tcp_send(c, ACK)
        self._tcp_flush(c)


def analyse_wav(path):
    """Return (rms, approx_freq) of the loudest channel segment."""
    with wave.open(path, "rb") as w:
        frames = w.getnframes()
        chans = w.getnchannels()
        width = w.getsampwidth()
        rate = w.getframerate()
        raw = w.readframes(frames)
    if width != 2 or frames == 0:
        return 0, 0
    import struct
    samples = struct.unpack("<%dh" % (len(raw) // 2), raw)
    mono = samples[::chans]
    # Find the loudest 0.2 s window.
    win = max(1, rate // 5)
    best_rms, best = 0, mono[:win]
    for start in range(0, max(1, len(mono) - win), win // 2):
        seg = mono[start:start + win]
        rms = (sum(s * s for s in seg) / len(seg)) ** 0.5
        if rms > best_rms:
            best_rms, best = rms, seg
    crossings = sum(1 for a, b in zip(best, best[1:])
                    if (a < 0) != (b < 0))
    freq = crossings * rate / (2 * len(best)) if best else 0
    return best_rms, freq


def _free_port():
    """Ephemeral host port for the socket-netdev peer: fixed
    ports collide when several worktrees run boot tests in
    parallel (observed in the swarm)."""
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def m9_boot(check, build, find_ovmf, esp, disk, ahci_img, wav_path,
            name, expect_persist, nvme_img=None):
    peer_port = _free_port()
    peer = NetPeer(peer_port)
    peer.start()
    peer.ready.wait(5)
    args = [
        "-drive", f"format=raw,file={esp}",
        "-drive", f"if=none,format=raw,file={disk},id=vd0",
        "-device", "virtio-blk-pci,drive=vd0",
        "-drive", f"if=none,format=raw,file={ahci_img},id=hd0",
        "-device", "ahci,id=ahci0",
        "-device", "ide-hd,drive=hd0,bus=ahci0.0",
        "-device", "piix3-usb-uhci,id=uhci0",
        "-device", "usb-kbd,bus=uhci0.0",
        "-device", "usb-mouse,bus=uhci0.0",
        "-audiodev", f"wav,id=snd0,path={wav_path}",
        "-device", "AC97,audiodev=snd0",
        "-netdev", f"socket,id=net0,connect=127.0.0.1:{peer_port}",
        "-device", "virtio-net-pci,netdev=net0,disable-modern=on",
    ]
    if nvme_img:
        args += ["-drive", f"if=none,format=raw,file={nvme_img},id=nv0",
                 "-device", "nvme,drive=nv0,serial=tushi-nvme0"]
    q = Qemu(build, find_ovmf, name, args)
    try:
        usb_ready = q.wait("USB-READY", FULL_BOOT_TIMEOUT)
        check(f"{name}: usb hid enumerated", usb_ready,
              q.serial()[-500:])
        if usb_ready:
            for _ in range(3):
                q.mon_cmd("sendkey a")
                time.sleep(0.3)
                q.mon_cmd("mouse_move 10 5")
                time.sleep(0.3)
        ok = q.wait("TUSHI-NEXT-M9-OK", 300)  # post-USB-READY remainder, CI TCG
        serial = q.serial()
        check(f"{name}: M9-OK all devices", ok, serial[-800:])
        for marker in ["ACPI-OK", "AHCI-OK", "AHCI-TUSHIFS-OK",
                       "NVME-OK", "NVME-TUSHIFS-OK",
                       "USB-HID-OK", "AUDIO-OK", "DHCP-OK", "PING-OK",
                       "DNS-OK", "TCP-OK", "NET-OK",
                       "TUSHI-NEXT-BOOT-OK"]:
            check(f"{name}: marker {marker}", marker in serial)
        check(f"{name}: NET_IP value", "NET_IP=167772687" in serial)
        check(f"{name}: DNS_IP value", "DNS_IP=1572395042" in serial)
        if expect_persist:
            check(f"{name}: ahci pattern persisted",
                  "AHCI-PERSIST-OK" in serial)
            check(f"{name}: nvme pattern persisted",
                  "NVME-PERSIST-OK" in serial)
        check(f"{name}: no panic", "TUSHI-NEXT-PANIC" not in serial)
        shot = q.screendump(name)
        check(f"{name}: screendump", shot is not None)
        return serial
    finally:
        q.close()
        peer.join(timeout=2)


def _m17_tls_contexts(check, build):
    """Server certs for the TLS peer, signed by the build-time
    test CA (build/m17-tls/ca.{crt,key}, Makefile): peer.test
    (valid) and other.test (wrong host for the client's SNI),
    plus a rogue-CA peer.test cert for the curl proof."""
    import ssl
    ca_crt = os.path.join(build, "m17-tls", "ca.crt")
    ca_key = os.path.join(build, "m17-tls", "ca.key")
    if not (os.path.exists(ca_crt) and os.path.exists(ca_key)):
        check("m17: test CA present (make build/compat/musl-tls)",
              False, ca_crt)
        return {}
    contexts = {}
    by_host = {}
    for port, host in ((18083, "peer.test"), (18084, "other.test")):
        key = os.path.join(build, "m17-tls", f"{host}.key")
        csr = os.path.join(build, "m17-tls", f"{host}.csr")
        crt = os.path.join(build, "m17-tls", f"{host}.crt")
        ext = os.path.join(build, "m17-tls", f"{host}.ext")
        with open(ext, "w") as f:
            f.write(f"subjectAltName=DNS:{host}\n"
                    "basicConstraints=critical,CA:FALSE\n"
                    "keyUsage=critical,digitalSignature,"
                    "keyEncipherment\n"
                    "extendedKeyUsage=serverAuth\n")
        subprocess.run(
            ["openssl", "req", "-newkey", "rsa:2048", "-nodes",
             "-keyout", key, "-out", csr, "-subj", f"/CN={host}"],
            check=True, capture_output=True)
        subprocess.run(
            ["openssl", "x509", "-req", "-in", csr, "-CA", ca_crt,
             "-CAkey", ca_key, "-CAcreateserial", "-out", crt,
             "-days", "3650", "-extfile", ext],
            check=True, capture_output=True)
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.minimum_version = ssl.TLSVersion.TLSv1_2
        ctx.load_cert_chain(crt, key)
        contexts[port] = ctx
        by_host[host] = ctx
    # SWARM3 track F: real curl HTTPS ports reuse the same
    # test-CA certs (18086 valid peer.test, 18087 wrong-host
    # other.test); 18088 serves a peer.test cert signed by a
    # rogue CA the guest must not trust.
    contexts[18086] = by_host["peer.test"]
    contexts[18087] = by_host["other.test"]
    rogue_crt = os.path.join(build, "m17-tls", "rogue-ca.crt")
    rogue_key = os.path.join(build, "m17-tls", "rogue-ca.key")
    subprocess.run(
        ["openssl", "req", "-x509", "-newkey", "rsa:2048",
         "-nodes", "-keyout", rogue_key, "-out", rogue_crt,
         "-days", "3650", "-subj", "/CN=Rogue Test CA",
         "-addext", "basicConstraints=critical,CA:TRUE",
         "-addext", "keyUsage=critical,keyCertSign,cRLSign"],
        check=True, capture_output=True)
    key = os.path.join(build, "m17-tls", "rogue-peer.key")
    csr = os.path.join(build, "m17-tls", "rogue-peer.csr")
    crt = os.path.join(build, "m17-tls", "rogue-peer.crt")
    ext = os.path.join(build, "m17-tls", "peer.test.ext")
    subprocess.run(
        ["openssl", "req", "-newkey", "rsa:2048", "-nodes",
         "-keyout", key, "-out", csr, "-subj", "/CN=peer.test"],
        check=True, capture_output=True)
    subprocess.run(
        ["openssl", "x509", "-req", "-in", csr, "-CA", rogue_crt,
         "-CAkey", rogue_key, "-CAcreateserial", "-out", crt,
         "-days", "3650", "-extfile", ext],
        check=True, capture_output=True)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(crt, key)
    contexts[18088] = ctx
    return contexts


def run_m17_net(check, build, find_ovmf, esp, disk):
    """M17: external TCP/UDP/DNS/TLS from musl apps over the
    socket-netdev peer, driven through the interactive shell.
    Internet egress is NOT TESTED (sandbox blocks it)."""
    contexts = _m17_tls_contexts(check, build)
    peer_port = _free_port()
    peer = NetPeer(peer_port, tls_contexts=contexts)
    peer.start()
    peer.ready.wait(5)
    # Private disk copy: the boot mutates it (resolv.conf,
    # persistence markers) and must not race other scenarios.
    m17_disk = os.path.join(build, "m17-disk.img")
    shutil.copy(disk, m17_disk)
    q = Qemu(build, find_ovmf, "m17net", [
        "-drive", f"format=raw,file={esp}",
        "-drive", f"if=none,format=raw,file={m17_disk},id=vd0",
        "-device", "virtio-blk-pci,drive=vd0",
        "-netdev", f"socket,id=net0,connect=127.0.0.1:{peer_port}",
        "-device", "virtio-net-pci,netdev=net0,disable-modern=on",
    ], serial_socket=True)
    try:
        q.shell_commands(["run /bin/musl-net",
                          "run /bin/musl-tls",
                          "run /bin/busybox sh "
                          "/etc/curl-https-test.sh",
                          "cat /etc/resolv.conf"], 600)
        q.wait("CURL-HTTPS-ALL-OK", 300)
        # resolv.conf cat comes after; give it a moment.
        q.wait("nameserver 10.0.2.3", 30)
        serial = q.serial()
        check("m17: musl getaddrinfo DNS over UDP",
              "MUSL-NET-DNS-OK" in serial, serial[-800:])
        check("m17: external TCP echo/peek/shutdown",
              "MUSL-NET-TCP-OK" in serial, serial[-800:])
        check("m17: external TCP 64KiB source + EOF",
              "MUSL-NET-TCP-SOURCE-OK" in serial, serial[-800:])
        check("m17: nonblocking + refused connect semantics",
              "MUSL-NET-CONNECT-OK" in serial, serial[-800:])
        check("m17: external UDP echo/ICMP-refused/broadcast",
              "MUSL-NET-UDP-OK" in serial, serial[-800:])
        check("m17: musl-net exit 53",
              "MUSL-NET-OK" in serial and "[exit 53]" in serial
              and "MUSL-FAIL musl-net" not in serial,
              serial[-800:])
        check("m17: TLS verified session (mbedTLS, test CA)",
              "MUSL-TLS-OK" in serial
              and "MUSL-TLS-VERSION TLSv1.3" in serial,
              serial[-800:])
        check("m17: TLS wrong-host cert rejected",
              "MUSL-TLS-BADCERT-REJECTED" in serial
              and "[exit 54]" in serial
              and "MUSL-FAIL musl-tls" not in serial,
              serial[-800:])
        check("curl-https: verified GET 200 exact body "
              "(mbedTLS, test CA via --cacert)",
              "CURL-HTTPS-VERSION-OK" in serial
              and "CURL-CA-BUNDLE-OK" in serial
              and "CURL-HTTPS-GET-OK" in serial,
              serial[-800:])
        check("curl-https: wrong-host cert rejected (exit 60)",
              "CURL-HTTPS-WRONGHOST-REJECTED" in serial,
              serial[-800:])
        check("curl-https: untrusted-CA cert rejected (exit 60)",
              "CURL-HTTPS-UNTRUSTED-REJECTED" in serial,
              serial[-800:])
        check("curl-https: default Mozilla bundle rejects "
              "test CA (exit 60)",
              "CURL-HTTPS-DEFAULT-BUNDLE-REJECTS-TESTCA"
              in serial, serial[-800:])
        check("curl-https: script exit 55, no failure marker",
              "CURL-HTTPS-ALL-OK" in serial
              and "[exit 55]" in serial
              and "CURL-HTTPS-FAIL" not in serial,
              serial[-800:])
        check("m17: resolv.conf from DHCP lease",
              "nameserver 10.0.2.3" in serial, serial[-800:])
        check("m17: no panic",
              "TUSHI-NEXT-PANIC" not in serial, serial[-800:])
    finally:
        q.close()
        peer.join(timeout=2)


def run_m9_m10(check, build, find_ovmf, read_ppm, esp, disk):
    # ---------- M9 ----------
    ahci_img = os.path.join(build, "ahci-disk.img")
    with open(ahci_img, "wb") as f:
        f.truncate(64 * 1024 * 1024)
    wav_path = os.path.join(build, "m9-audio.wav")
    if os.path.exists(wav_path):
        os.unlink(wav_path)
    nvme_img = os.path.join(build, "nvme-disk.img")
    with open(nvme_img, "wb") as f:
        f.truncate(64 * 1024 * 1024)
    m9_boot(check, build, find_ovmf, esp, disk, ahci_img, wav_path,
            "m9", expect_persist=False, nvme_img=nvme_img)
    if os.path.exists(wav_path) and os.path.getsize(wav_path) > 1000:
        rms, freq = analyse_wav(wav_path)
        check("m9: audio wav non-silent ~440Hz",
              rms > 500 and 380 < freq < 520,
              f"rms={rms:.0f} freq={freq:.0f}")
    else:
        check("m9: audio wav exists", False, wav_path)
    m9_boot(check, build, find_ovmf, esp, disk, ahci_img, wav_path,
            "m9b", expect_persist=True, nvme_img=nvme_img)

    # ---------- M17: external networking + TLS ----------
    run_m17_net(check, build, find_ovmf, esp, disk)

    # ---------- M10: GPT image boot ----------
    gpt_img = os.path.join(build, "tushi-gpt.img")
    if os.path.exists(gpt_img):
        q = Qemu(build, find_ovmf, "m10gpt", [
            "-drive", f"format=raw,file={gpt_img}",
            "-drive", f"if=none,format=raw,file={disk},id=vd0",
            "-device", "virtio-blk-pci,drive=vd0",
        ])
        try:
            ok = q.wait("TUSHI-NEXT-BOOT-OK", FULL_BOOT_TIMEOUT)
            serial = q.serial()
            check("m10: GPT ESP image boots slot A",
                  ok and "[boot] kernel slot A loaded" in serial,
                  serial[-500:])
        finally:
            q.close()
    else:
        check("m10: GPT image exists (make build/tushi-gpt.img)",
              False, gpt_img)

    # ---------- M10: installer ----------
    target = os.path.join(build, "installed-disk.img")
    with open(target, "wb") as f:
        f.truncate(128 * 1024 * 1024)
    q = Qemu(build, find_ovmf, "m10install", [
        "-drive", f"format=raw,file={esp}",
        "-drive", f"if=none,format=raw,file={disk},id=vd0",
        "-device", "virtio-blk-pci,drive=vd0",
        "-drive", f"if=none,format=raw,file={target},id=vd1",
        "-device", "virtio-blk-pci,drive=vd1",
    ], serial_socket=True)
    try:
        q.shell_commands(["admin installer 1 --yes tushi --with-test-update-fixtures"],
                         FULL_BOOT_TIMEOUT)  # waits out full self-test boot to prompt
        # Payload is 25 MiB with python/git/cairo (was 9 MiB);
        # copy is sector-at-a-time TushiFS writes under TCG +
        # swarm contention, so the wait is generous, not a hang
        # allowance: INSTALL-FAIL still fails the check below.
        ok = q.wait("INSTALL-OK", 600)
        serial = q.serial()
        check("m10: installer completes + linux userspace payload",
              ok and "linux userspace installed" in serial
              and "installer: payload" in serial, serial[-800:])
    finally:
        q.close()

    def installed_boot(name, commands=None, wait_marker=None,
                       screendump=False):
        q = Qemu(build, find_ovmf, name, [
            "-drive", f"if=none,format=raw,file={target},id=vd0",
            "-device", "virtio-blk-pci,drive=vd0",
        ], serial_socket=commands is not None)
        try:
            if commands:
                q.shell_commands(commands, 300)
            if wait_marker:
                q.wait(wait_marker, 300)
            else:
                q.wait("TUSHI-NEXT-BOOT-OK", 60)
                time.sleep(2)
            shot = q.screendump(name) if screendump else None
            return q.serial(), shot
        finally:
            q.close()

    serial, shot = installed_boot("m10boot", screendump=True)
    check("m10: installed disk boots alone to desktop",
          "TUSHI-NEXT-BOOT-OK" in serial and
          "INSTALLED-USER-OK" in serial and
          "[boot] kernel slot A loaded" in serial,
          serial[-800:])
    # M11: installed system runs no destructive self-tests, desktop
    # and shell are uid 1000, serviced is the declared root broker,
    # kernel signature verified by the bootloader.
    check("m11: installed no self-test, uid1000 session",
          "SELFTEST-SKIP" in serial and
          "DESKTOP-UID1000" in serial and
          "SHELL-UID1000" in serial and
          "SERVICED-READY uid=0" in serial and
          "KERNEL-SIG-OK slot=a" in serial and
          all(m not in serial for m in [
              "TUSHI-NEXT-M3-OK", "TUSHI-NEXT-M4-OK",
              "TUSHI-NEXT-M5-OK", "TUSHI-NEXT-M6-OK",
              "PERSIST-WROTE", "SELFTEST-GATE-OK"]),
          serial[-800:])

    # M11: uid 1000 shell cannot write /etc, cannot run installer
    # directly, cannot claim the framebuffer by running a binary
    # named desktop; home write works.
    serial, _ = installed_boot("m11security", commands=[
        "id",
        "touch /etc/evil",
        "touch /home/security-ok",
        "run /bin/installer 1 --yes tushi",
        "run /bin/desktop",
        "ls /bin",
    ], wait_marker="serviced")
    check("m11: uid1000 denied etc/installer/fb, home ok",
          "uid=1000 gid=1000 caps=0" in serial and
          "touch /etc/evil" in serial and
          "must run as root" in serial and
          "DESKTOP-FAIL fb claim" in serial and
          "bad-elf" not in serial and
          "win-bad" not in serial,
          serial[-1200:])
    # SWARM3 track D: the INSTALLED disk carries the real Linux
    # userspace. Reboot from the installed disk alone (no live
    # media in this QEMU) and run the shipped check script as
    # uid 1000: BusyBox applet links, ash, /proc+/dev, GNU
    # make/tar/gzip, curl HTTPS version + CA bundle, Lua
    # selftest, SQLite DB, glibc sed/grep/ls/mawk via installed
    # ld-linux, CPython selftest (exit 54), git repo cycle,
    # cairo/font render (exit 55), touch, ld-musl direct.
    # Marker + exit 0 asserted; zip/unzip binaries and the M17
    # test CA cert are NOT installed (declared in docs).
    serial, _ = installed_boot("installedlinux", commands=[
        "run /bin/busybox sh /etc/installed-linux-check.sh",
        "ls /bin",
    ], wait_marker="INSTALLED-LINUX-OK")  # python+git+cairo: slow under TCG
    check("installed: linux userspace runs from installed disk",
          "INSTALLED-LINUX-OK" in serial
          and "INSTALLED-LINUX-FAIL" not in serial
          and "[exit 0]" in serial
          and all(m in serial for m in [
              "INSTALLED-ECHO-LINK-OK", "INSTALLED-ASH-OK",
              "INSTALLED-PROC-OK", "INSTALLED-DEV-NULL-OK",
              "INSTALLED-MAKE-OK", "INSTALLED-TAR-GZIP-OK",
              "INSTALLED-CURL-OK", "INSTALLED-CURL-HTTPS-OK",
              "INSTALLED-CA-BUNDLE-OK", "INSTALLED-LUA-OK",
              "INSTALLED-SQLITE-OK",
              "INSTALLED-GLIBC-SED-OK",
              "INSTALLED-GLIBC-GREP-OK",
              "INSTALLED-PYTHON-OK", "INSTALLED-GIT-OK",
              "INSTALLED-CAIRO-OK", "INSTALLED-GLIBC-LS-OK",
              "INSTALLED-GLIBC-MAWK-OK", "INSTALLED-TOUCH-OK",
              "INSTALLED-LD-MUSL-OK"])
          and "busybox" in serial and "sqlite3" in serial,
          serial[-2000:])
    check("m10: installed screendump", shot is not None)
    if shot:
        w, h, px = read_ppm(shot)
        nonblack = sum(1 for i in range(0, len(px), 300)
                       if px[i] + px[i + 1] + px[i + 2] > 60)
        check("m10: installed desktop non-blank",
              nonblack > (len(px) // 300) * 0.5)

    # Corrupt/wrong-key/legacy updates rejected, good update armed
    # as trial; version NOT committed before the trial boot.
    serial, _ = installed_boot("m10update", commands=[
        "admin updater apply /update/corrupt.tupd",
        "admin updater apply /update/wrongkey.tupd",
        "admin updater apply /update/legacy.tupd",
        "admin updater apply /update/pkg.tupd",
        "admin updater status",
    ], wait_marker="UPDATER-STATUS-OK")
    check("m11: corrupt+wrongkey+legacy updates rejected",
          serial.count("UPDATE-REJECTED") >= 3 and
          "UPDATE-REJECTED legacy-hmac" in serial, serial[-1200:])
    check("m11: good update armed as trial, version uncommitted",
          "UPDATE-OK version=2 slot=b trial" in serial and
          "trial pending slot=b tries=0 version=2" in serial and
          "installed package version 1" in serial, serial[-1200:])

    serial, _ = installed_boot("m10slotb", wait_marker="BOOT-CONFIRMED")
    check("m11: trial slot B confirmed after desktop",
          "TRIAL-BOOT slot=b tries=1" in serial and
          "KERNEL-SIG-OK slot=b" in serial and
          "[boot] kernel slot B loaded" in serial and
          "BOOT-CONFIRMED slot=b version=2" in serial and
          "INSTALLED-USER-OK" in serial, serial[-800:])

    serial, _ = installed_boot("m11confirmed", commands=[
        "admin updater status",
    ], wait_marker="UPDATER-STATUS-OK")
    check("m11: confirmed slot B, version committed, no trial",
          "[boot] kernel slot B loaded" in serial and
          "trial: none" in serial and
          "installed package version 2" in serial, serial[-800:])

    # Review regression: second update with B committed must
    # write slot A (not overwrite committed B), confirm on A,
    # then rollback must return to B (not hardcoded A).
    serial, _ = installed_boot("m11update3", commands=[
        "admin updater apply /update/pkg3.tupd",
        "admin updater status",
    ], wait_marker="UPDATER-STATUS-OK")
    check("review: second update targets non-committed slot A",
          "UPDATE-OK version=3 slot=a trial" in serial and
          "trial pending slot=a tries=0 version=3" in serial and
          "installed package version 2" in serial, serial[-1200:])

    serial, _ = installed_boot("m11slota3", wait_marker="BOOT-CONFIRMED")
    check("review: trial slot A confirmed, version 3",
          "TRIAL-BOOT slot=a tries=1" in serial and
          "BOOT-CONFIRMED slot=a version=3" in serial,
          serial[-800:])

    serial, _ = installed_boot("m10rollback", commands=[
        "admin updater rollback",
    ], wait_marker="ROLLBACK-OK")
    check("m10: rollback to slot B", "ROLLBACK-OK slot=b" in serial,
          serial[-500:])

    serial, _ = installed_boot("m10slota")
    check("m10: reboot back on slot B",
          "[boot] kernel slot B loaded" in serial, serial[-500:])

    # M11 trial rollback: signed fault kernel in slot B + armed
    # trial; 3 panicking boots consume the attempts, the 4th rolls
    # back automatically to committed slot A.
    trial_target = os.path.join(build, "trial-disk.img")
    shutil.copy(target, trial_target)
    fault_elf = os.path.join(build, "kernel-fault-div0.elf")
    fault_sig = os.path.join(build, "kernel-fault-div0.sig")
    root_dir = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    subprocess.run(["python3",
                    os.path.join(root_dir, "tools", "update_pkg.py"),
                    "sign-file", "--signing-key-file",
                    os.path.join(build, "update-test-seed.hex"),
                    "--in", fault_elf, "--out", fault_sig, "--force"],
                   check=True, capture_output=True)
    trial_cfg = os.path.join(build, "trial.cfg")
    with open(trial_cfg, "w") as f:
        f.write("trial=b\ntries=0\nversion=3\n")
    slot_cfg = os.path.join(build, "slot-a.cfg")
    with open(slot_cfg, "w") as f:
        f.write("slot=a\n")
    offset = 2048 * 512
    for src, dst in [(fault_elf, "::/KERNELB.ELF"),
                     (fault_sig, "::/KERNELB.SIG"),
                     (trial_cfg, "::/TRIAL.CFG"),
                     (slot_cfg, "::/TUSHI.CFG")]:
        subprocess.run(["mcopy", "-o", "-i",
                        f"{trial_target}@@{offset}", src, dst],
                       check=True, capture_output=True)

    def trial_boot(name, marker):
        q = Qemu(build, find_ovmf, name, [
            "-drive", f"if=none,format=raw,file={trial_target},id=vd0",
            "-device", "virtio-blk-pci,drive=vd0",
        ])
        try:
            q.wait(marker, 60)
            return q.serial()
        finally:
            q.close()

    for attempt in (1, 2, 3):
        serial = trial_boot(f"m11trial{attempt}", "TUSHI-NEXT-PANIC")
        check(f"m11: trial attempt {attempt} panics unconfirmed",
              f"TRIAL-BOOT slot=b tries={attempt}" in serial and
              "TUSHI-NEXT-PANIC" in serial and
              "BOOT-CONFIRMED" not in serial,
              serial[-500:])
    serial = trial_boot("m11trialrollback", "DESKTOP-UID1000")
    check("m11: automatic rollback to slot A after 3 failures",
          "TRIAL-ROLLBACK" in serial and
          "[boot] kernel slot A loaded" in serial and
          "TUSHI-NEXT-BOOT-OK" in serial and
          "DESKTOP-UID1000" in serial,
          serial[-800:])

    # Recovery: corrupt slot A on the ESP host-side (ESP at LBA 2048,
    # mtools offset syntax), cfg still says slot=a, bootloader must
    # fall back to slot B with RECOVERY-OK.
    garbage = os.path.join(build, "garbage-kernel.elf")
    with open(garbage, "wb") as f:
        f.write(b"NOT-A-KERNEL" * 100)
    offset = 2048 * 512
    subprocess.run(["mcopy", "-o", "-i", f"{target}@@{offset}",
                    slot_cfg, "::/TUSHI.CFG"],
                   check=True, capture_output=True)
    subprocess.run(["mcopy", "-o", "-i", f"{target}@@{offset}",
                    garbage, "::/KERNEL.ELF"],
                   check=True, capture_output=True)
    serial, _ = installed_boot("m10recovery")
    check("m10: bootloader recovery to slot B",
          "RECOVERY-OK" in serial and
          "[boot] kernel slot B loaded" in serial and
          "TUSHI-NEXT-BOOT-OK" in serial, serial[-800:])
