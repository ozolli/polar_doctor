#!/usr/bin/env python3
"""test_server.py — essais du serveur en marche (Linux, ~2 min) : réglages conservés, client lent,
source live muette, échec d'écriture. Lancer : make test-web"""
import json, os, shutil, socket, sqlite3, subprocess, sys, tempfile, threading, time, urllib.error, urllib.parse, urllib.request

BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./polar_doctor_web")
TMP = tempfile.mkdtemp(prefix="pd_web_")
BOAT = os.path.join(TMP, "boat")
ENV = {k: v for k, v in os.environ.items() if "WEB_" not in k and k != "POLAR_DOCTOR_BOAT"}
ENV.update(HOME=TMP, XDG_CONFIG_HOME=os.path.join(TMP, "cfg"))
fails = 0


def check(ok, what):
    global fails
    print(("ok    " if ok else "ÉCHEC ") + what, flush=True)
    fails += not ok


def free_port(kind=socket.SOCK_STREAM):
    with socket.socket(type=kind) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


PORT = free_port()


def start():
    p = subprocess.Popen([BIN, BOAT, "--port", str(PORT)], env=ENV, stderr=subprocess.DEVNULL)
    for _ in range(50):
        try:
            socket.create_connection(("127.0.0.1", PORT), 1).close()
            return p
        except OSError:
            time.sleep(0.1)
    sys.exit("serveur non démarré")


def get(url, timeout=20, body=None):
    try:
        return json.load(urllib.request.urlopen(f"http://127.0.0.1:{PORT}{url}", body, timeout))
    except urllib.error.HTTPError as e:
        return json.load(e)


def feed(conn, seconds):
    for _ in range(seconds):
        conn.sendall(b"$IIMWV,090.0,T,8.0,N,A\r\n$IIVHW,,T,,M,6.0,N,,K\r\n")
        time.sleep(1)


os.mkdir(BOAT)
with open(os.path.join(BOAT, "a.pol"), "w") as f:
    f.write("TWA\\TWS;0;6;8;10\n0;0;0;0;0\n90;0;5;6;7\n120;0;5;6;7\n")
srv = start()
try:
    # Percentile et durée minimale : conservés après un redémarrage
    get("/api/percentile?p=75"); get("/api/mincell?s=120")
    srv.terminate(); srv.wait(); srv = start()
    got = (get("/api/percentile")["p"], get("/api/mincell")["s"])
    check(got == (75, 120), f"réglages après redémarrage : {got}")

    # Source live et bouton Moteur conservés, voilure redemandée
    udp = str(free_port(socket.SOCK_DGRAM))
    get("/api/live/start?src=udp&addr=" + udp); get("/api/live/moteur?on=1"); get("/api/live/state?main=GV&head=J1&sea=Calme")
    srv.terminate(); srv.wait(); srv = start()
    d = get("/api/live")
    check((d["on"], d["src"], d.get("addr"), d["moteur"], d.get("main")) == (False, 2, udp, True, ""),
          f"live après redémarrage : source {d['src']} {d.get('addr')}, moteur {d['moteur']}, voilure {d.get('main')!r}")
    got = (get("/api/percentile")["p"], get("/api/mincell")["s"])
    check(got == (75, 120), f"percentile et durée toujours là : {got}")
    get("/api/live/moteur?on=0")

    # Client au compte-gouttes : les autres requêtes passent en moins de 8 s
    slow, stop = socket.create_connection(("127.0.0.1", PORT)), threading.Event()

    def drip():
        for c in b"GET /api/boat HTTP/1.1\r\nX: " + b"a" * 60:
            if stop.wait(0.5):
                return
            try:
                slow.send(bytes([c]))
            except OSError:
                return

    th = threading.Thread(target=drip); th.start(); time.sleep(1.2)
    t = time.time()
    try:
        get("/api/boat", 15)
    except OSError:
        pass
    check(time.time() - t < 8, f"requête servie en {time.time() - t:.1f} s malgré un client lent")
    stop.set(); th.join(); slow.close()

    # Source TCP muette, connexion toujours ouverte
    src = socket.create_server(("127.0.0.1", 0))
    live = f"/api/live/start?src=tcp&addr=127.0.0.1:{src.getsockname()[1]}"
    get(live); conn = src.accept()[0]
    feed(conn, 3)
    d = get("/api/live")
    check(d.get("silent") == 0 and d["cur"] is not None, "source active : pas d'alerte, point courant")
    time.sleep(12)
    d = get("/api/live")
    check(d["on"] and d.get("silent", 0) >= 10 and d["cur"] is None, f"source muette signalée : {d.get('silent')} s, point {d['cur']}")

    # Écriture impossible à l'arrêt : la capture n'est ni perdue ni effacée par Démarrer
    feed(conn, 75)
    d = get("/api/live")
    count = d["count"]
    check(count > 0 and not d.get("silent"), f"source revenue : {count} points")
    os.rename(BOAT, BOAT + "_x")
    d = get("/api/live/stop")
    check(not d["on"] and "impossible" in d["err"], "échec d'écriture signalé")
    d = get(live)
    check(not d["on"] and d["count"] == count, f"Démarrer refusé tant que l'écriture échoue ({d['count']} points)")
    os.rename(BOAT + "_x", BOAT)
    d = get(live)
    pols = [f for f in os.listdir(BOAT) if f.startswith("live_")]
    check(d["on"] and d["count"] == 0 and len(pols) == 1, f"dossier revenu : capture écrite {pols}, nouvelle capture lancée")

    # Polaire retirée de la configuration alors que ses mesures ne peuvent pas être écrites (VDR à une
    # ligne par minute : chaque ligne donne un point)
    get("/api/live/stop"); conn.close()
    b2, cfg = os.path.join(TMP, "b2"), "[boat]\nname = b2\n\n[polars]\na = mains: *\nb = mains: *\n"
    os.mkdir(b2)
    with open(os.path.join(b2, "boat.cfg"), "w") as f:
        f.write(cfg)
    get("/api/open?folder=" + urllib.parse.quote(b2))
    vdr = os.path.join(TMP, "v.db")
    db = sqlite3.connect(vdr)
    db.execute("create table VDR(TIME INTEGER primary key, SOG FLOAT, TWS FLOAT, TWA FLOAT, STW FLOAT, COMMENT TEXT)")
    db.executemany("insert into VDR values(?,6,8,90,6,'')", [(60 * i,) for i in range(1, 7)]); db.commit()
    get("/api/live/start?src=vdr&addr=" + urllib.parse.quote(vdr))
    db.executemany("insert into VDR values(?,6,8,90,6,'')", [(60 * i,) for i in range(7, 15)]); db.commit()
    time.sleep(3)
    os.makedirs(os.path.join(b2, "a.pol", "x"))                # a.pol : dossier, donc impossible à écrire
    d, less = get("/api/live/stop"), cfg.replace("a = mains: *\n", "").encode()
    check(d["count"] == 8 and "gardée" in d["err"], f"polaire impossible à écrire : {d['count']} points, {d['err']}")
    r = get("/api/config", body=less)
    names = [p["name"] for p in get("/api/config")["polars"]]
    check(r.get("err") == "unsaved" and names == ["a", "b"], f"retrait refusé, configuration inchangée : {r} {names}")
    shutil.rmtree(os.path.join(b2, "a.pol"))
    r = get("/api/config", body=less)
    with open(os.path.join(b2, "a.pol")) as f:
        check(r.get("ok") and "6.0" in f.read(), "écriture revenue : mesures écrites, polaire retirée")

    # Autre bateau ouvert alors que l'écriture échoue : capture abandonnée, et annoncée comme telle
    get("/api/live/start?src=vdr&addr=" + urllib.parse.quote(vdr))
    db.executemany("insert into VDR values(?,6,8,90,6,'')", [(60 * i,) for i in range(15, 20)]); db.commit()
    time.sleep(3)
    os.remove(os.path.join(b2, "b.pol")); os.makedirs(os.path.join(b2, "b.pol", "x"))
    get("/api/open?folder=" + urllib.parse.quote(BOAT))
    d = get("/api/live")
    check(d["count"] == 0 and "perdues" in d["err"] and "gardée" not in d["err"], f"bateau quitté : {d['err']}")
finally:
    srv.terminate(); srv.wait()
    shutil.rmtree(TMP, ignore_errors=True)
print(f"{fails} ÉCHEC(S)" if fails else "OK : tous les tests passent")
sys.exit(fails != 0)
