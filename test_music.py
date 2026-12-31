"""The music player: songs on the card, a playlist from a pretend Homelab, all buttons, keeping, menu music."""
import json, os, subprocess, sys, tempfile, time
from pathlib import Path
Q = Path(sys.argv[1] if len(sys.argv) > 1 else Path(__file__).resolve().parent) / "plugins" / "30-music"
t = Path(tempfile.mkdtemp()); home = t / "home"; music = t / "music"; shm = t / "shm"; retro = t / "retro"  # noqa: E702
for d in (home, music, shm, retro): d.mkdir()  # noqa: E701
def tone(f, s): subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", f"sine=440:duration={s}", str(f)], check=True)  # noqa: E302,E704
tone(music / "Band - Card song.mp3", 30); tone(t / "a.mp3", 3); tone(t / "b.mp3", 30)  # noqa: E702
(retro / "retro-sync-client.py").write_text(f'''
import json
from pathlib import Path
T = Path({str(t)!r})
class State: pass
def first_working_server(s): return "x"
def call(s, b, m, p):
    from urllib.parse import urlsplit, parse_qs
    u = urlsplit(p); q = parse_qs(u.query)
    if u.path.endswith("/cover"): raise OSError("404: no cover")
    if u.path.endswith("/song"):
        f = T / (q["id"][0] + ".mp3"); o = int(q.get("offset", ["-1"])[0]); d = f.read_bytes()
        return {{"size": len(d), "ext": ".mp3"}} if o < 0 else d[o:o + 40000]
    return {{"songs": [{{"id": i, "title": "Song " + i, "artist": "Net", "size": 9}} for i in "ab"] + [{{"id": "gone", "title": "Gone", "artist": "", "size": 9}}],
             "playlists": [{{"name": "Eve ning", "ids": ["a", "b"], "missing": 3}}]}}
''')
(t / "qp").write_text('#!/bin/sh\necho "{\\"running\\": $(cat ' + str(t) + '/game)}"\n'); (t / "qp").chmod(0o755); (t / "game").write_text("false")  # noqa: E702
E = dict(os.environ, HOME=str(home), QP_SHM=str(shm), QP_MUSIC=str(music), QP_RETRO=str(retro), QP=str(t / "qp"), QP_SOUND="null", QP_SOUND_TO="-", QP_CONF=str(home / ".config/quickpanel/conf"))
def run(*a, v=""):  # noqa: E302
    r = subprocess.run([sys.executable, str(Q / "run"), *a], env=dict(E, QP_VALUE=v), stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=60)
    assert not r.stderr, r.stderr
    return r.stdout
def st(): return json.loads((shm / "qp-music.json").read_text())  # noqa: E302,E704
def wait(f, s=8):  # noqa: E302
    e = time.time() + s
    while time.time() < e:
        if f(): return True  # noqa: E701
        time.sleep(.1)
    raise AssertionError(st())
try:
    p = run("page", ""); assert p.startswith("P\tplayer\tNothing is playing") and "On this console\t1" in p, p
    wait(lambda: (home / ".cache/quickpanel-music/list.json").exists())
    p = run("page", "lists"); assert "Eve ning\t2" in p, p
    h = p.split("list/")[1].split("\t")[0]
    p = run("page", f"list/{h}"); assert "Song a" in p and "3 songs are not" in p and "Keep on this console" in p, p
    run("set", "", "toggle"); wait(lambda: st()["state"] == "play" and st()["title"] == "Card song"); assert (shm / "qp-music.on").exists() and st()["len"] == 30
    run("set", "", "toggle"); assert st()["state"] == "pause" and not (shm / "qp-music.on").exists(); pos = st()["pos"]; time.sleep(1); assert st()["pos"] == pos
    run("set", f"list/{h}", f"s:{h} a"); wait(lambda: st()["title"] == "Song a" and st()["state"] == "play")
    real = time.time(); assert "Playing" in run("page", f"list/{h}")
    run("set", "", "next"); wait(lambda: st()["title"] == "Song b" and st()["state"] == "play")
    run("set", "", "prev"); wait(lambda: st()["title"] == "Song a")
    run("set", "", "repeat"); assert st()["repeat"] == 2; run("set", "", "shuffle"); assert st()["shuffle"] == 1 and st()["title"] == "Song a"
    run("set", "", "repeat"); assert st()["repeat"] == 0
    run("set", "", "vol", "70", v="70"); assert st()["state"] in ("play", "load")
    (t / "game").write_text("true"); run("set", "", "where", "1", v="1"); wait(lambda: st()["held"] and st()["state"] == "pause")
    assert "Waits until" in run("page", ""); (t / "game").write_text("false"); wait(lambda: st()["state"] == "play", 12)
    run("set", f"list/{h}", f"keep:{h}"); wait(lambda: h in json.loads((music / "Homelab/kept.json").read_text())["lists"] if (music / "Homelab/kept.json").exists() else False)
    assert "Remove from this console" in run("page", f"list/{h}") and "Keep on" not in run("page", f"list/{h}")
    run("set", "front", f"front:{h}"); m = (home / ".config/quickpanel/menu-music").read_text().splitlines(); assert m[0] == "#" + h and len(m) == 3 and all(Path(x).exists() for x in m[1:]), m
    run("set", f"list/{h}", f"drop:{h}"); assert not (home / ".config/quickpanel/menu-music").exists() and len(list(music.rglob("*.mp3"))) == 1
    run("set", "", "s:all gone"); wait(lambda: st()["title"] != "Gone"); print("music ok")
finally:
    try: os.kill(st()["pid"], 15)  # noqa: E701
    except (OSError, ValueError): pass  # noqa: E701
