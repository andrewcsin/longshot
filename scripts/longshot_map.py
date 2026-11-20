"""A live map of the game on this PC: Link's place, facing and trail on the map he is in, drawn in a browser page served
on 127.0.0.1 from the control bridge's oot samples (docs/dev/reference/control-bridge.md, subscribe). A prototype: no map pictures (they would
be made from the game; none are shipped), only the ground Link has walked, seen from above.

    HOS_CONTROL=<socket> python -I scripts/longshot_map.py [--port 8765] [--every 6] [--trail 4000]
    python -I scripts/longshot_map.py --sock PATH          (instead of $HOS_CONTROL; --run DIR: a longshot_ctl run)
    ... --game DIR [--save DIR | --longshot DIR] [--profile ID] [--slot N]   the collectibles and the 100% too

With --game (or LONGSHOT_GAME) the map also marks the area's chests, Gold Skulltulas, heart pieces and heart containers,
collected or not, and shows how near the save is to 100%, from scripts/longshot_save_editor.py's catalogue of your own game
files and save (docs/dev/reference/save-editor.md; it needs zstd: Python 3.14, or `pip install zstandard`). A chest's or a heart piece's
flag is read live from the bridge; Gold Skulltulas and the other heart pieces are 64-bit keys the bridge does not read, so
they and the 100% come from the slot's progress.sav as the game last wrote it (the newest slot unless --slot), read again
whenever the file changes. Without --game: standard library only.

Then open http://127.0.0.1:8765/ . The page reads /state (the latest sample, the map's trail, every map visited, the
collectibles) and /events (the same, pushed as server-sent events). The server listens on the loopback address only: the
samples carry the whole save's state the bridge can read and the markers come from the game's files, so both stay on this
PC (docs/dev/reference/control-bridge.md#security).

Exit status: 0 stopped (Ctrl+C), 2 no game or bad usage. When the game goes away the page keeps the last sample and the
script tries the socket again every two seconds.
"""
import argparse
import collections
import datetime
import importlib.util
import json
import math
import os
import re
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

LOOPBACK = ("127.0.0.1", "::1", "localhost")
MARKER_CATS = ("chests", "skulltulas", "heart-pieces", "heart-containers")   # (the save editor's categories with a place)
WHERE = re.compile(r"(-?\d+(?:\.\d+)?), (-?\d+(?:\.\d+)?), (-?\d+(?:\.\d+)?)$")   # (its "x, y, z", in metres)
MAX_FLAGS = 64                                                                 # (the bridge's flags per subscription)


def sibling(name):
    """scripts/<name>.py, beside this file (python -I puts no script folder on sys.path)"""
    spec = importlib.util.spec_from_file_location(name, Path(__file__).resolve().with_name(name + ".py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def ctl_module():
    return sibling("longshot_ctl")


def flag_name(h):
    return "0x%08x" % h


def finite(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v)


def clean(v):
    """v with NaN and infinities as None: the page's JSON.parse reads no NaN (the bridge sends null; a client may not)"""
    if isinstance(v, float) and not math.isfinite(v):
        return None
    if isinstance(v, dict):
        return {k: clean(x) for k, x in v.items()}
    if isinstance(v, list):
        return [clean(x) for x in v]
    return v


class Collectibles:
    """The chests, Gold Skulltulas, heart pieces and heart containers of each area with their places, and how much of
    everything the save has (its 100%): the save editor's catalogue (scripts/longshot_save_editor.py, read from the
    player's own game files) and the newest slot of the save folder. A Bool flag (a chest, some heart pieces) is taken
    live from the bridge when the sample carries it; everything else from the save file as the game last wrote it.

    The catalogue keys its entries by area (KokiriForest), not by map (KokiriForest_Child): both ages' maps of an area
    show the area's markers."""

    def __init__(self, editor, game, folder, slot=None):
        self.ed, self.game, self.folder, self.fixed = editor, game, folder, slot
        self.cat = game.catalogue
        self.lock = threading.Lock()
        self.markers = collections.defaultdict(list)      # area -> [(entry, x, y, z)]
        self.entries = collections.defaultdict(list)      # area -> [entry] of MARKER_CATS, placed or not
        for c in MARKER_CATS:
            for e in self.cat.cats[c].entries if c in self.cat.cats else ():
                self.entries[e.area].append(e)
                m = WHERE.search(getattr(e, "where", None) or "")
                if m:
                    self.markers[e.area].append((e, float(m.group(1)), float(m.group(2)), float(m.group(3))))
        self.slot = self.stamp = None
        self.base = {"have": 0, "of": 0}

    def area(self, banc):
        return self.ed.area_of(banc) if isinstance(banc, str) and banc else None

    def flags_for(self, banc):
        """The bridge's names of the live Bool flags of the area's markers: at most MAX_FLAGS"""
        out = []
        for e, *_ in self.markers.get(self.area(banc), ()):
            if isinstance(e, self.ed.FlagEntry) and flag_name(e.flag) not in out:
                out.append(flag_name(e.flag))
        return out[:MAX_FLAGS]

    def slot_path(self):
        """(slot number, progress.sav): the fixed slot, or the one written last"""
        nums = [self.fixed] if self.fixed is not None else self.ed.slot_numbers(self.folder)
        best = None
        for n in nums:
            path = os.path.join(self.folder, "slot_%02d" % n, "progress.sav")
            try:
                t = os.stat(path).st_mtime_ns
            except OSError:
                continue
            if best is None or t > best[2]:
                best = (n, path, t)
        return best

    def refresh(self):
        """The slot read again when it is another or its file changed: True when it was"""
        found = self.slot_path()
        stamp = found and (found[0], found[2])
        if stamp == self.stamp:
            return False
        slot = None
        if found:
            try:
                slot = self.ed.Slot(self.folder, found[0], self.game)
            except (self.ed.Fail, OSError, ValueError) as e:   # (a file the game is writing: read at the next change)
                print("live map: %s: %s" % (found[1], e), file=sys.stderr)
                return False
        base = {"have": 0, "of": 0}
        if slot and slot.progress is not None:
            for c in self.cat.cats.values():
                if c.counted:
                    for e in c.entries:
                        h = e.have(slot.progress)
                        if h is not None:
                            base["have"] += h
                            base["of"] += e.size(slot.progress)
        with self.lock:
            self.slot, self.stamp, self.base = slot, stamp, base
        return True

    def view(self, banc, live):
        """What the page draws for map banc, with live = the sample's flags ({"0x...": value})"""
        with self.lock:
            slot, base = self.slot, dict(self.base)
        sav = slot.progress if slot else None
        live = live if isinstance(live, dict) else {}
        area = self.area(banc)

        def saved(e):
            return e.have(sav) if sav is not None else None

        def have(e):
            if isinstance(e, self.ed.FlagEntry) and live.get(flag_name(e.flag)) is not None:
                return int(bool(live[flag_name(e.flag)]))
            return saved(e)

        delta = 0   # (live flags the save does not have yet, or no longer)
        for e, *_ in self.markers.get(area, ()):
            h, s0 = have(e), saved(e)
            if h is not None and s0 is not None and self.cat.cats[e.cat].counted:
                delta += h - s0
        counts = collections.OrderedDict()
        for e in self.entries.get(area, ()):
            row = counts.setdefault(e.cat, {"cat": e.cat, "title": self.cat.cats[e.cat].title, "have": 0, "of": 0})
            h = have(e)
            row["have"] += h or 0
            row["of"] += 1
        done = base["have"] + delta
        saved_at = None
        if slot is not None and self.stamp:
            saved_at = datetime.datetime.fromtimestamp(self.stamp[1] / 1e9).isoformat(timespec="seconds")
        return {
            "area": area,
            "markers": [{"cat": e.cat, "label": e.label, "x": x, "y": y, "z": z, "have": have(e),
                         "live": isinstance(e, self.ed.FlagEntry) and live.get(flag_name(e.flag)) is not None}
                        for e, x, y, z in self.markers.get(area, ())],
            "counts": list(counts.values()),
            "complete": {"have": done, "of": base["of"],
                         "percent": round(100.0 * done / base["of"], 1) if base["of"] else None},
            "slot": slot.name if slot else None,
            "saved": saved_at,
        }


class Track:
    """What the page shows: the latest sample, and per map the points Link stood on (x, z in metres, from above)"""

    def __init__(self, trail=4000, step=0.25, collect=None):
        self.trail, self.step, self.collect = trail, step, collect
        self.lock = threading.Condition()
        self.version = 0
        self.sample = None
        self.maps = {}          # map name -> [[x, z], ...], oldest first
        self.connected = False

    def add(self, game):
        """One oot sample's game object. A point is kept when Link moved at least `step` metres from the last kept one"""
        game = clean(game)
        with self.lock:
            self.sample = game
            name, pos = game.get("map"), game.get("pos")
            if isinstance(name, str) and name and not game.get("loading") and isinstance(pos, list) and len(pos) == 3 \
                    and all(finite(v) for v in pos):
                pts = self.maps.setdefault(name, [])
                x, z = pos[0], pos[2]
                if not pts or math.hypot(x - pts[-1][0], z - pts[-1][1]) >= self.step:
                    pts.append([round(x, 3), round(z, 3)])
                    del pts[:-self.trail]
            self.version += 1
            self.lock.notify_all()

    def set_connected(self, on):
        with self.lock:
            if self.connected != on:
                self.connected = on
                self.version += 1
                self.lock.notify_all()

    def bump(self):
        """Something besides a sample changed (the save file)"""
        with self.lock:
            self.version += 1
            self.lock.notify_all()

    def view(self):
        with self.lock:
            name = self.sample.get("map") if self.sample else None
            version, out = self.version, {
                "connected": self.connected,
                "game": self.sample,
                "trail": self.maps.get(name, []) if isinstance(name, str) else [],
                "maps": sorted(self.maps),
            }
            flags = self.sample.get("flags") if self.sample else None
        out["collect"] = self.collect.view(name, flags) if self.collect else None
        return version, out

    def wait(self, after, timeout):
        with self.lock:
            self.lock.wait_for(lambda: self.version != after, timeout)
        return self.view()


def follow(ctl, path_args, track, every, stop):
    """The bridge's oot samples into track, connecting again after the game goes away, until stop is set"""
    said = None
    while not stop.is_set():
        try:
            b = ctl.connect(path_args, timeout=5.0)
        except ctl.Failed as e:
            if said != str(e):
                print("live map: %s; trying again every 2 s" % e, file=sys.stderr)
                said = str(e)
            stop.wait(2)
            continue
        said = None
        try:
            ctl.check(b.request("subscribe", events=["oot"], every=every))
            track.set_connected(True)
            print("live map: following the game", file=sys.stderr)
            flags = []
            while not stop.is_set():
                try:
                    msg = b.line(1.0)
                except ctl.Failed:   # (no sample this second: a pause, a load, the title)
                    continue
                if msg is None:
                    break
                if msg.get("event") == "oot" and isinstance(msg.get("game"), dict):
                    track.add(msg["game"])
                    want = track.collect.flags_for(msg["game"].get("map")) if track.collect else []
                    if want != flags:   # (another area: its chests' flags; the samples meanwhile are dropped)
                        args = {"flags": want} if want else {}
                        ctl.check(b.request("subscribe", events=["oot"], every=every, **args))
                        flags = want
        except (ctl.Failed, OSError, ValueError) as e:
            print("live map: %s" % e, file=sys.stderr)
        finally:
            track.set_connected(False)
            b.close()
        stop.wait(2)


def watch_save(collect, track, stop):
    """The save read again every 2 s when its file changed"""
    while not stop.is_set():
        try:
            if collect.refresh():
                track.bump()
        except Exception as e:   # (a damaged file must not end the map)
            print("live map: the save: %s" % e, file=sys.stderr)
        stop.wait(2)


PAGE = r"""<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Longshot live map</title>
<style>
:root{--bg:#f6f5f1;--fg:#1d1d1b;--muted:#6b6a65;--line:#d9d6cc;--trail:#3a7d5c;--link:#c2410c;
  --chests:#a16207;--skulltulas:#7c3aed;--heart-pieces:#db2777;--heart-containers:#dc2626}
@media (prefers-color-scheme:dark){:root{--bg:#141413;--fg:#ecebe6;--muted:#9a9890;--line:#33322e;--trail:#6fbf93;
  --link:#fb923c;--chests:#eab308;--skulltulas:#a78bfa;--heart-pieces:#f472b6;--heart-containers:#f87171}}
html,body{margin:0;height:100%;background:var(--bg);color:var(--fg);font:14px/1.4 system-ui,sans-serif}
body{display:flex;flex-direction:column}
header{display:flex;flex-wrap:wrap;gap:4px 16px;align-items:baseline;padding:10px 16px;border-bottom:1px solid var(--line)}
h1{font-size:15px;margin:0}#map{font-weight:600}.m{color:var(--muted)}
#dot{display:inline-block;width:8px;height:8px;border-radius:50%;background:var(--muted);margin-right:6px}
#dot.on{background:var(--trail)}#pct{font-weight:600;font-variant-numeric:tabular-nums}
#legend{display:flex;flex-wrap:wrap;gap:4px 14px;padding:6px 16px;border-bottom:1px solid var(--line);font-variant-numeric:tabular-nums}
#legend:empty{display:none}#legend span{display:inline-flex;align-items:center;gap:6px}
#legend svg{width:12px;height:12px;flex:none}svg#v{flex:1;width:100%;min-height:0}
</style></head><body>
<header><h1><span id="dot"></span>Live map</h1><span id="map">waiting for the game</span>
<span class="m" id="info"></span><span id="pct"></span><span class="m" id="save"></span></header>
<div id="legend"></div>
<svg id="v" xmlns="http://www.w3.org/2000/svg"></svg>
<script>
const v=document.getElementById('v'),$=id=>document.getElementById(id);
const esc=t=>String(t).replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]));
// a marker's shape by category: chest square, Skulltula diamond, heart piece circle, heart container ring-and-dot
function shape(cat,x,y,r,filled,title){
  const c=`var(--${cat})`,f=filled?c:'none',o=filled?1:.45,w=r*.35,t=title?`<title>${esc(title)}</title>`:'';
  const a=`fill="${f}" stroke="${c}" stroke-width="${w}" opacity="${o}"`;
  if(cat==='chests')return `<rect x="${x-r}" y="${y-r*.8}" width="${2*r}" height="${1.6*r}" rx="${r*.2}" ${a}>${t}</rect>`;
  if(cat==='skulltulas')return `<path d="M${x} ${y-r}L${x+r} ${y}L${x} ${y+r}L${x-r} ${y}Z" ${a}>${t}</path>`;
  if(cat==='heart-containers')return `<g opacity="${o}"><circle cx="${x}" cy="${y}" r="${r}" fill="none" stroke="${c}" stroke-width="${w}"/><circle cx="${x}" cy="${y}" r="${r*.45}" fill="${c}"/>${t}</g>`;
  return `<circle cx="${x}" cy="${y}" r="${r*.85}" ${a}>${t}</circle>`;
}
function draw(s){
  $('dot').className=s.connected?'on':'';
  const g=s.game,c=s.collect;
  $('map').textContent=g&&g.map?g.map:(s.connected?'no sample yet':'waiting for the game');
  const bits=[];
  if(g){if(g.age)bits.push(g.age);if(g.life!=null&&g.max_life)bits.push((g.life/4)+'/'+(g.max_life/4)+' hearts');
    if(g.pos)bits.push(g.pos.map(n=>n==null?'?':n.toFixed(1)).join(', ')+' m');if(g.loading)bits.push('loading');}
  bits.push(s.maps.length+' maps visited');
  $('info').textContent=bits.join(' · ');
  $('pct').textContent=c&&c.complete&&c.complete.percent!=null?`${c.complete.percent}% complete (${c.complete.have}/${c.complete.of})`:'';
  $('save').textContent=c&&c.slot?`${c.slot}, saved ${c.saved?c.saved.replace('T',' '):'?'}`:(c?'no save slot found':'');
  $('legend').innerHTML=c?c.counts.map(r=>`<span><svg viewBox="-1.4 -1.4 2.8 2.8">${shape(r.cat,0,0,1,true)}</svg>${esc(r.title)} ${r.have}/${r.of}</span>`).join(''):'';
  const marks=c?c.markers:[];
  const pts=s.trail.slice();const here=g&&g.pos&&g.pos[0]!=null&&g.pos[2]!=null?[g.pos[0],g.pos[2]]:null;
  if(here)pts.push(here);for(const m of marks)pts.push([m.x,m.z]);
  if(!pts.length){v.innerHTML='';return;}
  let x0=Infinity,x1=-Infinity,z0=Infinity,z1=-Infinity;
  for(const[x,z]of pts){x0=Math.min(x0,x);x1=Math.max(x1,x);z0=Math.min(z0,z);z1=Math.max(z1,z);}
  const pad=Math.max(5,(x1-x0)*0.08,(z1-z0)*0.08);x0-=pad;x1+=pad;z0-=pad;z1+=pad;
  const w=x1-x0,h=z1-z0,u=Math.max(w,h)/120;
  v.setAttribute('viewBox',`${x0} ${z0} ${w} ${h}`);
  const line=s.trail.map(([x,z])=>`${x},${z}`).join(' ');
  let out=`<polyline points="${line}" fill="none" stroke="var(--trail)" stroke-width="${u}" stroke-linejoin="round" stroke-linecap="round" opacity=".85"/>`;
  // missing ones filled, collected ones as outlines; unknown (no save) outlined too
  for(const m of marks)out+=shape(m.cat,m.x,m.z,u*2.2,m.have===0,m.label+(m.have?' (collected)':m.have===0?' (missing)':'')+(m.live?'':' · from the save'));
  if(here){const a=(g.facing||0)*Math.PI/180,dx=Math.sin(a),dz=Math.cos(a),r=u*3;
    out+=`<line x1="${here[0]}" y1="${here[1]}" x2="${here[0]+dx*r*2.4}" y2="${here[1]+dz*r*2.4}" stroke="var(--link)" stroke-width="${u}" stroke-linecap="round"/>`+
         `<circle cx="${here[0]}" cy="${here[1]}" r="${r}" fill="var(--link)"/>`;}
  v.innerHTML=out;
}
fetch('/state').then(r=>r.json()).then(draw).catch(()=>{});
const es=new EventSource('/events');es.onmessage=e=>draw(JSON.parse(e.data));
</script></body></html>
"""


def handler_for(track, stop):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def send(self, code, kind, body):
            self.send_response(code)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            if self.path == "/":
                return self.send(200, "text/html; charset=utf-8", PAGE.encode())
            if self.path == "/state":
                return self.send(200, "application/json", json.dumps(track.view()[1], allow_nan=False).encode())
            if self.path != "/events":
                return self.send(404, "text/plain", b"not found\n")
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            version = None
            try:
                while not stop.is_set():
                    new, view = track.wait(version, 15)
                    data = ("data: %s\n\n" % json.dumps(view, allow_nan=False)) if new != version else ": still here\n\n"
                    version = new
                    self.wfile.write(data.encode())
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError):
                pass

    return Handler


def serve(track, host, port, stop):
    """The page's server, started on its own thread; (server, the port it got)"""
    if host not in LOOPBACK:
        raise ValueError("the live map listens on this PC only (127.0.0.1, ::1): %s is not one" % host)
    cls = ThreadingHTTPServer
    if ":" in host:
        import socket

        class V6(ThreadingHTTPServer):
            address_family = socket.AF_INET6
        cls = V6
    srv = cls((host, port), handler_for(track, stop))
    srv.daemon_threads = True
    threading.Thread(target=srv.serve_forever, name="live-map-http", daemon=True).start()
    return srv, srv.server_address[1]


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--sock", help="the bridge's socket (default $HOS_CONTROL)")
    p.add_argument("--run", help="a longshot_ctl.py run folder, instead of a socket")
    p.add_argument("--host", default="127.0.0.1", help="127.0.0.1 (default) or ::1: never another address")
    p.add_argument("--port", type=int, default=8765, help="the page's port (0: any free one)")
    p.add_argument("--every", type=int, default=6, help="frames between samples (1 to 216000, default 6: 10 a second)")
    p.add_argument("--trail", type=int, default=4000, help="points kept per map (default 4000)")
    p.add_argument("--game", help="your game folder (with romfs), or LONGSHOT_GAME: the collectibles and the 100%%")
    p.add_argument("--language", help="the game's text language for names (default USen)")
    p.add_argument("--save", help="the save folder to read (default Longshot's)")
    p.add_argument("--longshot", help="Longshot's data folder, where its saves are")
    p.add_argument("--profile", help="the user id folder, when the save has several")
    p.add_argument("--slot", help="the slot to read (default the one written last)")
    a = p.parse_args(argv)
    if not 1 <= a.every <= 216000 or a.trail < 1:
        p.error("--every: 1 to 216000; --trail: at least 1")
    ctl = ctl_module()
    stop = threading.Event()
    collect = None
    if a.game or os.environ.get("LONGSHOT_GAME"):
        try:
            ed = sibling("longshot_save_editor")
        except ImportError as e:
            print("live map: the collectibles need the save editor and zstd: %s" % e, file=sys.stderr)
            return 2
        try:
            game = ed.need_game(a)
            folder = ed.open_save(a)[0]
            collect = Collectibles(ed, game, folder, ed.parse_slot(a.slot) if a.slot else None)
            collect.refresh()
        except ed.Fail as e:
            print("live map: %s" % e, file=sys.stderr)
            return 2
        n = sum(len(v) for v in collect.markers.values())
        print("live map: %d placed collectibles in %d areas; save %s" % (n, len(collect.markers), folder), file=sys.stderr)
    track = Track(a.trail, collect=collect)
    try:
        srv, port = serve(track, a.host, a.port, stop)
    except (ValueError, OSError) as e:
        print("live map: %s" % e, file=sys.stderr)
        return 2
    url = "http://%s:%d/" % ("[%s]" % a.host if ":" in a.host else a.host, port)
    print(url, flush=True)
    worker = threading.Thread(target=follow, args=(ctl, a, track, a.every, stop), name="live-map-bridge", daemon=True)
    worker.start()
    if collect:
        threading.Thread(target=watch_save, args=(collect, track, stop), name="live-map-save", daemon=True).start()
    try:
        while worker.is_alive():
            worker.join(0.5)
    except KeyboardInterrupt:
        pass
    finally:
        stop.set()
        srv.shutdown()
    return 0


if __name__ == "__main__":
    sys.exit(main())
