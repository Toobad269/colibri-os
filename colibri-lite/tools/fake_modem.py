#!/usr/bin/env python3
"""
A pretend LTE modem for testing Colibri Lite in the emulator, without hardware.

    python3 tools/fake_modem.py FOLDER          (start it BEFORE run.py)
    COLIBRI_SERIALS="tcp:127.0.0.1:5602 tcp:127.0.0.1:5603" python3 tools/run.py ...

COM2 (port 5602) is the AT port, COM3 (5603) the data port, like a real USB modem.
  - Standard AT commands: SIM ready, network "TestNet", signal, SMS in text mode.
  - SMS to the device: put a file into FOLDER/inject/ (first line the sender's
    number, then the text). SMS the device sends land in FOLDER/sent.txt.
  - Mobile data: "ATD*99#" -> PPP (LCP, PAP, IPCP). The network gives the device
    10.64.0.2; the "network" is 10.64.0.1 and answers ping.
    UDP to 127.0.0.1:4465 on this Mac goes to the device's port 4455 (the control
    line); UDP the device sends to 10.64.0.1:PORT comes out at 127.0.0.1:PORT.
"""
import os, socket, struct, sys, threading, time, select

FOLDER = sys.argv[1] if len(sys.argv) > 1 else "."
os.makedirs(os.path.join(FOLDER, "inject"), exist_ok=True)
LOG = open(os.path.join(FOLDER, "modem.log"), "a")
NET, DEV = 0x0A400001, 0x0A400002          # 10.64.0.1, 10.64.0.2


def log(*a):
    LOG.write("%.1f %s\n" % (time.time(), " ".join(str(x) for x in a)))
    LOG.flush()


def listen(port):
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", port))
    s.listen(1)
    return s


# ---------------------------------------------------------------- PPP helpers
def fcs16(data):
    f = 0xFFFF
    for b in data:
        f ^= b
        for _ in range(8):
            f = (f >> 1) ^ 0x8408 if f & 1 else f >> 1
    return f


def ppp_frame(proto, payload):
    raw = bytes([0xFF, 0x03]) + struct.pack(">H", proto) + payload
    f = (~fcs16(raw)) & 0xFFFF
    raw += bytes([f & 255, f >> 8])
    out = bytearray([0x7E])
    for b in raw:
        if b < 0x20 or b in (0x7E, 0x7D):
            out += bytes([0x7D, b ^ 0x20])
        else:
            out.append(b)
    out.append(0x7E)
    return bytes(out)


def csum(data):
    if len(data) % 2:
        data += b"\0"
    s = sum(struct.unpack("!%dH" % (len(data) // 2), data))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return (~s) & 0xFFFF


def ip_packet(src, dst, proto, payload):
    h = struct.pack("!BBHHHBBHII", 0x45, 0, 20 + len(payload), 0, 0x4000, 64, proto, 0, src, dst)
    h = h[:10] + struct.pack("!H", csum(h)) + h[12:]
    return h + payload


def udp_packet(src, sport, dst, dport, data):
    u = struct.pack("!HHHH", sport, dport, 8 + len(data), 0) + data
    pseudo = struct.pack("!IIBBH", src, dst, 0, 17, len(u))
    c = csum(pseudo + u) or 0xFFFF
    u = u[:6] + struct.pack("!H", c) + u[8:]
    return ip_packet(src, dst, 17, u)


# ---------------------------------------------------------------- the data port
class Data:
    def __init__(self, conn):
        self.c = conn
        self.ppp = False
        self.buf = bytearray()
        self.lcp_done_us = self.lcp_done_them = False
        self.ip_up = False
        self.id = 1
        self.front = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.front.bind(("127.0.0.1", 4465))
        self.clients = {}                              # fake source port -> Mac address
        self.out = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        threading.Thread(target=self.front_loop, daemon=True).start()

    def send(self, proto, payload):
        self.c.sendall(ppp_frame(proto, payload))

    def front_loop(self):                              # the Mac -> the device's control line
        while True:
            data, addr = self.front.recvfrom(2000)
            if not self.ip_up:
                continue
            sport = 40000 + addr[1] % 20000
            self.clients[sport] = addr
            self.send(0x0021, udp_packet(NET, sport, DEV, 4455, data))

    def at_line(self, line):
        if line.upper().startswith("AT+CGDCONT"):
            log("data: APN set:", line)
        if line.upper().startswith("ATD"):
            self.c.sendall(b"\r\nCONNECT 150000000\r\n")
            self.ppp = True
            log("data: CONNECT, PPP starts")
            threading.Thread(target=self.lcp_until_acked, daemon=True).start()
        else:
            self.c.sendall(b"\r\nOK\r\n")

    def lcp_until_acked(self):                         # like a real network: ask again every 3 s
        while not self.lcp_done_us:
            self.send(0xC021, bytes([1, self.next_id(), 0, 14, 5, 6]) + b"\x12\x34\x56\x78" + bytes([3, 4, 0xC0, 0x23]))
            time.sleep(3)

    def next_id(self):
        self.id = (self.id + 1) & 255
        return self.id

    def feed(self, data):
        if not self.ppp:
            self.buf += data
            while b"\r" in self.buf:
                line, _, rest = bytes(self.buf).partition(b"\r")
                self.buf = bytearray(rest)
                line = line.decode(errors="replace").strip()
                if line:
                    self.at_line(line)
            return
        if os.environ.get("FAKE_MODEM_DEBUG"):
            log("data: got %d bytes %s" % (len(data), data[:24].hex()))
        for b in data:
            if b == 0x7E:
                if len(self.buf) >= 4:
                    self.frame(bytes(self.buf))
                self.buf = bytearray()
                self.esc = False
            elif b == 0x7D:
                self.esc = True
            else:
                if getattr(self, "esc", False):
                    b ^= 0x20
                    self.esc = False
                self.buf.append(b)

    def frame(self, f):
        if fcs16(f) != 0xF0B8:
            log("data: bad frame")
            return
        f = f[:-2]
        if f[:2] == b"\xff\x03":
            f = f[2:]
        proto, m = struct.unpack(">H", f[:2])[0], f[2:]
        if proto == 0xC021:
            code = m[0]
            if code == 1:
                self.send(proto, bytes([2]) + m[1:])
                self.lcp_done_them = True
            elif code == 2:
                self.lcp_done_us = True
            elif code == 9:
                self.send(proto, bytes([10]) + m[1:4] + b"\x12\x34\x56\x78")
            elif code == 5:
                self.send(proto, bytes([6]) + m[1:4])
            if code in (1, 2) and self.lcp_done_us and self.lcp_done_them:
                log("data: LCP open")
        elif proto == 0xC023 and m[0] == 1:
            # the sign-in: FAKE_APN_USER / FAKE_APN_PASSWORD pretend a private APN that wants one
            ul = m[4]; user = m[5:5 + ul].decode(errors="replace")
            pl = m[5 + ul]; pw = m[6 + ul:6 + ul + pl].decode(errors="replace")
            want = (os.environ.get("FAKE_APN_USER", ""), os.environ.get("FAKE_APN_PASSWORD", ""))
            if want != ("", "") and (user, pw) != want:
                self.send(proto, bytes([3, m[1], 0, 5, 0]))
                log("data: PAP refused (user %r)" % user)
                return
            self.send(proto, bytes([2, m[1], 0, 5, 0]))
            log("data: PAP ok (user %r)" % user)
            self.send(0x8021, bytes([1, self.next_id(), 0, 10, 3, 6]) + struct.pack("!I", NET))
        elif proto == 0x8021:
            code = m[0]
            if code == 1:
                opts, i, want = m[4:], 0, {}
                while i + 1 < len(opts) and opts[i + 1] >= 2:
                    want[opts[i]] = opts[i + 2:i + opts[i + 1]]
                    i += opts[i + 1]
                good = {3: struct.pack("!I", DEV), 129: struct.pack("!I", NET), 131: struct.pack("!I", NET)}
                nak = b"".join(bytes([k, 6]) + good[k] for k in want if k in good and want[k] != good[k])
                if nak:
                    self.send(proto, bytes([3, m[1], 0, 4 + len(nak)]) + nak)
                else:
                    self.send(proto, bytes([2]) + m[1:])
                    if not self.ip_up:
                        self.ip_up = True
                        log("data: IPCP open, the device has 10.64.0.2")
        elif proto == 0x0021:
            self.ip(m)
        elif proto != 0x8021:
            log("data: proto %04x ignored" % proto)

    def ip(self, p):
        if len(p) < 20:
            return
        hl = (p[0] & 15) * 4
        proto, src, dst = p[9], struct.unpack("!I", p[12:16])[0], struct.unpack("!I", p[16:20])[0]
        body = p[hl:]
        if proto == 1 and body[0] == 8 and dst == NET:        # ping to the network
            reply = bytes([0, 0, 0, 0]) + body[4:]
            reply = reply[:2] + struct.pack("!H", csum(reply)) + reply[4:]
            self.send(0x0021, ip_packet(NET, src, 1, reply))
            log("data: ping answered")
        elif proto == 17 and dst == NET:
            sport, dport, ln = struct.unpack("!HHH", body[:6])
            data = body[8:ln]
            if dport in self.clients:
                self.front.sendto(data, self.clients[dport])
            else:
                self.out.sendto(data, ("127.0.0.1", dport))
                log("data: UDP to port %d passed on" % dport)


# ---------------------------------------------------------------- the AT port
class At:
    def __init__(self, conn):
        self.c = conn
        self.echo = True
        self.buf = b""
        self.sms = {}
        self.next_idx = 1
        self.writing = None

    def say(self, text):
        self.c.sendall(("\r\n" + text + "\r\n").encode())

    def ok(self, *lines):
        for l in lines:
            self.say(l)
        self.say("OK")

    def inject(self):
        d = os.path.join(FOLDER, "inject")
        for name in sorted(os.listdir(d)):
            p = os.path.join(d, name)
            number, _, text = open(p).read().partition("\n")
            os.remove(p)
            idx = self.next_idx
            self.next_idx += 1
            self.sms[idx] = (number.strip(), text)
            log("sms in", idx, number.strip(), text[:40])
            self.say('+CMTI: "SM",%d' % idx)

    def feed(self, data):
        self.buf += data
        while True:
            if self.writing is not None:
                if b"\x1a" not in self.buf:
                    return
                text, _, self.buf = self.buf.partition(b"\x1a")
                open(os.path.join(FOLDER, "sent.txt"), "a").write("%s\t%s\n" % (self.writing, text.decode(errors="replace")))
                log("sms out", self.writing, text[:60])
                self.writing = None
                self.ok("+CMGS: %d" % self.next_idx)
                continue
            if b"\r" not in self.buf:
                return
            line, _, self.buf = self.buf.partition(b"\r")
            line = line.decode(errors="replace").strip()
            if self.echo and line:
                self.c.sendall((line + "\r").encode())
            if line:
                self.cmd(line)

    def cmd(self, l):
        u = l.upper()
        if u == "ATE0":
            self.echo = False
            self.ok()
        elif u == "ATI":
            self.ok("Pretend LTE Modem", "Revision: TEST-1")
        elif u == "AT+CPIN?":
            self.ok("+CPIN: READY")
        elif u == "AT+CSQ":
            self.ok("+CSQ: 21,99")
        elif u == "AT+COPS?":
            self.ok('+COPS: 0,0,"TestNet",7')
        elif u == "AT+CEREG?":
            self.ok("+CEREG: 0,1")
        elif u == "AT+CREG?":
            self.ok("+CREG: 0,1")
        elif u.startswith("AT+CMGR="):
            idx = int(u[8:])
            if idx in self.sms:
                n, t = self.sms[idx]
                self.ok('+CMGR: "REC UNREAD","%s",,"24/12/13,10:00:00+04"' % n, t)
            else:
                self.say("+CMS ERROR: 321")
        elif u.startswith("AT+CMGD="):
            self.sms.pop(int(u[8:]), None)
            self.ok()
        elif u.startswith("AT+CMGL"):
            self.ok(*['+CMGL: %d,"REC UNREAD","%s",,"24/12/13"\r\n%s' % (i, n, t) for i, (n, t) in self.sms.items()])
        elif u.startswith("AT+CGDCONT"):
            log("at: APN set:", l)
            self.ok()
        elif u.startswith("AT+CMGS="):
            self.writing = l.split('"')[1]
            self.c.sendall(b"\r\n> ")
        else:
            self.ok()


def serve(port, kind):
    s = listen(port)
    conn, _ = s.accept()
    log("connected", kind)
    h = kind(conn)
    conn.setblocking(False)
    while True:
        if kind is At:
            h.inject()
        r, _, _ = select.select([conn], [], [], 0.3)
        if r:
            data = conn.recv(4096)
            if not data:
                log("closed", kind)
                return
            h.feed(data)


threading.Thread(target=serve, args=(5602, At), daemon=True).start()
threading.Thread(target=serve, args=(5603, Data), daemon=True).start()
log("ready")
while True:
    time.sleep(1)
