"""Verify real event-loop recordings independently of Qt/SDL instrumentation."""
import json
import sys
from pathlib import Path
import check
import motion
import monitor
from monitor import PROJECTS, SPF, require


def verify_notifications(r, tag):
    events=r["notifications"]
    changes=[e for e in r["ui"]["events"] if e["type"]==210 and e["receiver"]=="QApplication"]
    mode=r["round"]%3
    messages=([800]+[26]*5 if mode==0 else [800]*17 if mode==1
              else [800,794 if r["project"]=="splice-a" else 21])
    require([e[0] for e in events]==messages
            and all(r["playNs"]<=a<=b<=r["endNs"] for _,a,b in events)
            and all(a[2]<=b[1] for a,b in zip(events,events[1:])),tag+": incomplete notification sequence")
    require(len(changes)==(2 if mode==1 else 1),tag+": unexpected theme refresh count")
    expected=([0,108,177,229,270,306] if mode==0 else list(range(0,641,40)) if mode==1 else [0,40])
    offsets=[(e[1]-events[0][1])/1e6 for e in events]
    require(all(abs(a-b)<40 for a,b in zip(offsets,expected)),tag+": replay timing changed")
    if mode==2:
        require(events[-1][1]<=changes[0]["begin"]<=changes[0]["end"]<=events[-1][2],
                tag+": deferred a synchronous theme/system color change")
    else:
        if mode==1:
            require(events[0][1]+490_000_000<=changes[0]["begin"]<events[-1][1],
                    tag+": continuous changes starved theme refresh")
        require(110_000_000<=changes[-1]["begin"]-events[-1][1]<250_000_000,
                tag+": absent or early trailing refresh")


def compare(root, rounds):
    profile = (Path(__file__).parent/"loop-qt/platforms/qwindows.dll").is_file()
    dispatcher = (Path(__file__).parent/"loop-runtime/Qt6Core.dll").is_file()
    replay=(Path(__file__).parent/"fixture/monitor-theme-replay.txt").is_file()
    spec = {name: motion.layout("trim", name) for name in PROJECTS}
    require(check.read(root/"motion-spec.json") == spec, "Wrong motion inputs")
    sources = [motion.inspect(root, seg, hash_packets=False) for seg in spec["splice-a"]]
    references = {}
    for name, segments in spec.items():
        sound = bytearray()
        for (floats, _, _), seg in zip(sources, segments):
            a,b = seg["frames"]
            sound.extend(floats[a*SPF*8:b*SPF*8])
        pcm = (root/name/"program.s16le").read_bytes()
        require(sound == (root/name/"program.f32le").read_bytes()
                and len(sound)==2*len(pcm)
                and max(abs(f*32768-s) for f,s in zip(monitor.unpack(sound,"f"),monitor.unpack(pcm,"h"))) <= 2,
                f"{name}: invalid reference")
        references[name]=pcm
    tiles = [src[2] for src in sources]
    colors=(Path(__file__).parent/"fixture/monitor-color-modes.txt").exists()
    evidence = [json.loads(line) for line in (root/"loop.jsonl").read_text().splitlines()]
    require(len(evidence)==2*rounds, "Incomplete loop")
    rgb, issues = {}, []
    verified = samples = startup = max_audio_gap = 0
    last_version = 0
    for i,r in enumerate(evidence):
        name = ("splice-a","splice-b")[i//rounds]
        cut = PROJECTS[name][0]
        start, end = cut-12, cut+20
        version = r["playVersion"]
        t = r["playNs"]
        tag = f"{name}/{i%rounds}"
        require((r["project"],r["round"],r["startFrame"],r["endFrame"])==(name,i%rounds,start,end)
                and r["nextFrame"]==start and last_version < r["pausedVersion"] < version < r["nextPause"]
                and r["seekNs"] <= r["pausedNs"] < t < r["endNs"] < r["nextPausedNs"], tag+": transport")
        if i%rounds:
            previous=evidence[i-1]
            require((previous["nextPause"],previous["nextPausedNs"])==(r["pausedVersion"],r["pausedNs"])
                    and previous["endNs"]<r["seekNs"],tag+": disjoint playback rounds")
        last_version=version
        require(r.get("displayMode")==((i%rounds)%3 if colors else None),tag+": wrong monitor mode")
        a=r["audio"]
        pcm = (root/name/f"round-{i%rounds}.s16le").read_bytes()
        require(a["path"]==f"{name}/round-{i%rounds}.s16le" and a["first"]==start*SPF and a["valid"]
                and not a["underflow"] and not a["beyondLimit"] and a["pulled"] >= 32*SPF
                and len(pcm)==a["count"]*4 >= 32*SPF*4, tag+": SDL sample loss")
        require(pcm == references[name][4*a["first"]:4*(a["first"]+a["count"])],tag+": PCM differs")
        samples+=a["count"]
        startup+=a["startup"]
        max_audio_gap=max(max_audio_gap,a["maxGapNs"])
        require([e[1] for e in r["reads"]]==[-1,start,-1,start+1] and r["drawn"],tag+": preroll")
        order=[t]+[e[0] for e in r["reads"]]+[min(a["firstNs"],r["drawn"][0]["ns"])]
        require(order==sorted(order) and t<a["firstNs"]<=r["endNs"],tag+": clocks")
        ui=r["ui"]
        require(not ui["overflow"] and not ui["processEvents"]["count"] and ui["aboutToBlockToAwake"]["count"],
                tag+": not an ordinary event loop")
        # Idle waits are tracked separately and are not active dispatch time.
        if any(m["longestNs"]>=300_000_000 for k,m in enumerate(ui["nativeTotals"],1) if k!=9) or (
                ui["dispatchBeforeWait"]["longestNs"]>=300_000_000 or
                any(e["end"]-e["begin"]>=300_000_000 for e in ui["events"])):
            issues.append([tag,"active UI or window submission >=300 ms"])
        if profile:
            require(all(ui["nativeTotals"][i]["count"]>=32 for i in (2,3)),
                    tag+": missing Windows trace")
        if dispatcher:
            require(len(ui["nativeTotals"])==10 and all(ui["nativeTotals"][i]["count"] for i in (6,8,9)),
                    tag+": missing Win32 event dispatcher trace")
        require(("notifications" in r)==replay,tag+": wrong replay mode")
        if replay:
            verify_notifications(r,tag)
        images=motion.visuals(r,cut,spec[name],tiles)
        timeline=[]
        expected=list(range(start,end))
        for stage in ("published","taken","drawn"):
            rows=r[stage]
            require(all(x["version"]==version and t<=x["ns"]<=r["endNs"] for x in rows)
                    and all(u["ns"]<=v["ns"] and u["serial"]<v["serial"] for u,v in zip(rows,rows[1:])),
                    tag+": stale/out-of-order "+stage)
            rows=[x for x in rows if x["position"]<end]
            if [x["position"] for x in rows]!=expected:
                issues.append([tag,stage,[x["position"] for x in rows]])
            timeline.append(rows)
        if images["played"]!=expected or any(len(stage)!=len(expected) for stage in timeline):
            issues.append([tag,"images",images["played"]])
            continue
        for stage in timeline:
            times=[t]+[x["ns"] for x in stage]
            if any(b-a>=300_000_000 for a,b in zip(times,times[1:])):
                issues.append([tag,"interval >=300 ms",times])
        for image in r["paints"]:
            key = name,image["position"]
            require(rgb.setdefault(key,image["rgb"])==image["rgb"],tag+": inconsistent RGB")
        for j,(pub,take,draw,pixels) in enumerate(zip(*timeline,r["paints"][1:])):
            require(pub["serial"]==take["serial"]==draw["serial"]==pixels["serial"]
                    and pub["ns"]<=take["ns"]<=draw["ns"]
                    and (not j or timeline[2][j-1]["ns"]<=take["ns"]),tag+": paint order")
            if draw["ns"]-pub["ns"]>=300_000_000:
                issues.append([tag,"publish to draw >=300 ms",pub["position"]])
            verified+=1
    check.write(root/"loop-check.json",dict(rounds=rounds,frames=verified,samplesPerChannel=samples,
                                          startupSamples=startup,maxPullGapNs=max_audio_gap,
                                          issues=issues,profile=profile,replay=replay))
    require(not issues,str(issues[:3]))


if __name__=="__main__":
    compare(Path(sys.argv[1]),int(sys.argv[2]))
