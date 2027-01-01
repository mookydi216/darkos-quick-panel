"""The Spotify pages and the Mix page, against the server's own code with a pretend Spotify:  test_spotify.py AGENT_FOLDER
Run it with the server's Python. Nothing talks to Spotify; no sound is made."""
import io, json, os, subprocess, sys, tempfile, threading, time  # noqa: E401
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
HERE = Path(__file__).resolve().parent
T = Path(tempfile.mkdtemp()); (T / "config.toml").write_text('name = "t"\ntoken = "testtoken"\n')  # noqa: E702
for k, v in {"AGENT_CONFIG": "config.toml", "ACCESS": "access.json", "SECURITY": "security.json", "PROFILES": "profiles.json", "CLOUD": "cloud", "RETRO": "retro"}.items(): os.environ["HOMELAB_" + k] = str(T / v)
os.environ["HOMELAB_FILES_INDEX"] = "0"
sys.path[:0] = [sys.argv[1], str(HERE / "server")]
import server_app  # noqa: E402
server_app.ROUTE_MODULES += tuple(m for m in ("routes_kobo_spotify", "routes_retro_spotify") if m not in server_app.ROUTE_MODULES)
server_app.load_routes()
import routes_kobo_spotify as sp, test_kobo_spotify as tk  # noqa: E401,E402
from fastapi.testclient import TestClient  # noqa: E402
web = TestClient(server_app.app)
f = tk.FakeSpotify(); f.use(sp); sp.save_client("a1" * 16)  # noqa: E702
page = __import__("urllib.request").request.urlopen(sp.signin_url()).read().decode(); sp.finish(page.split("<a href='")[1].split("'")[0])  # noqa: E702
assert web.get("/v1/retro/spotify").status_code == 401


class Way(BaseHTTPRequestHandler):       # the encrypted way in between is the Retro app's own and not tested here
    def do(self):
        b = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        r = web.request(self.command, self.path, content=b, headers={"authorization": "Bearer testtoken", "content-type": "application/json"})
        self.send_response(r.status_code); self.send_header("Content-Type", r.headers["content-type"]); self.send_header("Content-Length", str(len(r.content))); self.end_headers(); self.wfile.write(r.content)  # noqa: E702
    do_GET = do_POST = do
    def log_message(self, *a): pass  # noqa: E301,E704


h = ThreadingHTTPServer(("127.0.0.1", 0), Way); threading.Thread(target=h.serve_forever, daemon=True).start()  # noqa: E702
for d in ("home", "shm", "retro", "music", "bin"): (T / d).mkdir(exist_ok=True)  # noqa: E701
(T / "retro/retro-sync-client.py").write_text(f'''
import json, urllib.request, urllib.error
class State: pass
def first_working_server(s): return "http://127.0.0.1:{h.server_port}"
def call(s, b, m, p, body=b""):
    try: r = urllib.request.urlopen(urllib.request.Request(b + p, data=body or None, method=m, headers={{"Content-Type": "application/json"}}))
    except urllib.error.HTTPError as e: e.homelab = json.loads(e.read())["detail"]; raise
    d = r.read(); return json.loads(d) if "json" in r.headers["content-type"] else d
''')
(T / "qp").write_text(f'#!/bin/sh\ncat {T}/game\n'); (T / "qp").chmod(0o755); (T / "game").write_text('{"running": false}')  # noqa: E702
(T / "bin/amixer").write_text(f'#!/bin/sh\necho "$@" >> {T}/amixer\n'); (T / "bin/amixer").chmod(0o755); (T / "amixer").touch()  # noqa: E702
E = dict(os.environ, HOME=str(T / "home"), QP_SHM=str(T / "shm"), QP_MUSIC=str(T / "music"), QP_RETRO=str(T / "retro"), QP=str(T / "qp"), QP_SOUND="null", QP_SOUND_TO="-", QP_CONF=str(T / "home/.config/quickpanel/conf"),
         QP_PULSE="/nowhere", QP_ASOUND=str(T / "asound"), PATH=f"{T}/bin:" + os.environ["PATH"])


def run(*a, v=""):
    r = subprocess.run(["python3", str(HERE / "plugins/30-music/run"), *a], env=dict(E, QP_VALUE=v), stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=60)
    assert not r.stderr, r.stderr
    return r.stdout


def go(text):       # the page behind a line
    assert "\t" + text in p, p
    return next(ln for ln in p.splitlines() if "\t" + text in ln).split("\t")[1].split("/", 1)[1]


try:
    p = run("page", ""); assert "Mix" in p and "Spotify" in p and (T / "home/.config/quickpanel/mixer.conf").exists() is False, p  # noqa: E702
    p = run("page", "spotify"); assert "P\tplayer\tNight Train 1" in p and "Volume there\t60" in p and "Liked\t0" in p and ".raw" in p, p  # noqa: E702
    front = p
    run("set", "spotify", "next"); assert "Paper Rain 2" in run("page", "spotify")  # noqa: E702
    run("set", "spotify", "shuffle"); run("set", "spotify", "repeat"); assert f.mix and f.rep == "context"  # noqa: E702
    run("set", "spotify", "like", "1", v="1"); assert f.songs[1]["uri"] in f.liked; run("set", "spotify", "volume", "35", v="35"); assert f.devices[0]["volume_percent"] == 35  # noqa: E702
    p = front; p = run("page", go("Playlists")); s = go("Evening"); p = run("page", s); assert "Shuffle" in p and "More\t70" in p, p  # noqa: E702
    run("set", s, "n:4"); assert f.songs[4]["name"] in run("page", "spotify")  # noqa: E702
    q = run("set", "spotify", "find", v="paper").strip().split("\t")[1].split("/", 1)[1]; p = run("page", q); assert "Paper Rain" in p and "More" in p, p  # noqa: E702
    run("set", q, "press", "1", v="1"); assert "Comes next" in run("set", q, "n:3") and f.extra; run("set", q, "press", "0", v="0")  # noqa: E702
    p = run("page", "spotify/devices"); assert "Kitchen speaker" in p; run("set", "spotify/devices", "d:dev-speaker"); assert "Kitchen speaker" in run("page", "spotify")  # noqa: E702
    for w in ("liked", "albums", "recent", "queue"): assert "Nothing in here" not in run("page", f"spotify/l/{w}//0/x"), w  # noqa: E701
    assert "Get Spotify's player" in run("page", "spotify/here")
    # the mix, kept for each game
    assert (T / "home/.config/quickpanel/mixer.conf").exists()
    (T / "game").write_text('{"running": true, "name": "Sonic"}'); p = run("page", "mix"); assert "Music\t18" in p and "Game\t100" in p, p  # noqa: E702
    run("set", "mix", "mix:music"); p = run("page", "mix"); assert "Game\t0\tvol\tSilent" in p and "name=QP Game Playback Volume 0,0" in (T / "amixer").read_text(), p  # noqa: E702
    run("set", "mix", "mix:game"); p = run("page", "mix"); assert "Music\t0\tmus\tOff" in p and "Game\t100" in p, p  # noqa: E702
    run("set", "mix", "mix_g", "60", v="60"); (T / "game").write_text('{"running": true, "name": "Tails"}'); assert "Game\t100" in run("page", "mix")  # noqa: E702
    (T / "game").write_text('{"running": true, "name": "Sonic"}'); (T / "amixer").write_text(""); subprocess.run(["python3", str(HERE / "plugins/30-music/player.py"), "mix"], env=E, check=True); assert "QP Game Playback Volume 211,211" in (T / "amixer").read_text(), (T / "amixer").read_text()  # noqa: E702
    (T / "asound/card0/pcm0p/sub0").mkdir(parents=True); (T / "asound/card0/pcm0p/sub0/hw_params").write_text("access: RW_INTERLEAVED\nbuffer_size: 8192\n"); assert "cannot be turned down by itself" in run("page", "mix")  # noqa: E702
    print("spotify and mix ok")
finally:
    try: os.kill(json.loads((T / "shm/qp-music.json").read_text())["pid"], 15)  # noqa: E701
    except (OSError, ValueError): pass  # noqa: E701
