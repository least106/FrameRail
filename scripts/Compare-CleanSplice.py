"""Audit isolated, uninstrumented reader pairs. Input: ReimportMonitor job folders."""
import hashlib
import json
import statistics
import sys
from collections import Counter, defaultdict
from pathlib import Path

READERS = {"baseline": "observed", "candidate": "selected"}
PROJECTS = {"splice-a": (24, 63), "splice-b": (31, 69)}
METRICS = ("firstAudio", "firstVideo", "secondRead")
WINDOWS = ("cold-before", "inside-before", "inside-after", "cold-after", "cross",
           "early", "jump-after", "return-before", "return-after")


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()


def require(ok, why):
    if not ok:
        raise ValueError(why)


def check_modules(record, snapshot, repo, phase):
    require(record["status"] == "passed" and record["phase"] == phase, f"Incomplete {phase}")
    for field, rel in (("reader", repo+"/mltavformat.dll"), ("sdl", repo+"/mltsdl2.dll"),
                       ("framework", "mlt/bin/mlt-7.dll"), ("ffmpeg", "runtime/avformat-63.dll")):
        require(Path(record[field]) == snapshot/rel, f"Wrong module in {phase}: {field}")


def opens(record, mode, reader):
    require(record["logMode"] == "format-counts", "Missing independent open audit")
    counts = {}
    for project, (cut, _) in PROJECTS.items():
        window, = record["cases"][project]["runs"]
        file = "right.mp4" if mode != "fallback" else ("multi.mp4" if project == "splice-a" else "right.mov")
        expected = 4 if reader == "candidate" and mode != "fallback" else 6
        measured = window["fileOpens"][file]
        require(window["name"] == "cold-before" and window["startFrame"] == cut-1
                and measured == dict(opens=expected, probes=expected, completed=expected),
                f"{mode} {reader} {project}: incorrect open or fallback counts")
        counts[file] = expected
    return counts


def check_seek(project, run, row, previous):
    """Reconstruct rolling seeks from the measurements at ruler press."""
    cut, length = PROJECTS[project]
    label, target = run["name"], run["startFrame"]
    clock = run["clockNs"]
    tag = f"{project}/{label}"
    require((target, run["endFrame"]) == (row["firstFrame"], row["endFrameExclusive"])
            and run["pausedFrame"] == target
            and run["playVersion"] > run["pausedVersion"] > run["previousPlayingVersion"] == previous,
            f"{tag}: wrong seek target or playback generation")
    for key in ("frameAtSeekPress", "lastAudioSampleAtSeekPress",
                "pullSamplesWhileSeeking", "pullSamplesAfterPausedPaint"):
        require(row[key] == run[key], f"{tag}: inconsistent {key}")
    old = clock["lastOldAudio"]
    require(row["responseMs"]["pausedPaintAfterSeek"] == (clock["pausedPaint"]-clock["seekPress"])/1e6
            and row["responseMs"]["lastOldAfterSeek"] ==
            (None if old is None else (old-clock["seekPress"])/1e6), f"{tag}: incorrect seek timing")
    if not previous:
        require(row["seekDirection"] is None and run["lastAudioSampleAtSeekPress"] is None
                and old is None and not run["pullSamplesWhileSeeking"],
                f"{tag}: old playback on fresh start")
        return None

    frame, sample = run["frameAtSeekPress"], run["lastAudioSampleAtSeekPress"]
    require(0 <= frame < length and sample is not None and 0 <= sample < length*1600
            and old is not None and 0 < old <= clock["pausedPaint"]
            and (old >= clock["seekPress"]) == (run["pullSamplesWhileSeeking"] > 0),
            f"{tag}: invalid old playback observations")
    audio_frame = sample // 1600
    if label == "jump-after":
        require(max(frame, audio_frame) < cut <= target, f"{tag}: invalid forward crossing")
        direction = "forward"
    else:
        require(target < min(frame, audio_frame), f"{tag}: invalid backward seek")
        direction = "backward"
    require(direction == row["seekDirection"], f"{tag}: incorrect seek direction")
    return direction


def check_window(root, project, run, row, program, images, counts):
    label, a, b = run["name"], run["startFrame"], run["endFrame"]
    tag = f"{root.name}/{project}/{label}"
    pcm = (root/project/f"monitor-{label}.s16le").read_bytes()
    device = run["deviceRequests"]
    require(len(pcm) == (b-a)*6400 and pcm == program[a*6400:b*6400] and row["sameProgramS16"]
            and run["contiguous"] and run["firstSample"] == device["firstSample"] == a*1600
            and run["samples"] == device["samples"] == (b-a)*1600
            and run["callbacks"] > 0 and device["callbacks"] > 0
            and run["channels"] == 2 and device["validFormat"] and not run["pullSamplesAfterPausedPaint"]
            and not any(device[k] for k in ("startupEmptySamples","underflowSamples","underflows")),
            f"{tag}: PCM, zero fill or seek residue")
    stages = run["mltFrameReads"]
    require(not run.get("queueEvents") and "fileOpens" not in run and "uiStallNs" not in run
            and "skipPollNs" not in run and "settingsNs" not in run and "themeNs" not in run
            and [s["position"] for s in stages] == [-1,a,-1,a+1], f"{tag}: probe or preroll mismatch")
    clocks = run["clockNs"]
    pressed = clocks["playRelease"]
    ns = [pressed, *(s["ns"] for s in stages), min(clocks["firstAudio"], clocks["firstVideo"])]
    require(ns == sorted(ns) and pressed > 0, f"{tag}: event order")
    expected = list(range(a,b))
    missing = row["display"]["missing"]
    # A failed run still contributes auditable timings and audio. Only classify
    # a missed take when the upstream trace actually contains that position.
    skipped = missing["notTaken"]
    require(not missing["unpublished"] and not missing["notDrawn"]
            and sorted(set(skipped)) == skipped and all(a <= x < b for x in skipped),
            f"{tag}: missing publication or Qt paint")
    played = [x for x in expected if x not in skipped]
    # A different window can lose its first frame. Preserve the failure and
    # never use a late first image as the requested cold-before measurement.
    require(played and played[0] == run["firstVideoFrame"] and (label != "cold-before" or played[0] == a)
            and 0 < clocks["seekPress"] <= clocks["pausedPaint"] < pressed, f"{tag}: invalid start")
    require([x["position"] for x in run["paints"]] == [a]+played
            and row["pictures"]["played"] == played, f"{tag}: inconsistent paint record")
    timeline = []
    for stage in ("published","taken","drawn"):
        rows = run[stage]
        if stage == "drawn" and rows and rows[0]["version"] == run["pausedVersion"]:
            rows = rows[1:]
        require(all(x["version"] == run["playVersion"] for x in rows), f"{tag}: stale {stage}")
        trace = [(x["position"], x["serial"]) for x in rows if x["position"] < b]
        if stage == "published":
            require([pos for pos,_ in trace] == expected, f"{tag}: incomplete publication")
            trace = [item for item in trace if item[0] not in skipped]
        timeline.append([x["ns"] for x in rows if x["position"] in played])
        require(trace == [(x["position"], x["serial"]) for x in run["paints"][1:]], f"{tag}: {stage}")
    require(timeline[2][0] <= clocks["firstVideo"]
            and all(pressed <= pub <= taken <= drawn for pub,taken,drawn in zip(*timeline))
            and all(x <= y for x,y in zip(timeline[2],timeline[1][1:])), f"{tag}: paint order")
    # Two shorter hand-offs can still add up to a stalled picture. Keep
    # previously recorded missing-frame failures reportable as missing frames.
    require(skipped or all(drawn-pub < 300_000_000 for pub,drawn in zip(timeline[0],timeline[2])),
            f"{tag}: publish to paint stalled for at least 300 ms")
    for i,image in enumerate(run["paints"]):
        # A paused seek, fresh start and rolling replay must show the same pixels.
        key = (project, image["position"])
        require(image["version"] == run["playVersion" if i else "pausedVersion"]
                and images.setdefault(key, image["rgb"]) == image["rgb"], f"{tag}: RGB mismatch")
    counts.update(windows=1, playing=len(played), published=b-a, missed=len(skipped),
                  missedCuts=int(any(x in skipped for x in [PROJECTS[project][0]-1,PROJECTS[project][0]])),
                  paused=1, samplesPerChannel=len(pcm)//4,
                  crossings=int(a < PROJECTS[project][0] < b))
    times = {key:(clocks[key]-pressed)/1e6 for key in METRICS[:2]}
    times["secondRead"] = (stages[3]["ns"]-stages[2]["ns"])/1e6
    require(all(times[k] == row["responseMs"][k] for k in METRICS[:2])
            and times["secondRead"] == row["mltMs"]["secondReadDuration"], f"{tag}: wrong timing")
    return times


def compare(folders):
    jobs, pairs, controls = {}, [], {}
    counts = Counter()
    images = defaultdict(dict)
    failures = []

    def fixed(key, value):
        require(controls.setdefault(key,value) == value, f"Changed control: {key}")

    for folder in folders:
        job = read(folder/"job.json")
        identity = job["job"]
        failed = {s["name"] for s in job["steps"] if s["exitCode"] != 0}
        require(identity == folder.name and identity not in jobs and job["protocol"] == 2
                and all(name.endswith("-compare") for name in failed)
                and job["status"] == ("failed" if failed else "passed"), f"Incomplete job: {identity}")
        receipt = read(folder.parents[2]/".jobs"/identity/"result.json")
        require(receipt["id"] == identity and bool(receipt["exitCode"]) == bool(failed)
                and receipt["mode"] == "ReimportMonitor"
                and receipt["userSid"] == job["sid"] and receipt["session"] == job["session"],
                f"Invalid scheduler receipt: {identity}")
        fixed("session", (job["sid"],job["session"]))
        snapshot = Path(job["snapshot"])
        cfg = read(snapshot/"snapshot.json")
        require(sha(snapshot/"snapshot.json") == job["manifestHash"], "Snapshot manifest changed")
        require(Path(cfg["snapshot"]) == snapshot, "Mismatched snapshot path")
        fixed("git",cfg["git"])
        files = cfg["files"]
        fixed("files",{k:v for k,v in files.items() if not k.startswith("fixture/")})
        for key,value in files.items():
            require(sha(snapshot/key) == value, f"Snapshot hash mismatch: {key}")
        for key,val in files.items():
            if key.startswith("observed/") and key != "observed/mltavformat.dll":
                require(files[key.replace("observed/","selected/")] == val, f"Uncontrolled plugin: {key}")
        require(files["observed/mltavformat.dll"] == files["production/mltavformat.dll"]
                != files["selected/mltavformat.dll"] and "queue-bin/mlt-7.dll" not in files,
                "Missing daily control or unexpected trace framework")
        for repo in READERS.values():
            dll = (snapshot/repo/"mltavformat.dll").read_bytes()
            require(not any(token in dll for token in (b"framerai_splice_event",b"aacPacket",b"av_sha_update")),
                    f"Trace or packet hash in {repo}")
        def marker(key):
            return (snapshot/f"fixture/monitor-{key}.txt").read_text(encoding="ascii").strip()
        require("fixture/monitor-ui-delays.txt" not in files, "Injected UI delays in timing sample")
        mode, initial, n = marker("motion"), marker("order"), int(marker("clean"))
        require(mode in ("zero","trim","fallback") and initial in ("forward","reverse") and 1 <= n <= 12,
                "Invalid paired plan")
        other = "forward" if initial == "reverse" else "reverse"
        check_modules(read(folder/"fixture/splice-motion-prepare.json"),snapshot,"production","splice-motion-prepare")
        daily_stop = read(folder/"fixture/splice-monitor-stop.json")
        check_modules(daily_stop,snapshot,"production","splice-monitor-stop")
        checks = {}
        inputs = ["splice-a/project.json","splice-b/project.json","motion-spec.json","left.mp4",
                  "right.mp4"] + (["multi.mp4","right.mov"] if mode == "fallback" else [])
        def check_inputs(root):
            require(all(sha(root/key) == sha(folder/"fixture"/key) for key in inputs),
                    f"Changed inputs in {root}")
        for reader,repo in READERS.items():
            check_inputs(folder/f"opens-{reader}")
            raw = read(folder/f"opens-{reader}/splice-open-check.json")
            check_modules(raw,snapshot,repo,"splice-open-check")
            require(raw["processContext"]["session"] == job["session"], "Wrong session for count check")
            checks[reader] = opens(raw,mode,reader)
            stop = read(folder/f"stop-{reader}/splice-monitor-stop.json")
            check_modules(stop,snapshot,repo,"splice-monitor-stop")
            for project,(_,length) in PROJECTS.items():
                for test in (stop, daily_stop):
                    require(test[project]["closedDuringRestart"] and test[project]["finishedFromFrames"] ==
                            [length-2,length-1], "End or shutdown failure")
        jobs[identity] = dict(mode=mode,manifest=job["manifestHash"],opens=checks,
                              session=job["session"],status=job["status"])
        steps = ["motion-inputs","motion-project","opens-baseline","opens-candidate"]
        for index in range(n):
            order = other if index%2 else initial
            variants = list(READERS) if index%4 in (0,3) else list(reversed(READERS))
            data, contexts = {}, {}
            for variant in variants:
                label = f"pair-{index}-{variant}"
                steps.extend((label,label+"-compare"))
                root = folder/label
                check_inputs(root)
                result, live = read(root/"monitor-pcm.json"), read(root/"splice-monitor.json")
                check_modules(live,snapshot,READERS[variant],"splice-monitor")
                ctx = live["processContext"]
                contexts[variant] = {k:ctx[k] for k in ("os","cpu","qt","processAffinityHex","processCpuSets")}
                require(ctx["session"] == job["session"] and result["clean"]
                        and bool(result["issues"]) == (label+"-compare" in failed)
                        and live["logMode"] == "default" and not result["stall"] and not result.get("uiDelays")
                        and (result["streamMode"],result["motion"],result["requestedOrder"]) == (variant,mode,order),
                        f"{label}: wrong session, mode or order")
                for asset,h in result["media"].items():
                    require(h.upper() == sha(root/asset) == sha(folder/"fixture"/asset), "Changed media")
                data[variant] = {}
                errors = []
                for project,(cut,length) in PROJECTS.items():
                    program = root/project/"program.s16le"
                    fixed((mode,project), (sha(program),sha(root/project/"program.f32le")))
                    pcm = program.read_bytes()
                    runs = live["cases"][project]["runs"]
                    expected = WINDOWS if order == "forward" else WINDOWS[3:]+WINDOWS[2::-1]
                    require(tuple(r["name"] for r in runs) == expected and len(pcm) == length*6400,
                            f"Wrong windows: {project}")
                    previous = 0
                    for run in runs:
                        row = result["projects"][project]["runs"][run["name"]]
                        # cold-after and the five following seeks share an editor
                        # even in reverse order. The other three starts are fresh.
                        if run["name"] in WINDOWS[:4]:
                            previous = 0
                        direction = check_seek(project, run, row, previous)
                        previous = run["playVersion"]
                        if direction:
                            counts[direction] += 1
                        t = check_window(root,project,run,row,pcm,images[mode],counts)
                        skipped = row["display"]["missing"]["notTaken"]
                        if skipped:
                            errors.append(dict(project=project,window=run["name"],notTaken=skipped))
                        if run["name"] == "cold-before":
                            require(run["startFrame"] == cut-1, "Wrong crossing start")
                            data[variant][project] = t
                expected_errors = []
                for item in errors:
                    project, window = item["project"], item["window"]
                    tag = f"{project}: {window}: "
                    recording = next(x for x in live["cases"][project]["runs"] if x["name"] == window)
                    a, b = recording["startFrame"], recording["endFrame"]
                    if a in item["notTaken"]:
                        expected_errors.append(tag+"invalid click, callback or first painted frame")
                    played = [x for x in range(a,b) if x not in item["notTaken"]]
                    for stage in ("taken","drawn"):
                        expected_errors.append(tag+f"{stage} {played}, expected [{a},{b})")
                require(expected_errors == result["issues"], f"Unclassified validation error: {label}")
                if errors:
                    failures.append(dict(job=identity,run=label,missed=errors))
            pairs.append(dict(job=identity,index=index,mode=mode,order=order,first=variants[0],
                              matched=contexts["baseline"] == contexts["candidate"],contexts=contexts,times=data))
        steps.extend(("stop-baseline","stop-candidate","monitor-stop","source-preview","source-pcm"))
        require(steps == [s["name"] for s in job["steps"]], "Unexpected launch order or missing checks")
    summaries = {}
    require(set(images) == {"zero","trim","fallback"},
            "Supply zero, trim and fallback jobs with the same reader binaries")
    for mode in sorted(images):
        valid = [p for p in pairs if p["mode"] == mode and p["matched"]]
        require(valid, f"No pairs with matching CPU settings in {mode}")
        for project in PROJECTS:
            metrics = {}
            for k in METRICS:
                a,b = ([p["times"][v][project][k] for p in valid] for v in READERS)
                diff = [x-y for x,y in zip(a,b)]
                metrics[k] = dict(daily=statistics.median(a), candidate=statistics.median(b),
                                  saved=statistics.median(diff), faster=sum(x>0 for x in diff), deltas=diff)
            summaries[mode+"-"+project] = dict(n=len(valid),metrics=metrics)
    return dict(status="failed" if failures else "passed", failures=failures,
                git=controls["git"],jobs=jobs,counts=counts,pairs=pairs,summary=summaries,
                readers={k:controls["files"][v+"/mltavformat.dll"] for k,v in READERS.items()})


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit("Pass one or more ReimportMonitor job folders")
    result = compare([Path(p) for p in sys.argv[1:]])
    print(json.dumps(result, indent=2, allow_nan=False))
    sys.exit(0 if result["status"] == "passed" else 1)
