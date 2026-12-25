#!/usr/bin/env python3
"""test_reconnect.py — source TCP ou série perdue puis revenue (Linux, ~80 s) : la capture continue, la page ne
gèle pas. Quatre serveurs en parallèle. Lancer : make test-web"""
import json, os, pty, shutil, socket, struct, subprocess, sys, tempfile, threading, time, urllib.request

BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./polar_doctor_web")
TMP = tempfile.mkdtemp(prefix="pd_tcp_")
ENV = {k: v for k, v in os.environ.items() if "WEB_" not in k and k != "POLAR_DOCTOR_BOAT"}
LINE = b"$IIMWV,090.0,T,8.0,N,A\r\n$IIVHW,,T,,M,6.0,N,,K\r\n"
fails = []


def check(ok, what):
    print(("ok    " if ok else "ÉCHEC ") + "reconnexion : " + what, flush=True)
    if not ok:
        fails.append(what)


class Server:
    def __init__(self, name):
        self.dir = os.path.join(TMP, name, "boat")
        os.makedirs(self.dir)
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        env = dict(ENV, HOME=os.path.join(TMP, name), XDG_CONFIG_HOME=os.path.join(TMP, name, "cfg"))
        self.p = subprocess.Popen([BIN, self.dir, "--port", str(self.port)], env=env, stderr=None if os.environ.get("VERBOSE") else subprocess.DEVNULL)
        time.sleep(1)
        if self.p.poll() is not None:
            raise RuntimeError(f"serveur non démarré, port {self.port}")
        self.src = socket.create_server(("127.0.0.1", 0), backlog=1)
        self.src.settimeout(45)
        self.addr = self.src.getsockname()
        self.get(f"/api/live/start?src=tcp&addr=127.0.0.1:{self.addr[1]}")
        self.conn = self.src.accept()[0]

    def get(self, url):
        return json.load(urllib.request.urlopen(f"http://127.0.0.1:{self.port}{url}", timeout=20))

    def feed(self, seconds):
        for _ in range(seconds):
            self.conn.sendall(LINE)
            time.sleep(1)


def closed(s):
    """Passerelle redémarrée : connexion fermée, port fermé, puis de retour."""
    s.feed(65)
    count = s.get("/api/live")["count"]
    s.src.close(); s.conn.close(); time.sleep(2)
    d = s.get("/api/live")
    pols = [f for f in os.listdir(s.dir) if f.endswith(".pol")]
    check(d["on"] and d.get("down") is not None and count > 0 and d["count"] == count and len(pols) == 1,
          f"source fermée : capture en cours, {d['count']} points gardés, enregistrés dans {pols}")
    s.src = socket.create_server(s.addr); s.src.settimeout(15)
    s.conn = s.src.accept()[0]
    s.feed(2)
    d = s.get("/api/live")
    check(d["on"] and d.get("down") is None and d["cur"] and d["count"] == count, "source revenue : capture reprise seule")
    s.conn.close(); time.sleep(1.5)
    d = s.get("/api/live/stop"); time.sleep(6)
    check(not d["on"] and not s.get("/api/live")["on"], "Arrêter pendant la reconnexion : arrêté pour de bon")


def silent(s):
    """Passerelle coupée net (connexion ouverte mais morte), puis injoignable (SYN sans réponse)."""
    s.feed(2)
    t = time.time(); old = s.conn
    s.conn = s.src.accept()[0]
    check(25 < time.time() - t < 40, f"source muette : nouvelle connexion après {time.time() - t:.0f} s")
    fill = []
    for _ in range(4):                                   # file d'attente pleine : connect() reste sans réponse
        c = socket.socket(); c.setblocking(False); c.connect_ex(s.addr); fill.append(c)
    s.conn.close(); old.close()
    worst, end, down = 0, time.time() + 12, False
    while time.time() < end:
        t = time.time(); down = s.get("/api/live").get("down") is not None
        worst = max(worst, time.time() - t); time.sleep(0.1)
    check(down and worst < 0.5, f"source injoignable : page servie en {worst * 1000:.0f} ms au pire")
    for c in fill:
        c.close()


def refused(s):
    """Passerelle qui accepte puis referme aussitôt (trop de clients) : pas de rappel en rafale."""
    n, end = 0, time.time() + 13
    s.conn.close(); s.src.settimeout(1)
    while time.time() < end:
        s.get("/api/live")
        try:
            s.src.accept()[0].close(); n += 1
        except TimeoutError:
            pass
    check(1 <= n <= 4, f"passerelle qui referme aussitôt : {n} essais en 13 s")


def frame(pgn, data):
    """Message Actisense 0x93 : DLE STX, contenu à DLE doublés, somme nulle, DLE ETX."""
    b = bytes([0x93, 11 + len(data), 2]) + pgn.to_bytes(3, "little") + bytes([255, 1, 0, 0, 0, 0, len(data)]) + data
    b += bytes([-sum(b) & 0xFF])
    return b"\x10\x02" + b.replace(b"\x10", b"\x10\x10") + b"\x10\x03"


def serial(s):
    """Adaptateur série (pseudo-terminal derrière un lien, comme /dev/serial/by-id) débranché puis rebranché."""
    port = os.path.join(TMP, "ngx")
    data = frame(130306, struct.pack("<BHHBH", 0, 412, 15708, 0xFC, 0xFFFF)) + frame(128259, struct.pack("<BHHBH", 0, 309, 0xFFFF, 0xFF, 0xFFFF))

    def plug():
        master, slave = pty.openpty()
        os.symlink(os.ttyname(slave), port)
        return master, slave

    def feed(master):
        for _ in range(3):
            os.write(master, data)
            time.sleep(1)
        return s.get("/api/live")

    master, slave = plug()
    s.get("/api/live/start?src=ngx&addr=" + port); os.close(slave)
    d = feed(master)
    check(d["on"] and d["src"] == 4 and d["cur"] == [90.0, 6.01, 8.0], f"port série lu : {d['cur']} {d['err']}")
    os.remove(port); os.close(master); time.sleep(7)     # au moins un essai pendant l'absence
    d = s.get("/api/live")
    check(d["on"] and d.get("down") is not None and not d["err"], f"adaptateur débranché : capture en cours, perdu depuis {d.get('down')} s")
    master, slave = plug(); time.sleep(6.5); os.close(slave)
    os.set_blocking(master, False)
    hello = os.read(master, 100)
    d = feed(master)
    check(d["on"] and d.get("down") is None and d["cur"] and hello.startswith(b"\x10\x02\xa1"), f"adaptateur rebranché : capture reprise seule, {d['cur']}")
    os.close(master)


def run(name, test):
    s = None
    try:
        s = Server(name)
        test(s)
    except Exception as e:
        check(False, f"{name} : {e!r}")
        if s:                                            # de quoi comprendre un échec rare
            print("  serveur", s.port, "code de sortie", s.p.poll(), "source", s.addr, flush=True)
            if s.p.poll() is None:
                d = s.get("/api/live")
                print("  état", {k: d.get(k) for k in ("on", "src", "addr", "down", "silent", "err", "count")}, flush=True)
    finally:
        if s:
            s.p.terminate(); s.p.wait()


th = [threading.Thread(target=run, args=a) for a in (("closed", closed), ("silent", silent), ("refused", refused), ("serial", serial))]
for t in th: t.start()
for t in th: t.join()
shutil.rmtree(TMP, ignore_errors=True)
print(f"reconnexion : {len(fails)} ÉCHEC(S)" if fails else "OK : reconnexion TCP")
sys.exit(bool(fails))
