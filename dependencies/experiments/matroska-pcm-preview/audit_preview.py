"""Audit paired fresh-editor timing, presented frames, and PCM correctness."""
from argparse import ArgumentParser
from collections import defaultdict
from hashlib import file_digest
from pathlib import Path
from statistics import median
import json


def load(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def sha(path):
    with path.open("rb") as f:
        return file_digest(f, "sha256").hexdigest().upper()


def check_report(directory, state, entry):
    arm = entry["arm"]
    report = load(directory / (entry["id"] + ".json"))
    assert report["arm"] == arm and report["mode"] == entry["mode"]
    assert report["context"]["session"] == state["session"]
    assert report["status"] == entry["status"]
    assert entry["code"] == (0 if report["status"] == "passed" else 3)
    assert sha(Path(report["avPlugin"])) == state["modules"][arm]
    assert sha(Path(report["sdlPlugin"])) == state["modules"]["sdlObserver"]
    expected_ff = state.get("dailyAvformat",state["avformat"]) if arm=="baseline" else state["avformat"]
    assert sha(Path(report["avformat"])) == expected_ff
    if "dailyAvformat" in state:
        assert report["status"]=="passed" and entry["code"]==0
    assert (arm == "baseline" and report["status"] == "pcm-mismatch") or report["status"] == "passed"
    return report


def audit(directory):
    state = load(directory / "run.json")
    assert state["protocol"] == 2 and state["session"] > 0 and state.get("ended")
    assert sha(directory.parent/"ff/bin/matroska-preview-benchmark.exe") == state["exe"]
    if "dailyAvformat" in state:
        gate=Path(state["correctnessReport"])
        assert state["status"]=="passed" and sha(gate)==state["correctnessSha256"]
        checked=load(gate)
        assert checked["status"]=="passed" and checked["exe"]==state["exe"]
        assert checked["dailyAvformat"]==state["dailyAvformat"] and checked["fallbackAvformat"]==state["avformat"]
    endpoints = ("releasePaintMs","releaseAudioMs","releasePlayMs","playAudioMs","releaseRollingPaintMs")
    times, images, errors, lifecycle = defaultdict(list), defaultdict(set), [], defaultdict(list)
    pcm = {arm:dict(checks=0,valid=0,silent=0,exact=0,maxDeviceError=0)
           for arm in ("baseline","candidate")}
    coverage = set()
    for entry in state["runs"]:
        arm, mode, run = entry["arm"], entry["mode"], entry["pass"]
        tag = arm,mode,run
        assert tag not in coverage
        coverage.add(tag)
        r = check_report(directory,state,entry)
        rows = r["measurements"]
        if mode in ("timing","path"):
            assert [(x["fixture"],x["frame"]) for x in rows] == [
                (f,p) for f in ("continuous","sparse") for p in (14400,28770)]
        if mode == "path":
            assert all(row["fallbacks"]==0 and ((row["headersNearTarget"]>0) if arm=="candidate"
                       else row["headersAfterRelease"]==0) for row in rows)
        if mode == "windows":
            assert len(rows)==44
            for fx in ("continuous","sparse"):
                for rate in (44100,48000):
                    assert [x["frame"] for x in rows if x["fixture"]==fx and x["pcm"]["rate"]==rate] == [
                        0,90,91,14400,28650,28651,28770,28799,30,28769,28770]
        if mode == "fallback":
            assert len(rows)==8 and all(x["pcm"]["passed"] for x in rows)
            assert r["fallbackCount"] == (1 if arm=="candidate" else 0)
            if arm=="candidate": assert r["headersBeforeFallback"]>0
        if mode == "gap":
            assert len(rows)==12
            assert [x["case"] for x in rows[:4]]==["gap-retarget","sdl-after-retarget","gap-close","cancel-index"]
            assert [x["frame"] for x in rows[4:]]==[p for p in (28770,30,14400,28650) for _ in range(2)]
        for row in rows:
            kind = row["case"]
            if kind == "release":
                assert row["firstSample"]==row["frame"]*1600 and row["playingVersion"]>row["pausedVersion"]
                assert row["rollingFrame"]>=row["frame"]
                assert 0 < row["releasePaintMs"] <= row["releasePlayMs"] < row["releaseAudioMs"]
                assert 0 < row["playAudioMs"] and row["releaseRollingPaintMs"] >= row["releasePlayMs"]
                if "dailyAvformat" in state:
                    assert row["rollingFrame"]==row["frame"] and row["rollingImage"]==row["image"]
                images[row["frame"]].add(row["image"])
                if run.startswith("round"):
                    for key in endpoints:
                        times[arm,row["fixture"],row["frame"],key].append(row[key])
            if kind in ("gap-close","gap-retarget"):
                gate = row["gate"]
                assert not gate["gateTimedOut"] and 480000<=gate["heldAtAudioPtsMs"]<=481000
                assert gate["furthestAudioPtsMs"]<481100 and gate["subsequentBlocks"]<=1
                assert row["retiredDeviceSamples"]==0 and row["finalVersion"]>row["oldVersion"]
                if "dailyAvformat" in state: assert gate["heldHeader"]==(arm=="candidate")
                lifecycle[arm+"/"+kind].append(dict(ms=row["ms"],heldMs=gate["heldAtAudioPtsMs"],
                    lastMs=gate["furthestAudioPtsMs"],subsequentBlocks=gate["subsequentBlocks"]))
            if kind=="cancel-index":
                assert 480000<=row["stopPts"]<=481000
                assert (row["headers"]>0)==(arm=="candidate")
            if "pcm" not in row:
                continue
            q = row["pcm"]
            metrics = pcm[arm]
            metrics["checks"]+=1
            if not q["passed"]:
                assert arm=="baseline" and row.get("fixture","sparse")=="sparse"
                assert row["frame"] in (90,91,14400,28650,28651)
                errors.append(dict(id=entry["id"],case=kind,frame=row["frame"],rate=q["rate"],peakError=q["maxError"]))
                continue
            assert (q["peak"] and q["lag"]==0) or (q["lag"] is None and q["maxError"]==0)
            metrics["valid"]+=1
            metrics["silent"]+=q["peak"]==0
            metrics["exact"]+=q["maxError"]==0
            if kind in ("release","sdl-after-retarget"):
                metrics["maxDeviceError"]=max(metrics["maxDeviceError"],q["maxError"])
    expected = {(a,"timing",w) for a in pcm for w in ("warmup","round1","round2","round3")}
    expected.update((a,mode,"check1") for a in pcm for mode in ("windows","fallback"))
    if "dailyAvformat" in state:
        expected.update((arm,"path","check1") for arm in pcm)
    expected.update((a,"gap","check"+str(n)) for a in pcm for n in range(1,4))
    assert coverage==expected and all(len(v)==1 for v in images.values()) and len(images)==2
    assert all(len(v)==3 for v in lifecycle.values()) and len(lifecycle)==4
    comparison = {}
    for fx in ("continuous","sparse"):
        for frame in (14400,28770):
            values = {}
            for key in endpoints:
                a,b = (times[arm,fx,frame,key] for arm in pcm)
                assert len(a)==len(b)==3 and min(a+b)>0
                values[key]={"baseline":a,"candidate":b,"baselineMedian":median(a),"candidateMedian":median(b),
                             "candidateFasterPairs":sum(y<x for x,y in zip(a,b))}
            comparison[f"{fx}/{frame}"]=values
    return dict(session=state["session"],conditions=state["cache"],exe=state["exe"],avformat=state["avformat"],
                modules=state["modules"],pcm=pcm,baselineMismatches=errors,release=comparison,
                images={k:v.pop() for k,v in images.items()},lifecycle=lifecycle)


def combine(first, second):
    a,b = audit(first),audit(second)
    manifest1,manifest2 = load(first/"run.json"),load(second/"run.json")
    assert not manifest1.get("reverseOrder") and manifest2["reverseOrder"]
    for k in ("inputs","exe","avformat","modules","session","sid"):
        assert manifest1[k] == manifest2[k]
    for k in ("dailyAvformat","correctnessSha256"):
        assert manifest1.get(k)==manifest2.get(k)
    assert a["images"] == b["images"]
    if "dailyAvformat" in manifest1:
        a["dailyAvformat"]=manifest1["dailyAvformat"]
        a["correctnessSha256"]=manifest1["correctnessSha256"]
    for run in ("round1","round2","round3"):
        orders=[[x["arm"] for x in m["runs"] if x["pass"]==run] for m in (manifest1,manifest2)]
        assert orders[0]==orders[1][::-1]
    for key,metrics in a["release"].items():
        for metric,values in metrics.items():
            other=b["release"][key][metric]
            for arm in ("baseline","candidate"):
                values[arm]+=other[arm]
                values[arm+"Median"]=median(values[arm])
            values["candidateFasterPairs"]+=other["candidateFasterPairs"]
            values["pairedDeltaMedianMs"]=median(y-x for x,y in zip(values["baseline"],values["candidate"]))
    for arm in a["pcm"]:
        for field in a["pcm"][arm]:
            if field == "maxDeviceError":
                a["pcm"][arm][field]=max(a["pcm"][arm][field],b["pcm"][arm][field])
            else:
                a["pcm"][arm][field]+=b["pcm"][arm][field]
    for key in a["lifecycle"]:
        a["lifecycle"][key]+=b["lifecycle"][key]
    a["baselineMismatches"]=[dict(series=1,**x) for x in a["baselineMismatches"]]+[
        dict(series=2,**x) for x in b["baselineMismatches"]]
    a["series"]=[first.name,second.name]
    return a


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Run without -O so validation is active")
    parser=ArgumentParser(description=__doc__)
    parser.add_argument("directory",type=Path)
    parser.add_argument("--repeat",type=Path,help="combine the opposite-order series on the same snapshot")
    args=parser.parse_args()
    result=combine(args.directory,args.repeat) if args.repeat else audit(args.directory)
    output=args.directory.parent/"combined.json" if args.repeat else args.directory/"decision.json"
    output.write_text(json.dumps(result,indent=2)+"\n",encoding="utf-8")
    print(result["pcm"])
    for key,row in result["release"].items():
        print(key, {k:(round(v["baselineMedian"],1),round(v["candidateMedian"],1),v["candidateFasterPairs"])
                    for k,v in row.items() if k in ("releaseAudioMs","releasePaintMs","releaseRollingPaintMs","playAudioMs")})
