"""The game and the music each with a volume of their own (sound/mixer.conf). Used by the page "Mix", the player and the panel at the start of a game.
Not one game is asked to do anything: what it plays goes through a control of the sound card that is turned here."""
import glob, json, math, os, re, subprocess, sys  # noqa: E401
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "_lib"))
import qpl  # noqa: E402
SOUND = Path(os.environ.get("QP_SOUNDDIR", qpl.ROOT / "sound"))
ON = qpl.CONF.with_name("mixer.conf")           # the sound library looks for this one
MIXES = qpl.CONF.with_name("mixes.json")        # {game: [music, game]}
ENV = dict(os.environ, ALSA_CONFIG_PATH=f"/usr/share/alsa/alsa.conf:{SOUND / 'asound.conf'}")
PULSE = os.environ.get("QP_PULSE", "/run/user/1000/pulse/native")


def game():
    """The name of what is played, "" in the menu. A game that runs as root is only seen by the panel's service, which writes it down."""
    p = qpl.playing()
    if p.get("running"): return p.get("name") or "game"  # noqa: E701
    try:
        return (Path(os.environ.get("QP_SHM", "/dev/shm")) / "quickpanel.game").read_text()
    except OSError:
        return ""


def on(): return ON.exists()


def enable():
    """With the first song. From the next start of a game on, both go through the mixer."""
    if qpl.conf("music_mixer", "1") == "1" and not on() and (SOUND / "mixer.conf").exists():
        ON.parent.mkdir(parents=True, exist_ok=True)
        ON.write_text(f"<{SOUND / 'mixer.conf'}>\n")


def disable():
    ON.unlink(missing_ok=True)


def out(*a, **k):
    try:
        return subprocess.run(a, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, timeout=8, env=ENV, **k)
    except (OSError, subprocess.SubprocessError):
        return None


def step(v):
    """0..100 as the ear hears it -> the control's 0..255, where each step is a fifth of a decibel."""
    return 0 if v <= 0 else max(1, round(255 * (1 + 40 * math.log10(min(v, 100) / 100) / 51)))


def turn(who, v):
    """who: Game or Music"""
    c = ["amixer", "-q", "-c", "0", "cset", f"name=QP {who} Playback Volume", f"{step(v)},{step(v)}"]
    r = out(*c)
    if r is None or r.returncode:              # not there before the first sound since the console started
        out("aplay", "-q", "-D", f"qp_make_{who.lower()}", "-f", "S16_LE", "-c", "2", "-r", "44100", "/dev/null")
        out(*c)
    if who == "Game" and os.path.exists(PULSE):        # earbuds: games that talk to the sound server without going through ours
        t = out("pactl", f"--server=unix:{PULSE}", "list", "sink-inputs")
        for b in (t.stdout if t else "").split("Sink Input #")[1:]:
            n = re.search(r'application\.name = "([^"]*)"', b)
            if n and not n[1].startswith("ALSA plug-in"):
                out("pactl", f"--server=unix:{PULSE}", "set-sink-input-volume", b.split()[0], f"{v}%")


def shared():
    """Does what plays now go through the mixer? None: the speaker is free."""
    if os.path.exists(PULSE): return True  # noqa: E701
    for f in glob.glob(os.environ.get("QP_ASOUND", "/proc/asound") + "/card*/pcm*p/sub*/hw_params"):
        try:
            t = Path(f).read_text()
        except OSError:
            continue
        if "buffer_size" in t:
            return all(x in t for x in ("access: MMAP", "period_size: 1024\n", "buffer_size: 4096", "rate: 48000"))
    return None


def _mixes():
    try:
        return json.loads(MIXES.read_text())
    except (OSError, ValueError):
        return {}


def level(game):
    """(music, game), 0..100 each. Without its own mix a game gets the music a little softer, as before."""
    vol = max(0, min(100, int(qpl.conf("music_vol", "40") or 40)))
    if not game: return vol, 100  # noqa: E701
    m = _mixes().get(game)
    return (m[0], m[1]) if m else (round(vol * .45) if qpl.conf("music_quiet", "1") == "1" else vol, 100)


def own(game): return game in _mixes()


def keep(game, m, g):
    d = _mixes()
    if m is None: d.pop(game, None)  # noqa: E701
    else: d[game] = [int(m), int(g)]  # noqa: E701
    MIXES.parent.mkdir(parents=True, exist_ok=True)
    t = MIXES.with_suffix(".new"); t.write_text(json.dumps(d)); t.replace(MIXES)  # noqa: E702


def set_all(game):
    if on():
        m, g = level(game)
        turn("Music", m); turn("Game", g)  # noqa: E702
