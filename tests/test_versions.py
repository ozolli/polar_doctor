#!/usr/bin/env python3
"""test_versions.py — essais du serveur en marche (Linux, ~5 s) : copies avant réécriture, retour en
arrière, polaires ajoutées ou retirées, choix de la destination d'un import. Lancer : make test-web"""
import json, os, shutil, socket, subprocess, sys, tempfile, time, urllib.error, urllib.parse, urllib.request

BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./polar_doctor_web")
TMP = tempfile.mkdtemp(prefix="pd_ver_")
BOAT = os.path.join(TMP, "boat")
VERS = os.path.join(BOAT, "versions")
ENV = {k: v for k, v in os.environ.items() if "WEB_" not in k and k != "POLAR_DOCTOR_BOAT"}
ENV.update(HOME=TMP, XDG_CONFIG_HOME=os.path.join(TMP, "cfg"))
fails = 0


def check(ok, what):
    global fails
    print(("ok    " if ok else "ÉCHEC ") + what, flush=True)
    fails += not ok


with socket.socket() as s:
    s.bind(("127.0.0.1", 0))
    PORT = s.getsockname()[1]


def call(url, body=None, **q):
    """(code HTTP, JSON). body : str -> POST."""
    if q:
        url += ("&" if "?" in url else "?") + urllib.parse.urlencode(q)
    data = body.encode() if body is not None else None
    try:
        r = urllib.request.urlopen(f"http://127.0.0.1:{PORT}{url}", data, 20)
        return r.status, json.load(r)
    except urllib.error.HTTPError as e:
        return e.code, json.load(e)


def path(n):
    return os.path.join(BOAT, n + ".pol")


def read(p):
    with open(p, "rb") as f:
        return f.read()


def write(p, t):
    with open(p, "w") as f:
        f.write(t)


def names():
    return call("/api/boat")[1]["polars"]


A = "TWA\\TWS;0;6;8;10\n0;0;0;0;0\n90;0;5;6;7\n120;0;5;6;7\n"
B = A.replace("90;0;5;6;7", "90;0;5.5;6.5;7.5")
NMEA = os.path.join(TMP, "nav.nmea")
with open(NMEA, "w") as f:                       # 10 min à 100° de 8 nd de vent, 6,2 nd
    for i in range(600):
        for s in (f"GPRMC,{100000 + i // 60 * 100 + i % 60:06d},A,4700.0,N,00300.0,W,6.2,090.0,010126,,",
                  "IIMWV,100.0,T,8.0,N,A", "IIVHW,,T,,M,6.2,N,,K"):
            c = 0
            for ch in s:
                c ^= ord(ch)
            f.write(f"${s}*{c:02X}\r\n")
write(os.path.join(TMP, "vide.nmea"), "$IIVHW,,T,,M,6.0,N,,K\n")

os.mkdir(BOAT)
write(path("a"), A)
write(path("spi"), A)
write(os.path.join(BOAT, "boat.cfg"), "[boat]\nname = Essai\n[mainsail]\nGV\n[headsails]\nSpi\n[polars]\n"
      "a = mains: * ; heads: * ; seas: *\nspi = mains: * ; heads: Spi ; seas: *\n")
srv = subprocess.Popen([BIN, BOAT, "--port", str(PORT)], env=ENV, stderr=subprocess.DEVNULL)
try:
    for _ in range(50):
        try:
            socket.create_connection(("127.0.0.1", PORT), 1).close()
            break
        except OSError:
            time.sleep(0.1)
    # Tableau : copie, puis retour octet pour octet, lui-même annulable
    st, d = call("/api/save", B, name="a")
    check(st == 200 and read(os.path.join(VERS, d["bak"])) == A.encode(), "enregistrement : version précédente copiée")
    st, r = call("/api/restore", "", id=d["bak"])
    check(st == 200 and read(path("a")) == A.encode(), "retour en arrière : fichier identique à l'original")
    st, r2 = call("/api/restore", "", id=r["bak"])
    check(st == 200 and call("/api/polar")[1]["bsp"][1][0] == 5.5, "retour en arrière annulé")
    V = call("/api/versions")[1]["versions"]
    check([v["why"] for v in V].count("save") == 1 and all(v["name"] == "a" for v in V), f"liste des versions : {len(V)}")
    for bad in ("../a.pol", "../boat__20260101_000000__save.pol", "a.pol", "absent__20260101_000000__save.pol", ""):
        st, r = call("/api/restore", "", id=bad)
        check(st == 400, f"version refusée : {bad!r} ({r.get('err')})")
    check(call("/api/restore?id=" + urllib.parse.quote(d["bak"]))[0] in (404, 405), "retour en arrière en GET refusé")

    # Copie impossible : on ne réécrit pas
    os.chmod(VERS, 0o500)
    before = read(path("a"))
    st, r = call("/api/save", A, name="a")
    check(os.geteuid() == 0 or (st == 500 and r["err"] == "backup" and read(path("a")) == before), "copie impossible : polaire intacte")
    os.chmod(VERS, 0o755)

    # Ajouter une polaire
    st, r = call("/api/addpolar", A, name="VPP")
    check(st == 200 and "VPP" in names(), "polaire ajoutée")
    check(call("/api/addpolar", A, name="vpp")[0] == 409, "nom déjà pris refusé")
    check(call("/api/addpolar", A, name="../x")[1]["err"] == "name", "nom impossible refusé")
    st, r = call("/api/addpolar", "# titre\n\nun texte; quelconque\n", name="texte")
    check(st == 400 and "texte" not in names() and not os.path.exists(path("texte")), "fichier qui n'est pas une polaire refusé")

    # Retirer, puis remettre
    st, r = call("/api/retire", "", name="VPP")
    gone = "VPP" not in names() and not os.path.exists(path("VPP"))
    st2, _ = call("/api/restore", "", id=r["bak"])
    check(st == 200 and gone and st2 == 200 and "VPP" in names(), "polaire retirée puis remise")
    check(call("/api/retire", "", name="absente")[0] == 400, "retrait d'une polaire absente refusé")

    # La page parle d'un autre bateau (ouvert depuis par un autre appareil) : rien n'est écrit
    cfg0, a1 = read(os.path.join(BOAT, "boat.cfg")), read(path("a"))
    ailleurs = urllib.parse.quote(os.path.join(TMP, "autre"))
    st, r = call(f"/api/config?dir={ailleurs}", "[boat]\nname = X\n")
    st2, r2 = call(f"/api/retire?name=a&dir={ailleurs}", "")
    check(st == st2 == 409 and r["err"] == r2["err"] == "otherboat" and read(os.path.join(BOAT, "boat.cfg")) == cfg0
          and read(path("a")) == a1, "écriture pour un autre bateau refusée")
    st, r = call(f"/api/config?dir={urllib.parse.quote(BOAT)}", cfg0.decode())
    check(r["ok"], "écriture pour le bateau ouvert acceptée")
    st, r = call("/api/curve?tws=8&name=a"); st, r2 = call("/api/curve?tws=8&name=inconnue")
    check(len(r["pts"]) > 1 and not r2["pts"], "courbe demandée par le nom de la polaire")

    # Import : une seule polaire
    call("/api/percentile?p=90"); call("/api/mincell?s=60")
    a0, s0 = read(path("a")), read(path("spi"))
    st, r = call("/api/import?mode=one&name=spi", NMEA)
    check(st == 200 and [p["name"] for p in r["polars"]] == ["spi"] and read(path("a")) == a0 and read(path("spi")) != s0,
          "import dans une seule polaire, malgré ses critères de voiles")
    call("/api/restore", "", id=r["polars"][0]["bak"])
    check(read(path("spi")) == s0, "import annulé : fichier identique")
    nv = len(os.listdir(VERS))
    st, r = call("/api/import?mode=one&name=a", os.path.join(TMP, "vide.nmea"))
    check(not r["ok"] and r["files"] == 1 and read(path("a")) == a0 and len(os.listdir(VERS)) == nv, "import sans mesure : rien n'est réécrit")
    # Selon les voiles : un journal NMEA ne va que dans la polaire sans critère
    st, r = call("/api/import?mode=boat", NMEA)
    check(st == 200 and r["routed"] and [p["name"] for p in r["polars"]] == ["a"] and read(path("spi")) == s0, "import selon les voiles")
    call("/api/restore", "", id=r["polars"][0]["bak"])
    a0 = read(path("a"))
    # … ou selon les voiles indiquées, les mêmes pour tout le fichier
    st, r = call("/api/import?mode=boat&head=Spi", NMEA)
    check(st == 200 and sorted(p["name"] for p in r["polars"]) == ["a", "spi"], "import avec les voiles indiquées")
    last = call("/api/boat")[1]["last"]
    check(last["why"] == "import" and sorted((p["name"], p["bak"]) for p in last["polars"]) == sorted((p["name"], p["bak"]) for p in r["polars"]),
          "dernier changement : les deux polaires de l'import")
    for p in last["polars"]:
        call("/api/restore?op=123", "", id=p["bak"])
    last = call("/api/boat")[1]["last"]
    check(read(path("a")) == a0 and read(path("spi")) == s0 and last["why"] == "restore" and len(last["polars"]) == 2,
          "import annulé : une seule opération pour les deux polaires")
    # Nouvelle polaire
    st, r = call("/api/import?mode=create", NMEA, name="Essai été")
    check(st == 200 and r["polars"][0]["bak"] == "" and "Essai été" in names(), "import dans une nouvelle polaire nommée")
    check(call("/api/boat")[1]["last"]["polars"] == [{"name": "Essai été", "bak": ""}], "dernier changement : polaire créée, sans version précédente")
    check(call("/api/import?mode=create", NMEA, name="Essai été")[0] == 409, "nom déjà pris refusé à l'import")
    check(call("/api/import?mode=one&name=absente", NMEA)[1].get("err") == "name", "import dans une polaire absente refusé")

    # Renommer : fichier, polaire prévue, versions précédentes et dernier changement suivent
    s1, nv = read(path("spi")), len([v for v in call("/api/versions")[1]["versions"] if v["name"] == "spi"])
    call("/api/import?mode=one&name=spi", NMEA)
    st, r = call("/api/rename?" + urllib.parse.urlencode({"name": "spi", "to": "Spi été"}), "")
    v = [x for x in call("/api/versions")[1]["versions"] if x["name"] == "Spi été"]
    check(st == 200 and "Spi été" in names() and "spi" not in names() and nv > 0 and len(v) == nv + 1, "polaire renommée avec ses versions")
    cfg = call("/api/config")[1]["polars"]
    check([(p["name"], p["heads"]) for p in cfg] == [("a", []), ("Spi été", ["Spi"])], "polaire prévue renommée, critères gardés")
    last = call("/api/boat")[1]["last"]["polars"]
    st, r = call("/api/restore", "", id=last[0]["bak"])
    check(last[0]["name"] == "Spi été" and st == 200 and read(path("Spi été")) == s1, "changement annulable après le renommage")
    check(call("/api/rename?name=a&to=VPP", "")[0] == 409 and call("/api/rename?name=a&to=../x", "")[0] == 400, "renommage : nom pris ou impossible refusé")
    with open(os.path.join(BOAT, "tard.pol"), "w") as f:            # arrivé depuis la dernière lecture du dossier
        f.write("intact")
    check(call("/api/rename?name=a&to=tard", "")[0] == 409 and open(os.path.join(BOAT, "tard.pol")).read() == "intact", "renommage : fichier inconnu non écrasé")
    os.remove(os.path.join(BOAT, "tard.pol"))

    # Causes d'un import sans résultat
    call("/api/mincell?s=600")
    check(call("/api/import?mode=boat", os.path.join(TMP, "vide.nmea"))[1]["err"] == "nodata", "import : aucune donnée utilisable")
    call("/api/mincell?s=60")

    # Live : une copie par capture, retrait refusé pendant la capture
    udp = socket.socket(type=socket.SOCK_DGRAM); udp.bind(("127.0.0.1", 0)); up = udp.getsockname()[1]; udp.close()
    st, r = call(f"/api/live/start?src=udp&addr={up}")
    if r.get("on"):
        check(call("/api/retire", "", name="a")[1]["err"] == "live", "retrait refusé pendant une capture")
        call("/api/live/stop")
    else:
        check(False, f"capture non lancée : {r}")
finally:
    srv.terminate(); srv.wait()
    shutil.rmtree(TMP, ignore_errors=True)
print("OK : tous les tests passent" if not fails else f"{fails} échec(s)")
sys.exit(fails > 0)
