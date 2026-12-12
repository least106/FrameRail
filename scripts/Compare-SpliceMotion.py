"""Cross-check a complete baseline/candidate motion matrix. Pass the twelve job folders."""
import hashlib
import json
import statistics
import sys
from collections import Counter
from pathlib import Path

MODES = ("zero", "trim", "fallback")
ORDERS = ("forward", "reverse")
VERSIONS = ("baseline", "candidate")
METRICS = ("setup", "openAndProbe", "videoDecode", "secondReadDuration", "firstAudio", "firstVideo")


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()


def require(ok, message):
    if not ok:
        raise ValueError(message)


def summarize(folders):
    common = {}
    jobs, accepted, counts, clocks = {}, {}, Counter(), {}
    max_error = max_quant = 0
    missing = []

    def fixed(key, value):
        require(common.setdefault(key, value) == value, f"Inconsistent control: {key}")

    if len(folders) != 12:
        raise ValueError("Expected 12 formal motion jobs, excluding pilots")
    for folder in folders:
        job = read(folder/"job.json")
        require(job["status"] == "passed" and job.get("exitCode", 0) == 0 and
                all(step["exitCode"] == 0 for step in job["steps"]), f"Job failed: {folder}")
        steps = {s["name"] for s in job["steps"]}
        require({"motion-inputs", "motion-project", "monitor", "observed-stop", "compare"} <= steps,
                "Incomplete motion job")
        snapshot = Path(job["snapshot"])
        cfg = read(snapshot/"snapshot.json")
        require(digest(snapshot/"snapshot.json") == job["manifestHash"], "Changed snapshot")
        folder = folder/"fixture"
        result = read(folder/"monitor-pcm.json")
        live = read(folder/"splice-monitor.json")
        stop = read(folder/"observed-stop.json")
        control = read(folder/"splice-motion-prepare.json")
        mode, version, order = (result[k] for k in ("motion", "streamMode", "requestedOrder"))
        key = (mode, version, order)
        require(mode in MODES and order in ORDERS and version in VERSIONS and key not in jobs,
                f"Unexpected or repeated measurement: {key}")
        require(not result["issues"] and job["session"] == live["processContext"]["session"],
                "Invalid monitor comparison or process session")
        for field, value in zip(("motion", "streams", "order"), key):
            marker = f"fixture/monitor-{field}.txt"
            require(digest(snapshot/marker) == cfg["files"][marker] and
                    (snapshot/marker).read_text(encoding="ascii").strip() == value, "Wrong experiment marker")
        fixed("git", cfg["git"])
        fixed("session", job["session"])
        for record in (control, live, stop):
            require(record["status"] == "passed", "Incomplete module evidence")
            observed = record is not control
            repo = "observed" if observed else "production"
            framework = "queue-bin/mlt-7.dll" if observed else "mlt/bin/mlt-7.dll"
            for prop, path in (("reader", repo+"/mltavformat.dll"), ("sdl", repo+"/mltsdl2.dll"),
                               ("framework", framework), ("ffmpeg", "runtime/avformat-63.dll")):
                require(Path(record[prop]) == snapshot/path and digest(snapshot/path) == cfg["files"][path],
                        f"Wrong loaded {prop}")
        # A baseline DLL could also show six opens in a fallback run. Require the
        # exact same candidate DLL that demonstrably skipped opens on eligible media.
        fixed(version, cfg["files"]["observed/mltavformat.dll"])
        fixed("controlFiles", {k:v for k,v in cfg["files"].items() if k != "observed/mltavformat.dll"
                              and not k.startswith("fixture/monitor-")})
        for media, fingerprint in result["media"].items():
            require(digest(folder/media) == fingerprint.upper(), f"Changed source {media}")
            fixed(media, fingerprint)
        ctx = live["processContext"]
        jobs[key] = {"id": job["job"], "manifest": job["manifestHash"],
                     "context": {k:ctx[k] for k in ("os", "cpu", "qt", "processAffinityHex", "processCpuSets")}}
        for project, cut, length in (("splice-a", 24, 63), ("splice-b", 31, 69)):
            output = result["projects"][project]
            project_dir = folder/project
            project_file = read(project_dir/"project.json")
            links = Counter(clip["link"] for clip in project_file["clips"])
            require(len(links) == 2 and set(links.values()) == {2} and
                    "{00000000-0000-0000-0000-000000000000}" not in links, "Bad clip links")
            require(stop[project]["closedDuringRestart"] and
                    stop[project]["finishedFromFrames"] == [length-2, length-1], "End or close regression")
            pcm = (project_dir/"program.s16le").read_bytes()
            fixed((mode,project,"program"), (digest(project_dir/"program.f32le"), digest(project_dir/"program.s16le")))
            max_quant = max(max_quant, output["maxQuantizationLsb"])
            tag = (mode, project)
            runs = live["cases"][project]["runs"]
            require(len(runs) == len({r["name"] for r in runs}) == 9, "Incomplete runs")
            for run in runs:
                label = run["name"]
                row = output["runs"][label]
                a,b = run["startFrame"],run["endFrame"]
                raw = (folder/run["pcm"]).read_bytes()
                require(raw == pcm[a*6400:b*6400] and len(raw) == (b-a)*6400 and run["contiguous"] and
                        run["firstSample"] == a*1600 and row["sameProgramS16"], "Misaligned samples")
                require(not run["pullSamplesAfterPausedPaint"] and
                        all(not run["deviceRequests"][k] for k in ("underflows","underflowSamples","startupEmptySamples")),
                        "Residual audio or zero fill")
                require([r["position"] for r in run["mltFrameReads"]] == [-1,a,-1,a+1], "Wrong preroll")
                counts.update(recordings=1, samplesPerChannel=len(raw)//4)
                if row["seekDirection"]:
                    counts[row["seekDirection"]] += 1
                frames = run["paints"]
                painted = [i["position"] for i in frames[1:]]
                require(painted and painted[0] == a and frames[0]["position"] == a, "Missing first picture")
                if a < cut < b:
                    require({cut-1,cut} <= set(painted), "Missing cut")
                    counts["crossings"] += 1
                for at in sorted(set(range(a,b))-set(painted)):
                    missing.append([job["job"], project, label, at])
                counts.update(paused=1, playing=len(painted))
                max_error = max(max_error,row["pictures"]["maxMeanRgbError"])
                for idx, image in enumerate(frames):
                    at = image["position"]
                    require(len(image["rgb"]) == 64, "No RGB fingerprint")
                    fixed((mode,project,label,idx == 0,at), image["rgb"])
                require(painted == row["pictures"]["played"], "Paint record changed after comparison")
                if label != "cold-before":
                    continue
                calls = row["queueCalls"]
                many = version == "baseline" or mode == "fallback"
                expected = 6 if many else 4
                require(calls["formatOpen"] == calls["streamInfo"] == expected, "Incorrect open count")
                markers = Counter(e["event"] for e in run["queueEvents"])
                require(markers["skipAudioOpen"] == markers["reuseVideoClock"] == int(not many),
                        "Incorrect skip policy")
                packets = row["aac"]
                require(len(packets["packets"]) == calls["audioSend"] == 1+len(packets["decoded"]),
                        "Incomplete AAC packet trace")
                expected_entry = 0 if mode == "zero" or (mode == "fallback" and project == "splice-a") else (11 if project == "splice-a" else 13)
                expected_stream = 2 if mode == "fallback" and project == "splice-a" else 1
                require(packets["firstUsedSample"] == expected_entry * 1600
                        and packets["packets"][0][:4] == [-1024, expected_stream, 1024, 0]
                        and packets["decoded"][0] == [0, 1024], "Wrong AAC entry")
                fixed((mode,project,"aac"), packets)
                accepted[tag] = {"firstUsedSample": packets["firstUsedSample"],
                                 "firstPacket": packets["packets"][0], "sent": len(packets["packets"]),
                                 "firstDecoded": packets["decoded"][0]}
                counts["aacPackets"] += len(packets["packets"])
                timing = {**row["mltMs"], **row["queueMs"], **row["responseMs"]}
                timing["openAndProbe"] = timing["formatOpen"]+timing["streamInfo"]
                clocks[key,project] = {k:timing[k] for k in METRICS}

    require(len(jobs) == 12 and common["baseline"] != common["candidate"], "Incomplete or identical builds")
    results = {}
    for mode in MODES:
        for project in ("splice-a", "splice-b"):
            pairs = [{"order":order, **{v:clocks[(mode,v,order),project] for v in VERSIONS}} for order in ORDERS]
            summary = {}
            for k in METRICS:
                base = [p["baseline"][k] for p in pairs]
                candidate = [p["candidate"][k] for p in pairs]
                diff = [a-b for a,b in zip(base,candidate)]
                summary[k] = {"baseline": statistics.median(base), "candidate": statistics.median(candidate),
                              "saved": statistics.median(diff), "pairSavings": diff}
            results[mode+"-"+project] = dict(summary=summary, pairs=pairs, aac=accepted[mode,project])
    return {"jobs":{"-".join(k):v for k,v in jobs.items()}, "results":results, "counts":dict(counts),
            "readers":{v:common[v] for v in VERSIONS}, "missing":missing,
            "maxMeanRgbError":max_error, "maxQuantizationLsb":max_quant}


if __name__ == "__main__":
    print(json.dumps(summarize([Path(p) for p in sys.argv[1:]]), indent=2, allow_nan=False))
