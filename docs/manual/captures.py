#!/usr/bin/env python3
"""captures.py — refait toutes les captures d'écran des manuels, sans toucher à vos bateaux.
   Usage : python3 docs/manual/captures.py            (depuis la racine du dépôt, ~2 min ;
   --sans-mer : ~40 s, garde les images de la page d'enregistrement)
   Demande geckodriver et Firefox. Lance ses propres serveurs, sur des ports libres et un bateau de
   démonstration temporaire ; écrit docs/manual/img/*.png et docs/screenshot.png."""
import base64, json, math, os, shutil, socket, sqlite3, subprocess, sys, tempfile, threading, time, urllib.error, urllib.request

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
IMG = os.path.join(ROOT, "docs", "manual", "img")
TMP = tempfile.mkdtemp(prefix="pd_shots_")
PROCS = []


def port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def wait_port(p):
    for _ in range(100):
        try:
            return socket.create_connection(("127.0.0.1", p), 1).close()
        except OSError:
            time.sleep(0.1)
    sys.exit(f"rien n'écoute sur le port {p}")


class Browser:
    """Client WebDriver minimal : une fenêtre Firefox sans interface."""
    def __init__(self, w, h):
        p = port()
        PROCS.append(subprocess.Popen(["geckodriver", "--port", str(p), "--websocket-port", str(port())],
                                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        wait_port(p)
        self.base = f"http://127.0.0.1:{p}/session"
        caps = {"alwaysMatch": {"browserName": "firefox", "moz:firefoxOptions": {"args": ["-headless"]}}}
        self.base += "/" + self.rq("POST", "", {"capabilities": caps})["sessionId"]
        self.size(w, h)

    def rq(self, method, path, body=None):
        r = urllib.request.Request(self.base + path, json.dumps(body).encode() if body is not None else None,
                                   {"Content-Type": "application/json"}, method=method)
        try:
            return json.load(urllib.request.urlopen(r, timeout=60))["value"]
        except urllib.error.HTTPError as e:
            raise RuntimeError(e.read().decode()[:400])

    def go(self, url): self.rq("POST", "/url", {"url": url})
    def js(self, script, *args): return self.rq("POST", "/execute/sync", {"script": script, "args": list(args)})

    def size(self, w, h):                        # taille de la page, pas de la fenêtre
        self.rq("POST", "/window/rect", {"width": w, "height": h})
        iw, ih = self.js("return [innerWidth, innerHeight]")
        self.rq("POST", "/window/rect", {"width": 2 * w - iw, "height": 2 * h - ih})

    def shot(self, name, css=None):
        path = "/screenshot"
        if css:
            path = "/element/" + list(self.rq("POST", "/element", {"using": "css selector", "value": css}).values())[0] + path
        with open(os.path.join(IMG, name + ".png"), "wb") as f:
            f.write(base64.b64decode(self.rq("GET", path)))
        print("  ", name, flush=True)

    def quit(self): self.rq("DELETE", "")


def serve(name, boat, env=None):
    home = os.path.join(TMP, name)
    os.makedirs(home, exist_ok=True)
    e = {k: v for k, v in os.environ.items() if "WEB_" not in k and k != "POLAR_DOCTOR_BOAT"}
    e.update(HOME=home, XDG_CONFIG_HOME=os.path.join(home, "cfg"), **(env or {}))
    p = port()
    PROCS.append(subprocess.Popen([os.path.join(ROOT, "polar_doctor_web"), boat, "--port", str(p)], env=e,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    wait_port(p)
    return f"http://127.0.0.1:{p}/"


def demo_boat(name):
    d = os.path.join(TMP, name, "Bon Vent")
    os.makedirs(d)
    shutil.copy(os.path.join(ROOT, "docs/manual/demo-boat.cfg"), os.path.join(d, "boat.cfg"))
    for src, dst in (("figaro3", "Pres"), ("CM50", "Portant")):
        shutil.copy(os.path.join(ROOT, "Test", src + ".pol"), os.path.join(d, dst + ".pol"))
    return d


def feed(srv):
    """Instruments factices : vent réel et loch, une fois par seconde."""
    while True:
        c, _ = srv.accept()
        t0 = time.time()
        try:
            while True:
                t = time.time() - t0
                for s in (f"IIMWV,{104 + 5 * math.sin(t / 25):.1f},T,{12 + 0.8 * math.sin(t / 40):.1f},N,A",
                          f"IIVHW,,T,,M,{9.7 + 0.6 * math.sin(t / 17):.2f},N,,K"):
                    x = 0
                    for ch in s:
                        x ^= ord(ch)
                    c.sendall(f"${s}*{x:02X}\r\n".encode())
                time.sleep(1)
        except OSError:
            c.close()


def page(b, url, lang, view, wait=1.0):
    b.go(url + "favicon.svg")                    # même origine : réglages posés avant le chargement de la page
    b.js("localStorage.clear();localStorage.lang=arguments[0];localStorage.theme='light'", lang)
    b.go(url + "#" + view)
    time.sleep(wait)
    b.js("const p='" + TMP + "';document.querySelectorAll('#curboat span,#recents small').forEach(e=>{"
         "e.textContent=e.textContent.replace(new RegExp('^'+p+'/[^/]*'),'/home/marin/Bateaux');})")


def live_shots():
    srv = socket.create_server(("127.0.0.1", 0))
    threading.Thread(target=feed, args=(srv,), daemon=True).start()
    url = serve("live", demo_boat("live"))
    for q in (f"start?src=tcp&addr=127.0.0.1:{srv.getsockname()[1]}", "state?main=GV&head=Code0&sea=Belle"):
        urllib.request.urlopen(urllib.request.Request(url + "api/live/" + q)).read()
    b = Browser(1400, 960)
    time.sleep(85)                               # première mesure après une minute, puis une toutes les 10 s
    for lang in ("fr", "en"):
        page(b, url, lang, "live", 2.5)
        b.shot("live-" + lang)
    b.quit()


def still_shots():
    boat = demo_boat("still")
    url, login = serve("still", boat), serve("login", demo_boat("login"), {"WEB_AUTH": "demo:demo"})
    b = Browser(1400, 960)
    for lang in ("fr", "en"):
        page(b, url, lang, "polar"); b.shot("diagram-" + lang)
        page(b, url, lang, "polar/ang"); b.shot("vmg-" + lang)
        page(b, url, lang, "polar/tab")
        b.js("const e=document.querySelector('#dtable input[data-r=\"13\"][data-c=\"5\"]');e.value='10.9';"
             "e.dispatchEvent(new Event('input',{bubbles:true}));e.dispatchEvent(new Event('change',{bubbles:true}))")
        time.sleep(.3); b.shot("data-" + lang)
        page(b, url, lang, "import"); b.shot("import-" + lang, "#v-import")
        page(b, url, lang, "boat"); b.shot("boat-" + lang)
        b.shot("polars-" + lang, "#cfgform .pcard:last-of-type")
        page(b, url, lang, "polar"); b.js("document.querySelector('#bhelp').click()"); time.sleep(.3); b.shot("help-" + lang)
        page(b, login, lang, ""); b.shot("login-" + lang, "form")
    # Import d'une traversée annotée : la polaire Portant change, CM50 garde l'originale
    shutil.copy(os.path.join(ROOT, "Test/CM50.pol"), os.path.join(boat, "CM50.pol"))
    db = os.path.join(TMP, "traversee.db")
    shutil.copy(os.path.join(ROOT, "Test/Horta-SantaCruz.db"), db)
    with sqlite3.connect(db) as c:
        c.execute("UPDATE VDR SET COMMENT='GV Spi' WHERE rowid=(SELECT min(rowid) FROM VDR)")
    c.close()
    for i, lang in enumerate(("fr", "en")):
        page(b, url, lang, "import")
        b.js("document.querySelector('#imppathbox').open=true;const t=document.querySelector('#imppaths');t.value=arguments[0];"
             "t.dispatchEvent(new Event('input',{bubbles:true}));document.querySelector('#btnImport').click()", db)
        for _ in range(100):
            if b.js("return !!document.querySelector('#impundo')"):
                break
            time.sleep(.2)
        b.shot("result-" + lang, "#v-import")
        if i == 0:                               # l'anglais montre le même import, sur la même polaire de départ
            b.js("document.querySelector('#impundo').click()"); time.sleep(1.5)
    for lang in ("fr", "en"):
        page(b, url, lang, "home"); b.shot("home-" + lang)     # après l'import : le dernier changement est affiché
        for view, name in (("polar", "compare"), ("polar/tab", "comparedata")):
            page(b, url, lang, view)
            b.js("const s=document.querySelector('#polsel');if(s.value!=='Portant'){s.value='Portant';s.dispatchEvent(new Event('change'))}"); time.sleep(.6)
            b.js("const s=document.querySelector('#cmpsel');s.value='CM50';s.dispatchEvent(new Event('change'))"); time.sleep(.8)
            b.shot(name + "-" + lang)
            if view == "polar":
                b.js("const c=document.querySelector('#cv'),r=c.getBoundingClientRect(),R=Math.min(r.height/2-26,r.width-94),bx=44+Math.max(0,(r.width-94-R)*.4);c.dispatchEvent(new WheelEvent('wheel',{deltaY:-Math.log(5)/0.0015,"
                     "clientX:r.left+bx+R*.14,clientY:r.top+r.height/2-R*.2,bubbles:true,cancelable:true}))")
                time.sleep(.5); b.shot("zoom-" + lang, "#wrap")
        page(b, url, lang, "polar"); b.js("document.querySelector('#bver').click()"); time.sleep(.8); b.shot("versions-" + lang, ".dlg")
    b.quit()


try:
    os.makedirs(IMG, exist_ok=True)
    t = threading.Thread(target=live_shots if "--sans-mer" not in sys.argv else lambda: None); t.start()
    still_shots(); t.join()
    shutil.copy(os.path.join(IMG, "diagram-fr.png"), os.path.join(ROOT, "docs", "screenshot.png"))
finally:
    for p in reversed(PROCS):
        p.terminate(); p.wait()
    shutil.rmtree(TMP, ignore_errors=True)
