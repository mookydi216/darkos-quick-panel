#!/usr/bin/python3
"""The music player behind the Music page. It goes on when the panel is closed, in the menu and in games.
    player.py serve | refresh | keep LIST | drop LIST | mix (the panel says: another game runs)
Songs come from the SD card (folder music) and, with Homelab Retro, from the Homelab's Music and its playlists.
A song is fetched whole and then played by ffmpeg, so weak Wi-Fi never makes it stutter; the next one is fetched ahead."""
import hashlib, json, os, random, re, shutil, signal, socket, subprocess, sys, threading, time  # noqa: E401
from pathlib import Path
sys.path[:0] = [str(Path(__file__).resolve().parent), str(Path(__file__).resolve().parent.parent / "_lib")]
import mix  # noqa: E402
SHM = Path(os.environ.get("QP_SHM", "/dev/shm"))
STATE, SOCK, ON, KEEP = SHM / "qp-music.json", SHM / "qp-music.sock", SHM / "qp-music.on", SHM / "qp-music-keep.json"
ART = SHM / "qp-art"
HOME = Path.home()
CACHE = HOME / ".cache/quickpanel-music"
LIST, MENU = CACHE / "list.json", HOME / ".config/quickpanel/menu-music"
DIRS = [Path(p) for p in os.environ.get("QP_MUSIC", "/roms/music:/roms2/music:/home/ark/music:/roms/bgmusic:/roms2/bgmusic").split(":")]
KIND = (".mp3", ".ogg", ".flac", ".m4a", ".wav", ".opus")
OWN = "Homelab"              # folder in music/ for what is kept from the server
MOST = 250 << 20             # songs only listened to


def load(p, none):
    try:
        return json.loads(Path(p).read_text())
    except (OSError, ValueError):
        return none


def save(p, d):
    p = Path(p); p.parent.mkdir(parents=True, exist_ok=True)  # noqa: E702
    t = p.with_name(p.name + f".{os.getpid()}"); t.write_text(json.dumps(d)); t.replace(p)  # noqa: E702


def key(name): return hashlib.sha1(name.encode()).hexdigest()[:10]
def music_dir(): return next((d for d in DIRS if d.is_dir()), DIRS[0])
def kept(): return load(music_dir() / OWN / "kept.json", {"songs": {}, "lists": {}})


def split(stem):
    a, dash, t = stem.partition(" - ")
    return (t, a) if dash else (stem, "")


def local():
    """Every song on the card."""
    k = {v["file"]: (i, v) for i, v in kept()["songs"].items()}
    out = []
    for d in DIRS:
        for f in sorted(d.rglob("*")) if d.is_dir() else ():
            if f.suffix.lower() in KIND and not f.name.startswith("."):
                if f.name in k and f.parent.name == OWN:
                    out.append({"id": k[f.name][0], "path": str(f), "title": k[f.name][1]["title"], "artist": k[f.name][1]["artist"]})
                else:
                    t, a = split(f.stem)
                    out.append({"id": key(str(f)), "path": str(f), "title": t, "artist": a})
    return sorted(out, key=lambda s: s["title"].lower())


def songs_of(what):
    """here = the card, all = the Homelab, else a playlist's key."""
    if what == "here":
        return local()
    d = load(LIST, {"songs": [], "playlists": []})
    by = {s["id"]: s for s in d["songs"]}
    if what == "all":
        return sorted(d["songs"], key=lambda s: s["title"].lower())
    for p in d["playlists"]:
        if key(p["name"]) == what:
            return [by[i] for i in p["ids"] if i in by]
    k = kept()      # no server just now: what is on the card
    return [{"id": i, **k["songs"][i]} for i in k["lists"].get(what, {}).get("ids", []) if i in k["songs"]]


class Net:
    """The Homelab, through the Homelab Retro app's own code."""
    def __init__(self):
        self.c = None

    def _open(self):
        if self.c is None:
            import qpl
            if qpl.RETRO is None:
                raise OSError("Homelab Retro is not installed here")
            import importlib.util
            s = importlib.util.spec_from_file_location("retro_client", str(qpl.RETRO / "retro-sync-client.py"))
            self.m = importlib.util.module_from_spec(s); sys.modules["retro_client"] = self.m; s.loader.exec_module(self.m)  # noqa: E702
            self.st = self.m.State()
            self.c = self.m.first_working_server(self.st)

    def get(self, path): return self.ask("GET", path)

    def ask(self, how, path, body=None):
        for turn in (0, 1):
            try:
                self._open()
                return self.m.call(self.st, self.c, how, path, json.dumps(body).encode()) if body is not None else self.m.call(self.st, self.c, how, path)
            except SystemExit:
                self.c = None
                raise OSError("the Homelab does not answer") from None
            except Exception as e:  # noqa: BLE001
                if turn or getattr(e, "code", 0) in (400, 401, 403, 404, 409, 422, 429, 502):
                    raise OSError(getattr(e, "homelab", "") or re.sub(r"^\d+: ", "", str(e))[:90]) from None
                self.c = None       # perhaps another way in works: home or away

    def song(self, iid, to, tell=None):
        """The song as a file; `to` without its ending."""
        i = self.get(f"/v1/retro/music/song?id={iid}")
        f = to.with_name(to.name + i["ext"]); f.parent.mkdir(parents=True, exist_ok=True)  # noqa: E702
        if f.exists() and f.stat().st_size == i["size"]:
            return f
        t, got = f.with_name(f.name + ".part"), 0
        with t.open("wb") as h:
            while got < i["size"]:
                d = self.get(f"/v1/retro/music/song?id={iid}&offset={got}")
                if not d:
                    raise OSError("the song broke off")
                h.write(d); got += len(d)  # noqa: E702
                if tell: tell(got * 100 // i["size"])  # noqa: E701
        t.replace(f)
        return f


def refresh():
    d = Net().get("/v1/retro/music")
    d["at"] = time.time()
    save(LIST, d)


def on_card(iid):
    v = kept()["songs"].get(iid)
    f = music_dir() / OWN / v["file"] if v else None
    return f if f and f.exists() else None


def keep(what):
    songs, net, d = songs_of(what), Net(), music_dir() / OWN
    name = next((p["name"] for p in load(LIST, {"playlists": []})["playlists"] if key(p["name"]) == what), "All songs")
    d.mkdir(parents=True, exist_ok=True)
    bad = 0
    try:
        for n, s in enumerate(songs):
            save(KEEP, {"what": what, "at": n, "of": len(songs), "pid": os.getpid()})
            if on_card(s["id"]):
                continue
            if shutil.disk_usage(d).free < 300 << 20:
                sys.exit("The SD card is full")
            base = re.sub(r'[<>:"/\\|?*\x00-\x1f]', "_", f"{s['artist']} - {s['title']}" if s["artist"] else s["title"])[:90].strip(" .") or "song"
            try:
                f = net.song(s["id"], CACHE / s["id"])
            except OSError:
                bad += 1
                continue
            to = d / f"{base} {s['id'][:4]}{f.suffix}"
            shutil.copyfile(f, to.with_name(to.name + ".part")); to.with_name(to.name + ".part").replace(to)  # noqa: E702
            k = kept(); k["songs"][s["id"]] = {"file": to.name, "title": s["title"], "artist": s["artist"]}; save(d / "kept.json", k)  # noqa: E702
        k = kept(); k["lists"][what] = {"name": name, "ids": [s["id"] for s in songs]}; save(d / "kept.json", k)  # noqa: E702
        trim()
        if front_now() == what:
            front(what)
    finally:
        KEEP.unlink(missing_ok=True)
    print(f"{len(songs) - bad} songs are on this console" + (f", {bad} could not be fetched" if bad else ""))


def drop(what):
    d = music_dir() / OWN
    k = kept(); k["lists"].pop(what, None)  # noqa: E702
    still = {i for v in k["lists"].values() for i in v["ids"]}
    for i in [i for i in k["songs"] if i not in still]:
        (d / k["songs"].pop(i)["file"]).unlink(missing_ok=True)
    save(d / "kept.json", k)
    if front_now() == what:
        front("")


def front_now():
    try:
        return MENU.read_text().split("\n", 1)[0].lstrip("#")
    except OSError:
        return ""


def front(what):
    """Which songs the menu plays: the first line says which list, then one file a line. No file: its own songs."""
    fs = [s["path"] for s in local()] if what == "here" else [str(f) for s in songs_of(what) if (f := on_card(s["id"]))] if what else []
    fs = [f for f in fs if f.lower().endswith((".mp3", ".ogg"))]
    if not fs:
        MENU.unlink(missing_ok=True)
        return
    MENU.parent.mkdir(parents=True, exist_ok=True)
    t = MENU.with_name("menu-music.new"); t.write_text("\n".join(["#" + what, *fs]) + "\n"); t.replace(MENU)  # noqa: E702


def trim(but=()):
    fs = sorted((f for f in CACHE.glob("*") if f.suffix in (".mp3", ".ogg", ".part")), key=lambda f: f.stat().st_mtime)
    n = sum(f.stat().st_size for f in fs)
    for f in fs:
        if n > MOST and f.stem not in but:
            n -= f.stat().st_size
            f.unlink(missing_ok=True)


def art(s, f, net):
    """The cover as the panel wants it: 128 x 96 dots of 4 bytes, the square in the middle."""
    to = ART / (s["id"] + ".raw")
    if to.exists():
        return str(to) if to.stat().st_size else ""
    ART.mkdir(exist_ok=True)
    for old in sorted(ART.glob("*.raw"), key=lambda p: p.stat().st_mtime)[:-12]:
        old.unlink(missing_ok=True)
    ff = ["ffmpeg", "-nostdin", "-v", "error", "-i"]
    end = ["-an", "-frames:v", "1", "-vf", "scale=96:96:force_original_aspect_ratio=increase,crop=96:96,pad=128:96:16:0", "-pix_fmt", "bgra", "-f", "rawvideo", "-"]
    d = b""
    try:
        d = subprocess.run(ff + [str(f)] + end, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=20).stdout
        if len(d) != 49152 and "path" not in s and "file" not in s:
            d = _piped(ff, end, net.get(f"/v1/retro/music/cover?id={s['id']}"))
    except (OSError, subprocess.SubprocessError):
        pass
    to.write_bytes(d if len(d) == 49152 else b"")
    return str(to) if len(d) == 49152 else ""


def _piped(ff, end, data):
    t = SHM / f"qp-cover-{os.getpid()}.jpg"
    t.write_bytes(data)
    try:
        return subprocess.run(ff + [str(t)] + end, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=20).stdout
    finally:
        t.unlink(missing_ok=True)


def length(f):
    try:
        return float(subprocess.run(["ffprobe", "-v", "error", "-show_entries", "format=duration", "-of", "csv=p=0", str(f)], stdout=subprocess.PIPE,
                                    stderr=subprocess.DEVNULL, timeout=15).stdout)
    except (OSError, ValueError, subprocess.SubprocessError):
        return 0.0


class Player:
    def __init__(self):
        import qpl
        self.q = qpl
        self.net = Net()
        self.lock = threading.RLock()
        self.songs, self.order, self.i, self.what = [], [], 0, ""
        self.proc = self.file = None
        self.pos, self.t0, self.len, self.pic, self.err, self.pct = 0.0, 0.0, 0.0, "", "", 0
        self.want, self.held, self.turn, self.fails = False, False, 0, 0     # want: the person wants music; held: waiting for a game to end
        self.shuffle, self.repeat = int(qpl.conf("music_shuffle", "0") or 0), int(qpl.conf("music_repeat", "1") or 0)
        self.name, self.game, self.loading = "", False, False
        self.room, self.why, self.slept = "", "", self.sleep()      # room: the game that took the speaker for itself
        mix.enable()
        self.used = time.monotonic()

    @staticmethod
    def sleep(): return time.clock_gettime(time.CLOCK_BOOTTIME) - time.monotonic()

    @property
    def song(self): return self.songs[self.order[self.i]] if self.order else None

    def now(self): return self.pos + (time.monotonic() - self.t0 if self.proc else 0)

    def tell(self):
        s = self.song or {}
        save(STATE, {"state": "load" if self.loading else "play" if self.proc else "pause" if self.want or self.pos else "stop", "id": s.get("id", ""), "title": s.get("title", ""),
                     "artist": s.get("artist", ""), "pos": round(self.now(), 1), "at": time.monotonic(), "len": round(self.len), "shuffle": self.shuffle, "repeat": self.repeat,
                     "pic": self.pic, "what": self.what, "err": self.err, "pct": self.pct, "held": self.held, "why": self.why, "pid": os.getpid()})
        if self.proc: ON.write_text(str(os.getpid()))  # noqa: E701
        else: ON.unlink(missing_ok=True)  # noqa: E701

    def quiet(self):
        """Stops the sound, keeps the place."""
        p, self.pos, self.proc = self.proc, self.now(), None
        if p:
            p.terminate()
            try: p.wait(2)  # noqa: E701
            except subprocess.TimeoutExpired: p.kill(); p.wait()  # noqa: E701,E702

    def sound(self):
        if not self.file or self.held:
            return
        v, m = mix.level(self.name)[0] / 100, mix.on()
        if m: mix.set_all(self.name)  # noqa: E701
        self.t0 = time.monotonic()
        self.proc = subprocess.Popen(["ffmpeg", "-nostdin", "-v", "error", "-ss", f"{self.pos:.1f}", "-i", str(self.file), "-vn", *([] if m else ["-af", f"volume={v * v:.4f}"]),
                                      "-ar", "48000" if m else "44100", "-ac", "2", "-f", os.environ.get("QP_SOUND", "alsa"), os.environ.get("QP_SOUND_TO", "qp_music" if m else "default")],
                                     env=mix.ENV, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)

    def again(self):
        """The same place with other settings."""
        if self.proc:
            self.quiet(); self.sound()  # noqa: E702

    def begin(self):
        """The song at self.i, from its start. Fetching happens beside this, so buttons keep working."""
        self.quiet()
        self.turn += 1
        self.pos, self.len, self.pic, self.file, self.pct, self.err = 0.0, 0.0, "", None, 0, ""
        self.want, self.loading = True, True
        self.tell()
        threading.Thread(target=self._get, args=(self.turn, self.song), daemon=True).start()

    def _file(self, s, tell=None):
        if s.get("path"): return Path(s["path"])  # noqa: E701
        f = on_card(s["id"]) or self.net.song(s["id"], CACHE / s["id"], tell)
        if f.parent == CACHE: os.utime(f)  # noqa: E701
        return f

    def _get(self, turn, s):
        def pct(n):
            if turn != self.turn: raise OSError("another song was chosen")  # noqa: E701
            self.pct = n
        try:
            f = self._file(s, pct)
            n = length(f)
        except OSError as e:
            with self.lock:
                if turn == self.turn:
                    self.loading, self.err = False, str(e)
                    self.fails += 1
                    if self.fails < 3 and len(self.order) > 1: self.step(1)  # noqa: E701
                    else: self.want = False; self.tell()  # noqa: E701,E702
            return
        with self.lock:
            if turn != self.turn:
                return
            self.file, self.len, self.loading = f, n, False
            if self.want:
                self.sound()
            self.tell()
        p = art(s, f, self.net)
        with self.lock:
            if turn == self.turn:
                self.pic = p; self.tell()  # noqa: E702
                nxt = self.songs[self.order[(self.i + 1) % len(self.order)]]
        if turn == self.turn:
            try:
                self._file(nxt); trim({s["id"], nxt["id"]})  # noqa: E702
            except OSError:
                pass

    def step(self, d):
        if not self.order: return  # noqa: E701
        self.i = (self.i + d) % len(self.order)
        self.begin()

    def mix(self, first=None):
        n = list(range(len(self.songs)))
        cur = first if first is not None else self.order[self.i] if self.order else 0
        if self.shuffle:
            random.shuffle(n)
            if first is not None or self.order: n.remove(cur); n.insert(0, cur)  # noqa: E701,E702
            self.i = 0
        else:
            self.i = cur
        self.order = n

    def do(self, c, v):
        self.used = time.monotonic()
        if c == "play":
            what, _, iid = v.partition(" ")
            songs = songs_of(what)
            if not songs:
                self.err = "No songs there"; self.tell(); return  # noqa: E702
            self.songs, self.what, self.order, self.fails = songs, what, [], 0
            first = next((n for n, s in enumerate(songs) if s["id"] == iid), None)
            self.mix(first)
            self.held = False
            self.watch()
            self.begin()
        elif c == "toggle":
            if self.loading: self.want = not self.want  # noqa: E701
            elif self.proc: self.want = False; self.quiet()  # noqa: E701,E702
            elif self.file: self.want = True; self.room = ""; self.watch(); self.proc or self.sound()  # noqa: E701,E702
            elif self.order: self.begin()  # noqa: E701
            else: self.do("play", "here" if local() else "all"); return  # noqa: E701,E702
        elif c == "next": self.fails = 0; self.step(1); return  # noqa: E701,E702
        elif c == "prev":
            self.fails = 0
            if self.now() > 4 or len(self.order) < 2: self.pos, was = 0.0, self.proc; self.begin()  # noqa: E701,E702
            else: self.step(-1)  # noqa: E701
            return
        elif c == "shuffle":
            self.shuffle ^= 1; self.q.conf_set("music_shuffle", self.shuffle)  # noqa: E702
            if self.order: self.mix()  # noqa: E701
        elif c == "repeat": self.repeat = (self.repeat + 1) % 3; self.q.conf_set("music_repeat", self.repeat)  # noqa: E701,E702
        elif c in ("vol", "look"):
            self.watch()
            if mix.on(): mix.set_all(self.name)  # noqa: E701
            else: self.again()  # noqa: E701
        elif c == "room":                       # lock.c: a game wants the speaker for itself
            self.quiet(); spotify.here.room(True); self.room, self.room_at = "?", time.monotonic()  # noqa: E702
            self.watch()
        elif c == "stop": self.quiet(); self.turn += 1; self.want = self.loading = False; self.pos = 0.0; self.file = None  # noqa: E701,E702
        self.tell()

    def ended(self):
        p = self.proc
        why = (p.stderr.read() or b"").decode(errors="replace")
        ran = time.monotonic() - self.t0
        at, self.pos, self.proc = self.now(), 0.0, None
        if p.returncode and ran >= 3 and at < self.len - 3:     # the earbuds went, or the speaker was taken: on from here
            self.pos = at; self.sound(); self.tell(); return  # noqa: E702
        if p.returncode and ran < 3:            # the sound is taken by something, or a broken file
            if re.search("busy|resource", why, re.I) and self.game:
                self.pos, self.room = at, self.name
                self.watch(); self.tell(); return  # noqa: E702
            self.fails += 1
            self.err = "Something else keeps the sound to itself" if re.search("busy|resource", why, re.I) else "This song cannot be played"
            if self.fails > 2 or "busy" in why.lower():
                self.want = False; self.tell(); return  # noqa: E702
            self.step(1); return  # noqa: E702
        self.fails = 0
        if self.repeat == 2: self.sound(); self.tell()  # noqa: E701,E702
        elif self.repeat or self.i + 1 < len(self.order): self.step(1)  # noqa: E701
        else: self.want = False; self.i = 0; self.file = None; self.tell()  # noqa: E701,E702

    def watch(self):
        """Is a game running? Music can be for the menu only, for games only, or quieter in games."""
        name = mix.game()
        g = bool(name)
        if self.room == "?": self.room = name or ("?" if time.monotonic() - self.room_at < 15 else ""); self.room or spotify.here.room(False)  # noqa: E701,E702
        elif self.room and self.room != name: self.room = ""; spotify.here.room(False)  # noqa: E701,E702
        where = self.q.conf("music_where", "0")
        why = ("This game keeps the sound to itself" if self.room else "Waits until the game is closed" if where == "1" and g else "Waits for a game" if where == "2" and not g
               else "Music is off in this game" if g and not mix.level(name)[0] else "")
        held = bool(why)
        new, change = name != self.name, g != self.game or held != self.held
        self.game, self.held, self.name, self.why = g, held, name, why
        if new and mix.on() and not change: mix.set_all(name)  # noqa: E701
        if change and self.want:
            self.quiet()
            if not held and self.file: self.sound()  # noqa: E701
            self.tell()

    def serve(self):
        SOCK.unlink(missing_ok=True)
        s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        os.umask(0o077); s.bind(str(SOCK)); os.umask(0o022)  # noqa: E702
        s.settimeout(.4)
        look = 0.0
        self.tell()
        threading.Thread(target=spotify.door, args=(self,), daemon=True).start()
        while True:
            try:
                c, _, v = s.recv(400).decode().partition("\t")
                with self.lock: self.do(c, v)  # noqa: E701
            except socket.timeout:
                pass
            with self.lock:
                if self.sleep() - self.slept > 1.5:        # the console slept: the same place again
                    self.slept = self.sleep(); self.again(); spotify.here.woke()  # noqa: E702
                if self.proc and self.proc.poll() is not None: self.ended()  # noqa: E701
                if (self.want or self.room) and time.monotonic() - look > 4:
                    look = time.monotonic(); self.watch()  # noqa: E702
                if self.proc or self.loading or spotify.here.busy(): self.used = time.monotonic()  # noqa: E701
                if time.monotonic() - self.used > 1200: break  # noqa: E701
        self.bye()

    def bye(self, *_):
        self.quiet()
        for f in (ON, SOCK, STATE): f.unlink(missing_ok=True)  # noqa: E701
        os._exit(0)


def alive():
    d = load(STATE, {})
    try:
        os.kill(int(d["pid"]), 0)
        return d if SOCK.exists() else {}
    except (KeyError, ValueError, OSError):
        return {}


def send(c, v=""):
    """Tells the player something; starts it when needed. Comes back when it has done it."""
    if not alive():
        subprocess.Popen([sys.executable, __file__, "serve"], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
        for _ in range(60):
            time.sleep(.1)
            if alive(): break  # noqa: E701
    was = STATE.stat().st_mtime_ns if STATE.exists() else 0
    s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    try:
        s.sendto(f"{c}\t{v}".encode(), str(SOCK))
    except OSError:
        return
    for _ in range(25 if c != "look" else 0):
        time.sleep(.05)
        if STATE.exists() and STATE.stat().st_mtime_ns != was: break  # noqa: E701


import spotify  # noqa: E402 - it needs what is above

if __name__ == "__main__":
    a = sys.argv[1:] + ["", ""]
    if a[0] == "serve":
        p = Player()
        signal.signal(signal.SIGTERM, p.bye); signal.signal(signal.SIGINT, p.bye)  # noqa: E702
        p.serve()
    elif a[0] == "refresh": refresh()  # noqa: E701
    elif a[0] == "keep": keep(a[1])  # noqa: E701
    elif a[0] == "drop": drop(a[1])  # noqa: E701
    elif a[0] == "front": front(a[1])  # noqa: E701
    elif a[0] == "mix":
        for late in (0, 6) if os.path.exists(mix.PULSE) else (0,):
            time.sleep(late); mix.set_all(mix.game())  # noqa: E702
        if alive(): send("look")  # noqa: E701
    elif a[0] == "spotify": spotify.main(a[1:])  # noqa: E701
