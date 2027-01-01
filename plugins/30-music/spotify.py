"""Spotify on the page Music: a remote for the player on a phone, a computer, a speaker or this console, through the Homelab (routes_retro_spotify.py).
The sign-in and its keys stay on the server. No song of Spotify is ever kept here.
Sound from this console comes from Spotify's own player (Soloist), which the console gets from Spotify itself; it needs your own key for it."""
import io, json, os, random, shutil, signal, socket, subprocess, sys, tarfile, threading, time, urllib.parse, urllib.request  # noqa: E401
from pathlib import Path
M = sys.modules.get("player") or sys.modules["__main__"]        # the player is a program and a part at once
if not hasattr(M, "SHM"):
    import player as M  # noqa: N812
import mix  # noqa: E402
import qpl  # noqa: E402
BASE = "/v1/retro/spotify"
DOOR, SEEN, ROWS = M.SHM / "qp-spotify.sock", M.SHM / "qp-spotify.json", M.SHM / "qp-spotify-rows.json"
HOME = Path(os.environ.get("QP_SOLOIST", M.HOME / ".local/share/quickpanel-soloist"))
KEYS = HOME / "keys"
RUN = M.SHM / "qp-soloist"
PA = f"unix:{RUN}/pa.sock"
BUILD = "https://soloist-builds.spotifycdn.com/soloist_release_arm64.tar.gz"
NAME = "Homelab console"
REPEAT = ["off", "context", "track"]


# --- Spotify's own player on this console ---------------------------------------------------------------------------------------
class Here:
    quiet_since = 0.0

    def pid(self, what):
        try:
            p = int((RUN / f"{what}.pid").read_text())
            return p if what.encode() in Path(f"/proc/{p}/cmdline").read_bytes() else 0
        except (OSError, ValueError):
            return 0

    def installed(self): return (HOME / "soloist").exists()
    def keyed(self): return (KEYS / ".key").exists()
    def runs(self): return bool(self.pid("soloist") and self.pid("pulseaudio"))

    def pactl(self, *a):
        try:
            return subprocess.run(["pactl", f"--server={PA}", *a], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, timeout=5).stdout
        except (OSError, subprocess.SubprocessError):
            return ""

    def get(self):
        """From Spotify's own address to this console; it may not be passed on, so it is not in the panel."""
        HOME.mkdir(parents=True, exist_ok=True); os.chmod(HOME, 0o700)  # noqa: E702
        if shutil.disk_usage(HOME).free < 200 << 20: sys.exit("The console has too little room")  # noqa: E701
        with urllib.request.urlopen(urllib.request.Request(BUILD, headers={"User-Agent": "Homelab"}), timeout=60) as r:
            n, data = int(r.headers.get("Content-Length") or 0), r.read(80 << 20)
        if n and len(data) != n: sys.exit("It did not arrive whole, try again")  # noqa: E701
        with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as t:
            f = t.extractfile("soloist")
            d = f.read() if f else b""
        if d[:4] != b"\x7fELF" or d[18:20] != b"\xb7\x00": sys.exit("This is not a player for this console")  # noqa: E701
        new = HOME / "soloist.new"
        new.write_bytes(d); os.chmod(new, 0o700)  # noqa: E702
        if subprocess.run([str(new), "--version"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20).returncode:
            new.unlink(); sys.exit("Spotify's player does not run on this console")  # noqa: E702
        new.replace(HOME / "soloist")
        print("Spotify's player is here")

    def key(self, k):
        KEYS.mkdir(parents=True, exist_ok=True); os.chmod(KEYS, 0o700)  # noqa: E702
        r = subprocess.run([str(HOME / "soloist"), "setup-api-key", "--data-dir", str(KEYS)], input=k.strip() + "\n", text=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=30)
        if r.returncode: raise OSError("The key was not accepted")  # noqa: E701
        (KEYS / ".key").touch()

    def start(self):
        if self.runs(): return  # noqa: E701
        self.stop()
        free = next((int(ln.split()[1]) for ln in Path("/proc/meminfo").read_text().splitlines() if ln.startswith("MemAvailable")), 0)
        if free < 130000: raise OSError("Too little memory beside this game")  # noqa: E701
        mix.enable()
        if not mix.on(): raise OSError("Switch on Music and games together, page Mix")  # noqa: E701
        mix.set_all(mix.game())
        RUN.mkdir(mode=0o700, exist_ok=True)
        e = dict(mix.ENV, HOME=str(RUN), XDG_RUNTIME_DIR=str(RUN), PULSE_SERVER=PA)
        e.pop("LD_PRELOAD", None)
        self._go("pulseaudio", ["pulseaudio", "-n", "--daemonize=no", "--use-pid-file=no", "--exit-idle-time=-1", "--log-level=error", "--resample-method=speex-fixed-0", "--high-priority=no", "--realtime=no",
                                "-L", "module-alsa-sink device=qp_music sink_name=qp rate=48000 tsched=0", "-L", "module-suspend-on-idle timeout=3",
                                "-L", f"module-native-protocol-unix auth-anonymous=1 socket={RUN}/pa.sock"], e)
        for _ in range(40):
            if (RUN / "pa.sock").exists(): break  # noqa: E701
            time.sleep(.1)
        else:
            self.stop(); raise OSError("The sound part did not start")  # noqa: E702
        self._go("soloist", [str(HOME / "soloist"), "--device-name", NAME, "--integrator-name", "homelab-console", "--data-dir", str(KEYS), "--cache-dir", str(HOME / "cache"), "--cache-size", "100", "--initial-volume", "100"], e)
        for _ in range(80):
            time.sleep(.25)
            log = (RUN / "soloist.log").read_text(errors="replace")
            if ": ready" in log: return  # noqa: E701
            if not self.pid("soloist"): break  # noqa: E701
        self.stop()
        raise OSError("Spotify's player stopped. If it is older than three months, get it again")

    def _go(self, name, cmd, env):
        with (RUN / f"{name}.log").open("wb") as f:
            p = subprocess.Popen(cmd, env=env, stdin=subprocess.DEVNULL, stdout=f, stderr=f, start_new_session=True)
        (RUN / f"{name}.pid").write_text(str(p.pid))
        try: Path(f"/proc/{p.pid}/oom_score_adj").write_text("800")        # with no memory left this goes, not the game  # noqa: E701
        except OSError: pass  # noqa: E701

    def stop(self):
        for w in ("soloist", "pulseaudio"):
            p = self.pid(w)
            if p:
                os.kill(p, signal.SIGTERM)
                for _ in range(30):
                    if not self.pid(w): break  # noqa: E701
                    time.sleep(.1)
                else: os.kill(p, signal.SIGKILL)
        shutil.rmtree(HOME / "cache", ignore_errors=True)
        shutil.rmtree(RUN, ignore_errors=True)          # with everything it set aside while it played

    def remove(self):
        self.stop()
        shutil.rmtree(HOME, ignore_errors=True)

    def room(self, out):
        """A game wants the speaker for itself: let go of it at once, and take it back afterwards."""
        if self.runs(): self.pactl("suspend-sink", "qp", "1" if out else "0")  # noqa: E701

    def woke(self):
        self.room(True); self.room(False)  # noqa: E702

    def busy(self):
        """Twenty minutes without a sound: it goes, a game can use the memory."""
        if not RUN.exists() or time.monotonic() - getattr(self, "_at", 0) < 30: return RUN.exists()  # noqa: E701
        self._at = time.monotonic()
        if "RUNNING" in self.pactl("list", "short", "sinks") or not self.quiet_since: self.quiet_since = time.monotonic()  # noqa: E701
        if time.monotonic() - self.quiet_since > 1200: self.stop(); self.quiet_since = 0.0  # noqa: E701,E702
        return RUN.exists()


here = Here()


# --- asking the Homelab: the running player holds the way open, so a page does not have to find it each time ---------------------
def door(_player):
    net = M.Net()
    DOOR.unlink(missing_ok=True)
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.bind(str(DOOR)); os.chmod(DOOR, 0o600); s.listen(4)  # noqa: E702
    while True:
        c, _ = s.accept()
        try:
            _player.used = time.monotonic()
            how, path, body = json.loads(c.makefile().readline())
            try:
                r = net.ask(how, path, body)
                a = {"raw": r.hex()} if isinstance(r, bytes) else {"ok": r}
            except OSError as e:
                a = {"err": str(e)}
            c.sendall(json.dumps(a).encode())
        except (OSError, ValueError):
            pass
        finally:
            c.close()


def ask(how, path, body=None):
    if not (M.alive() and DOOR.exists()):
        M.send("hello")
        for _ in range(30):
            if DOOR.exists(): break  # noqa: E701
            time.sleep(.1)
    try:
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); s.settimeout(45)  # noqa: E702
        s.connect(str(DOOR)); s.sendall(json.dumps([how, path, body]).encode() + b"\n")  # noqa: E702
        a = json.loads(s.makefile().read())
    except (OSError, ValueError):
        raise OSError("the Homelab does not answer") from None
    if "err" in a: raise OSError(a["err"][:1].upper() + a["err"][1:])  # noqa: E701
    return bytes.fromhex(a["raw"]) if "raw" in a else a["ok"]


def state(fresh=4):
    d = M.load(SEEN, {})
    if time.monotonic() - d.get("at", -99) > fresh:
        d = ask("GET", BASE); d["at"] = time.monotonic(); M.save(SEEN, d)  # noqa: E702
    return d


def tell(**b):
    r = ask("POST", BASE + "/do", b)
    d = M.load(SEEN, {})
    if r.get("now") and d.get("signed"): d.update(now=r["now"], at=time.monotonic()); M.save(SEEN, d)  # noqa: E701,E702
    else: SEEN.unlink(missing_ok=True); d["now"] = r.get("now")  # noqa: E701,E702
    if b["do"] in ("play", "device") and ((d.get("now") or {}).get("device") or {}).get("name") == NAME and (M.alive() or {}).get("state") == "play": M.send("toggle")  # noqa: E701 - not two songs at once


def art(cid):
    to = M.ART / f"sp{cid}.raw"
    if not cid: return ""  # noqa: E701
    if not to.exists():
        M.ART.mkdir(exist_ok=True)
        for old in sorted(M.ART.glob("*.raw"), key=lambda p: p.stat().st_mtime)[:-12]: old.unlink(missing_ok=True)  # noqa: E701
        try:
            d = M._piped(["ffmpeg", "-nostdin", "-v", "error", "-i"], ["-frames:v", "1", "-vf", "scale=96:96:force_original_aspect_ratio=increase,crop=96:96,pad=128:96:16:0", "-pix_fmt", "bgra", "-f", "rawvideo", "-"],
                         ask("GET", f"{BASE}/cover?id={cid}"))
        except (OSError, subprocess.SubprocessError):
            return ""
        if len(d) != 49152: return ""  # noqa: E701
        to.write_bytes(d)
    return str(to)


# --- the pages ------------------------------------------------------------------------------------------------------------------
def hms(s): return f"{int(s) // 60}:{int(s) % 60:02d}"


def rows(sub, what, per, iid="", q="", kind="track", part=0):
    d = ask("GET", f"{BASE}/list?" + urllib.parse.urlencode({"what": what, "id": iid, "q": q, "kind": kind, "offset": part * per}))
    M.save(ROWS, {"sub": sub, "what": what, "id": iid, "rows": d["rows"]})
    return d


def songs_page(sub, d, part, now):
    uri = (now or {}).get("uri")
    for n, r in enumerate(d["rows"]):
        if r["kind"] == "song": qpl.do(f"n:{n}", r["title"], "Playing" if uri == r["uri"] else hms(r["secs"]), r["sub"])  # noqa: E701
        elif r["kind"] == "gone": qpl.info(r["title"])  # noqa: E701
        else: qpl.page(f"spotify/l/{r['kind']}/{r['id']}/0/{urllib.parse.quote(r['title'][:40], safe='')}", r["title"], "", r["sub"])  # noqa: E701
    left = d["total"] - (part + 1) * d["per"]
    if left > 0: qpl.page(sub(part + 1), "More", str(left))  # noqa: E701
    if not d["rows"]: qpl.info("Nothing in here")  # noqa: E701


def press(): qpl.choice("press", "Pressing a song", int(qpl.conf("spotify_press", "0") or 0), ["Plays it", "Plays it next", "Likes it"])


def front(st):
    n = st.get("now")
    dev = (n or {}).get("device") or {}
    if n and n.get("title"):
        pos = n["pos"] + (time.monotonic() - st["at"] if n["playing"] else 0)
        qpl.row("P", "player", n["title"], n["artist"], f"{int(min(pos, n['secs'] or pos))},{int(n['secs'])},{int(n['playing'])},{int(n['shuffle'])},{REPEAT.index(n['repeat']) if n['repeat'] in REPEAT else 0}", art(n["cover"]))
    else: qpl.info("An advert is playing" if n and n.get("advert") else "Nothing is playing", "", "Choose a device, then a list")  # noqa: E701
    qpl.page("spotify/devices", "Plays on", dev.get("name") or "Nothing chosen")
    if dev.get("name") == NAME: qpl.page("mix", "Mix", "", "Music and game, each as loud as you like")  # noqa: E701
    elif isinstance(dev.get("volume"), int): qpl.slider("volume", "Volume there", dev["volume"], "vol")  # noqa: E701
    if n and n.get("like"): qpl.switch("like", "Liked", n["liked"])  # noqa: E701
    qpl.head("Your music")
    for w, t in (("playlists", "Playlists"), ("liked", "Liked songs"), ("albums", "Albums"), ("recent", "Recent"), ("queue", "Queue")): qpl.page(f"spotify/l/{w}//0/{urllib.parse.quote(t)}", t)  # noqa: E701
    qpl.text("find", "Search")
    qpl.head("This console")
    qpl.page("spotify/here", "Sound from this console", "On" if here.runs() else "Ready" if here.keyed() else "", "With Spotify's own player")


def here_page():
    qpl.title("Sound from this console")
    if not here.installed():
        qpl.info("What it is", "", "Spotify's own player. This console gets it from Spotify, 14 MB. It needs Spotify Premium and your own key")
        qpl.do("get", "Get Spotify's player"); return  # noqa: E702
    if not here.keyed():
        qpl.info("It needs your key", "", "Make it on developer.spotify.com. Put it in on your phone, page Sign-ins, or type it here")
        qpl.do("key:phone", "I put it in on my phone")
        qpl.text("key:typed", "Type the key")
    elif here.runs():
        qpl.info("It runs", "", f"The first time: open Spotify on your phone and choose {NAME} there")
        qpl.do("stop", "Stop it", "", "Frees its memory. It stops by itself after 20 quiet minutes")
    else: qpl.do("start", "Start it", "", "Then music from Spotify plays here, beside your games")  # noqa: E701
    qpl.head("Options")
    qpl.do("get", "Get the newest one", "", "Spotify's player works three months at a time")
    qpl.do("remove", "Remove it from this console", "", "With its key")


def show(sub):
    p = sub.split("/")
    if len(p) > 1 and p[1] == "here": return here_page()  # noqa: E701
    st = state()
    qpl.title("Spotify")
    if not st.get("client"): return qpl.info("Spotify needs its key first", "", "In the phone app open Sign-ins, then Spotify. It says what to do there")  # noqa: E701
    if not st.get("signed"): return qpl.info("Spotify is not signed in", "", "In the phone app open Sign-ins, then Spotify. Once is enough, also for a Kobo")  # noqa: E701
    if len(p) == 1: return front(st)  # noqa: E701
    if p[1] == "devices":
        qpl.title("Plays on")
        L = ask("GET", BASE + "/devices")["devices"]
        for d in L: qpl.do(f"d:{d['id']}", d["name"], "Plays here" if d["on"] else "", d["type"])  # noqa: E701
        if not L: qpl.info("Spotify sees no device", "", "Open Spotify on your phone, computer or speaker")  # noqa: E701
        if not here.runs(): qpl.page("spotify/here", "This console", "", "With Spotify's own player")  # noqa: E701
    elif p[1] == "find":
        kind, part, q = p[2], int(p[3]), urllib.parse.unquote(p[4])
        qpl.title(q)
        kinds = ["track", "album", "playlist"]
        if not part: qpl.choice("kind", "Look for", kinds.index(kind), ["Songs", "Albums", "Playlists"]); press() if kind == "track" else None  # noqa: E701,E702
        songs_page(lambda n: f"spotify/find/{kind}/{n}/{p[4]}", rows(sub, "search", 10, q=q, kind=kind, part=part), part, st.get("now"))
    else:
        what, iid, part, t = p[2], p[3], int(p[4]), p[5]
        qpl.title(urllib.parse.unquote(t))
        if not part and what in ("playlist", "album"): qpl.do("all:0", "Play"); qpl.do("all:1", "Shuffle")  # noqa: E701,E702
        if not part and what not in ("playlists", "albums", "queue"): press()  # noqa: E701
        songs_page(lambda n: f"spotify/l/{what}/{iid}/{n}/{t}", rows(sub, what, 50, iid, part=part), part, st.get("now"))


def song(n):
    d = M.load(ROWS, {})
    r = d["rows"][n]
    how = qpl.conf("spotify_press", "0")
    if how == "1" and d["what"] != "queue": tell(do="queue", uri=r["uri"]); return qpl.say("Comes next")  # noqa: E701,E702
    if how == "2" and d["what"] != "queue": tell(do="like", uri=r["uri"], on=True); return qpl.say("Liked")  # noqa: E701,E702
    if d["what"] in ("playlist", "album"): tell(do="play", list=f"spotify:{d['what']}:{d['id']}", i=r["i"])  # noqa: E701
    elif d["what"] == "liked": tell(do="play", liked=r["i"])  # noqa: E701
    else: tell(do="play", songs=[x["uri"] for x in d["rows"][n:n + 100] if x["kind"] == "song"])  # noqa: E701
    qpl.again()


def use(sub, i, v):
    n = (M.load(SEEN, {}).get("now") or {})
    if i == "toggle": tell(do="pause" if state().get("now", {}) and state()["now"]["playing"] else "play")  # noqa: E701
    elif i in ("next", "prev"): tell(do="next" if i == "next" else "back")  # noqa: E701
    elif i == "shuffle": tell(do="shuffle", on=not n.get("shuffle"))  # noqa: E701
    elif i == "repeat": tell(do="repeat", to=REPEAT[(REPEAT.index(n.get("repeat", "off")) + 1) % 3])  # noqa: E701
    elif i == "like": tell(do="like", uri=n["uri"], on=v == "1"); return  # noqa: E701,E702
    elif i == "volume":
        w = M.SHM / "qp-spotify.vol"; w.write_text(v); time.sleep(.5)  # noqa: E702 - a few presses are one command
        if w.read_text() == v: tell(do="volume", to=int(v))  # noqa: E701
        return
    elif i == "press": qpl.conf_set("spotify_press", v); return  # noqa: E701,E702
    elif i == "find": return v.strip() and print(f"P\t{qpl.me()}/spotify/find/track/0/{urllib.parse.quote(v.strip()[:80], safe='')}")
    elif i == "kind":
        p = sub.split("/")
        return print(f"P\t{qpl.me()}/spotify/find/{['track', 'album', 'playlist'][int(v)]}/0/{p[4]}")
    elif i.startswith("n:"): return song(int(i[2:]))  # noqa: E701
    elif i.startswith("d:"): tell(do="device", id=i[2:], play=True)  # noqa: E701
    elif i.startswith("all:"):
        d = M.load(ROWS, {})
        mixed = i[4:] == "1"
        tell(do="play", list=f"spotify:{d['what']}:{d['id']}", i=random.randrange(max(1, len(d["rows"]))) if mixed else 0, mix=mixed)
    elif i == "get": qpl.behind(f"{sys.executable} '{Path(__file__).with_name('player.py')}' spotify get", "Spotify"); return qpl.say("It comes now. You get a note when it is done")  # noqa: E701,E702
    elif i == "key:phone":
        here.key(ask("GET", "/v1/retro/spotify/key")["key"])
        ask("POST", "/v1/retro/spotify/key", {})
    elif i == "key:typed": here.key(v)  # noqa: E701
    elif i == "start": here.start(); M.send("hello")  # noqa: E701,E702
    elif i == "stop": here.stop()  # noqa: E701
    elif i == "remove": here.remove()  # noqa: E701
    qpl.again()


def page_or_set(verb, sub, i, v):
    try:
        show(sub) if verb == "page" else use(sub, i, os.environ.get("QP_VALUE", v))
    except OSError as e:
        qpl.info(str(e)) if verb == "page" else qpl.say(str(e))


def main(a):
    if a[:1] == ["get"]: here.get()  # noqa: E701
