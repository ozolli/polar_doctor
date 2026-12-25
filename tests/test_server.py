#!/usr/bin/env python3
"""test_server.py — essais du serveur en marche (Linux, ~2 min) : réglages conservés, client lent,
source live muette, échec d'écriture. Lancer : make test-web"""
import json, os, shutil, socket, subprocess, sys, tempfile, threading, time, urllib.error, urllib.request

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


def free_port():
    with socket.socket() as s:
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


def get(url, timeout=20):
    try:
        return json.load(urllib.request.urlopen(f"http://127.0.0.1:{PORT}{url}", timeout=timeout))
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
finally:
    srv.terminate(); srv.wait()
    shutil.rmtree(TMP, ignore_errors=True)
print(f"{fails} ÉCHEC(S)" if fails else "OK : tous les tests passent")
sys.exit(fails != 0)
