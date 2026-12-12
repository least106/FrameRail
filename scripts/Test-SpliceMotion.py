"""Motion and AAC controls for the isolated split-stream preview experiment."""
import json
import os
import sys
from pathlib import Path

import check
import monitor
from monitor import PROJECTS, SPF, require

FRAMES = 60


def layout(mode, name):
    cut, frames = PROJECTS[name]
    second = "right.mp4"
    if mode == "fallback":
        second = "multi.mp4" if name == "splice-a" else "right.mov"
    start = 0 if mode == "zero" or second == "multi.mp4" else (11 if name == "splice-a" else 13)
    return [{"source": "left.mp4", "audio": 1, "frames": [9, 9+cut], "code": 128},
            {"source": second, "audio": 2 if second == "multi.mp4" else 1,
             "frames": [start, start+frames-cut], "code": 256}]


def prepare(root, mode):
    # Keep a nonzero clip ID in every frame. A black picture cannot be frame zero.
    for left in (True, False):
        stem = "left" if left else "right"
        sound = root / (stem + ".wav")
        check.signal(sound, 48000, int(left))
        filters = [] if left else ["hflip"]
        filters.append("drawbox=x=0:y=0:w=iw:h=144:color=black:t=fill")
        for bit in (*range(6), 7 if left else 8):
            box = f"drawbox=x={36+204*bit}:y=24:w=120:h=96:color=white:t=fill"
            filters.append(box if bit >= 7 else box + f":enable='bitand(n,{1<<bit})'")
        check.ff("-f", "lavfi", "-i", "testsrc2=size=1920x1080:rate=30:duration=2", "-i", sound,
                 "-map", "0:v:0", "-map", "1:a:0", "-t", "2", "-vf", ",".join(filters),
                 "-c:v", "libx264", "-preset", "veryfast", "-crf", "17", "-threads:v", "4",
                 "-g", "30", "-bf", "2", "-pix_fmt", "yuv420p", "-colorspace", "bt709",
                 "-color_primaries", "bt709", "-color_trc", "bt709", "-c:a", "aac", "-b:a", "320k",
                 "-movie_timescale", "48000", "-use_editlist", "1", root / (stem + ".mp4"))
    if mode == "fallback":
        # The default audio deliberately belongs to the *other* video.
        check.ff("-i", root/"right.mp4", "-i", root/"left.mp4", "-map", "0:v", "-map", "1:a",
                 "-map", "0:a", "-c", "copy", "-disposition:a:0", "default", "-disposition:a:1", "0",
                 "-movie_timescale", "48000", "-use_editlist", "1", root/"multi.mp4")
        check.ff("-i", root/"right.mp4", "-map", "0", "-c", "copy", "-movie_timescale", "48000",
                 "-use_editlist", "1", root/"right.mov")
    check.write(root/"motion-spec.json", {name: layout(mode, name) for name in PROJECTS})


def inspect(root, segment, hash_packets=True):
    path = root/segment["source"]
    audio = segment["audio"]
    info = check.probe(path)
    streams = info["streams"]
    require(len(streams) == audio+1 and streams[0]["codec_name"] == "h264" and
            streams[0]["avg_frame_rate"] == "30/1" and streams[0]["has_b_frames"] > 0 and
            all(s["codec_name"] == "aac" and s["time_base"] == "1/48000" and s["channels"] == 2
                for s in streams[1:]) and all(s["start_pts"] == 0 for s in streams)
            and float(info["format"]["start_time"]) == 0, f"Unexpected motion source {path}")
    if audio == 2:
        require(streams[1]["disposition"]["default"] and not streams[2]["disposition"]["default"],
                "Missing alternate AAC selection control")
    def decode(track):
        return check.ff("-i", path, "-map", f"0:{track}", "-f", "f32le", "pipe:1")
    floats = decode(audio)
    require(len(floats) >= FRAMES*SPF*8, "Short AAC decode")
    if audio == 2:
        require(decode(1) != floats and floats == check.ff("-i", root/"right.mp4", "-map", "0:1",
                "-f", "f32le", "pipe:1"), "Wrong alternate soundtrack")
    raw = check.run([Path(os.environ["LOCALCUT_FFMPEG_BIN"])/"ffprobe.exe", "-v", "error",
                     "-select_streams", str(audio), "-show_packets",
                     *(["-show_data_hash", "sha256"] if hash_packets else []),
                     "-of", "json", path])
    packets = []
    for pkt in json.loads(raw)["packets"]:
        side = next((s for s in pkt.get("side_data_list", []) if s["side_data_type"] == "Skip Samples"), {})
        packets.append([pkt["pts"], pkt["stream_index"], side.get("skip_samples", 0),
                        side.get("discard_padding", 0), pkt["data_hash"].split(":")[1].lower() if hash_packets else None])
    require(packets[0][:4] == [-1024, audio, 1024, 0] and packets[1][0] == 0,
            f"Missing AAC priming control in {path}")
    images = check.ff("-i", path, "-map", "0:v:0", "-vf",
                      "scale=320:180:in_color_matrix=bt709:flags=area,format=rgb24",
                      "-fps_mode", "passthrough", "-f", "rawvideo", "pipe:1")
    size = 320*180*3
    require(len(images) == size*FRAMES, "Short motion sequence")
    tiles = []
    for n in range(FRAMES):
        frame = images[n*size:(n+1)*size]
        cells = [frame[3*(12*320+16+34*i)] for i in range(9)]
        require(all(x < 64 or x > 192 for x in cells) and
                sum(1 << i for i,x in enumerate(cells) if x > 192) == segment["code"]+n,
                f"Missing or wrong motion code in {path} at {n}")
        # Independent spatial check below the ID strip as well as within it.
        tiles.append(bytes(round(sum(sum(frame[y*960+x*3+c:y*960+(x+20)*3:3])
                                     for y in range(top,top+20)) / 400)
                           for top in range(0,180,20) for x in range(0,320,20) for c in range(3)))
    return floats, packets, tiles


def packet_check(run, packets, entry):
    events = sorted(run["queueEvents"], key=lambda r: r["ns"])
    source, = [r for r in events if r["event"] == "audioSource"]
    start, = [r["ns"] for r in events if r["event"] == "audioBegin"]
    end, = [r["ns"] for r in events if r["event"] == "audioEnd"]
    accepted, decoded = [], []
    for event in events:
        if event["event"] not in ("aacPacket", "aacFrame") or not start <= event["ns"] <= end:
            continue
        require(event["reader"] == source["reader"] and event["thread"] == source["thread"],
                "AAC event belongs to another reader")
        if event["event"] == "aacPacket":
            stream, skip, discard, digest = event["resource"].split(":")
            accepted.append([event["position"], int(stream), int(skip), int(discard), digest])
        else:
            decoded.append([event["position"], int(event["resource"])])
    require(len(accepted) >= 3 and accepted == packets[:len(accepted)],
            f"Wrong first AAC packets {accepted[:2]} vs {packets[:2]}")
    require(decoded and decoded == [[i*1024, 1024] for i in range(len(decoded))]
            and sum(n for _,n in decoded) >= (entry+1)*SPF,
            f"Wrong decoded AAC origin or extent {decoded[:3]} for {entry}")
    return {"packets": accepted, "decoded": decoded, "firstUsedSample": entry*SPF}


def ui_intervals(run, stages, cut, inject, stall, issues):
    tag = run["name"]
    block = inject and tag == "cross"
    skip = inject and tag == "return-before"
    ui = run["ui"]
    start, end = ui["begin"], ui["end"]
    events = ui["events"]
    require(not ui["overflow"] and start <= run["clockNs"]["playRelease"] < end
            and ui["processEvents"]["count"] and ui["awakeGap"]["count"] > 1
            and all(start <= e["begin"] <= e["end"] <= end for e in events),
            f"{tag}: incomplete GUI trace")
    polls = [e for e in events if e["receiver"] == "previewPoll"]
    skipped = [e for e in events if e["receiver"] == "skippedPoll"]
    require(polls and bool(skipped) == skip, f"{tag}: unexpected timer trace")
    require(("skipPollNs" in run) == skip and ("uiStallNs" in run) == (block or (stall and tag=="cross"))
            and ("themeNs" in run) == (inject and tag=="inside-after")
            and ("settingsNs" in run) == (inject and tag=="inside-before"),
            f"{tag}: unexpected delay markers")
    release = run["clockNs"]["playRelease"]
    exclude_start, exclude_end = run["uiStallNs"] if block else (0, 0)

    # Preserve raw intervals. For the 350 ms stress test subtract only the
    # measured sleep overlap. A second, independent stall must still fail.
    display_wait = []
    def record_span(left, right):
        overlap = max(0, min(right, exclude_end) - max(left, exclude_start))
        display_wait.append(right - left - overlap)
        return right - left

    def gap(times):
        return max((b-a for a,b in zip(times,times[1:])), default=0)
    def duration(rows):
        return max((e["end"]-e["begin"] for e in rows), default=0)
    intervals = {key: ui[key]["longestNs"] for key in ("awakeGap","processEvents","outside","predicate","sleep")}
    intervals["pollGap"] = gap([start]+[e["begin"] for e in polls]+[end])
    intervals["pollWork"] = duration(polls)
    intervals["windowUpdate"] = duration([e for e in events if e["type"] == 77])
    intervals["published"] = gap([r["ns"] for r in stages["published"].values()])
    for key in ("taken", "drawn"):
        times = [r["ns"] for r in stages[key].values()]
        if times:
            intervals["first"+key.title()] = record_span(release, times[0])
        intervals[key] = max((record_span(a,b) for a,b in zip(times,times[1:])), default=0)
    for key, source, target in (("publishToTake","published","taken"), ("takeToPaint","taken","drawn")):
        intervals[key] = max((record_span(stages[source][p]["ns"],r["ns"])
                              for p,r in stages[target].items()), default=0)
    intervals["unforcedDisplayWait"] = max(display_wait, default=0)
    if inject and tag == "inside-after":
        left, right = run["themeNs"]
        require(start <= left < right <= end and any(e["type"] == 210 and left <= e["begin"] <= e["end"] <= right
                for e in events), "Missing Qt theme update")
        intervals["theme"] = right-left
    if inject and tag == "inside-before":
        left, right = run["settingsNs"]
        require(start <= left < right <= end and any(e["receiver"] == "ImmersiveColorSet"
                and left <= e["begin"] <= right for e in events), "Missing local settings notification")
        intervals["settings"] = right-left
    if skip or block:
        left, right = run["skipPollNs" if skip else "uiStallNs"]
        require(start <= left < right <= end and right-left >= 340_000_000
                and stages["drawn"][cut-6]["ns"] <= left
                and not any(left <= e["begin"] < right for e in polls),
                f"{tag}: missing delay at C-6")
        queued = [p for p,r in stages["published"].items() if left <= r["ns"] < right]
        require(len(queued) >= 9 and cut-1 in queued and cut in queued,
                f"{tag}: no continuous boundary publications during delay")
        if skip:
            require(len(skipped) >= 15 and all(left <= e["begin"] < right for e in skipped)
                    and intervals["awakeGap"] < 100_000_000, "Timer test also blocked the event loop")
            if any(p not in stages["drawn"] or stages["drawn"][p]["ns"] >= right for p in (cut-1,cut)):
                issues.append(f"{tag}: boundary not painted with timer suspended")
        else:
            require(intervals["awakeGap"] >= 340_000_000 and intervals["predicate"] >= 340_000_000
                    and all(r["ns"] >= right for k in ("taken","drawn")
                            for p,r in stages[k].items() if p in queued),
                    "GUI block not observed")
            if queued[-1] in stages["drawn"]:
                intervals["drain"] = stages["drawn"][queued[-1]]["ns"] - right
                if intervals["drain"] > 100_000_000:
                    issues.append(f"{tag}: queued pictures still pending 100 ms after recovery")
    if intervals["unforcedDisplayWait"] >= 300_000_000:
        issues.append(f"{tag}: display stalled for at least 300 ms")
    return {key: value/1e6 for key,value in intervals.items()}


def display_path(run, cut, stall, issues, inject):
    tag = run["name"]
    start, end, version = run["startFrame"], run["endFrame"], run["playVersion"]
    if stall and tag == "cross":
        begin, finish = run["uiStallNs"]
        require(begin > 0 and finish-begin >= 70_000_000, "UI delay did not run")
    expected = list(range(start, end))
    stages = {}
    for key in ("published", "taken", "drawn"):
        rows = run[key]
        if key == "drawn" and rows and rows[0]["version"] == run["pausedVersion"]:
            # An expose can redraw the still image before the first playing frame arrives.
            rows = rows[1:]
        require(all(r["version"] == version and r["position"] >= start and r["serial"] > 0
                    and r["ns"] >= run["clockNs"]["playRelease"] for r in rows),
                f"{tag}: stale {key} image")
        require(all(a["ns"] <= b["ns"] and a["serial"] < b["serial"]
                    for a,b in zip(rows,rows[1:])), f"{tag}: unordered {key} events")
        stages[key] = {r["position"]: r for r in rows if r["position"] < end}
        positions = [r["position"] for r in rows if r["position"] < end]
        if positions != expected:
            issues.append(f"{tag}: {key} {positions}, expected [{start},{end})")
    drawn = stages["drawn"]
    if stall and tag == "cross":
        pub = stages["published"]
        require(cut-2 in drawn and cut-1 in pub and cut in pub and
                drawn[cut-2]["ns"] <= begin <= pub[cut-1]["ns"] <= pub[cut]["ns"] <= finish,
                "UI delay must cover both boundary publications")
        require(all(r["ns"] >= finish for p,r in stages["taken"].items() if p >= cut-1),
                "Unexpected take during the UI delay")
    require([(p,r["serial"]) for p,r in drawn.items()] ==
            [(r["position"],r["serial"]) for r in run["paints"][1:]],
            f"{tag}: paint trace differs from the pixels captured")
    missing = {"unpublished": [], "notTaken": [], "notDrawn": []}
    take_ms, paint_ms = [], []
    for pos in expected:
        pub, take, paint = (stages[k].get(pos) for k in ("published", "taken", "drawn"))
        if take:
            require(pub and pub["serial"] == take["serial"] and pub["ns"] <= take["ns"],
                    f"{tag}: unpaired take at {pos}")
            if pos-1 in drawn:
                require(drawn[pos-1]["ns"] <= take["ns"], f"{tag}: replaced unpainted image at {pos-1}")
            take_ms.append((take["ns"]-pub["ns"])/1e6)
        if paint:
            require(take and take["serial"] == paint["serial"] and take["ns"] <= paint["ns"],
                    f"{tag}: unpaired paint at {pos}")
            paint_ms.append((paint["ns"]-take["ns"])/1e6)
        if not paint:
            missing["unpublished" if not pub else "notTaken" if not take else "notDrawn"].append(pos)
    return {"missing": missing, "publishToTakeMs": take_ms, "takeToPaintMs": paint_ms,
            "maxIntervalsMs": ui_intervals(run, stages, cut, inject, stall, issues)}


def visuals(run, cut, segments, tiles):
    paints = run["paints"]
    tag = run["name"]
    start = run["startFrame"]
    require(paints and paints[0]["position"] == start, f"{tag}: missing paused image")
    positions = []
    errors = []
    for i, image in enumerate(paints):
        at = image["position"]
        require(start <= at < run["endFrame"] and image["version"] ==
                run["playVersion" if i else "pausedVersion"], f"{tag}: stale image")
        part = int(at >= cut)
        seg = segments[part]
        src = seg["frames"][0] + at - (cut if part else 0)
        require(image["code"] == seg["code"]+src,
                f"{tag}: image at {at} carries {image['code']}, expected {seg['code']+src}")
        pixels = bytes.fromhex(image["thumbnail"])
        expected = tiles[part][src]
        require(len(pixels) == len(expected) == 432, "Incomplete RGB evidence")
        err = sum(abs(a-b) for a,b in zip(pixels,expected))/len(pixels)
        require(err <= 8, f"{tag}: RGB tile mismatch {at} {err}")
        errors.append(err)
        if i:
            positions.append(at)
    require(positions == sorted(set(positions)), f"{tag}: repeated or reversed painted frames")
    return {"played": positions, "maxMeanRgbError": max(errors)}


def compare(root, mode, marker):
    clean = (marker/"monitor-clean.txt").is_file()
    config = root if clean else marker
    order = (config/"monitor-order.txt").read_text(encoding="ascii").strip()
    variant = (config/"monitor-streams.txt").read_text(encoding="ascii").strip()
    require(variant in ("candidate", "baseline") and order in ("forward", "reverse")
            and (marker/"monitor-stages.txt").is_file()
            and (marker/"monitor-queue.txt").is_file() != clean, "Invalid experiment")
    live = check.read(root/"splice-monitor.json")
    if clean:
        pair = int(root.name.split("-")[1])
        initial = (marker/"monitor-order.txt").read_text(encoding="ascii").strip()
        other = "forward" if initial == "reverse" else "reverse"
        require(0 <= pair < int((marker/"monitor-clean.txt").read_text(encoding="ascii"))
                and root.name == f"pair-{pair}-{variant}" and order == (other if pair%2 else initial)
                and live["logMode"] == "default" and live["phase"] == "splice-monitor",
                "Invalid clean playback identity or order")
    expected = {name: layout(mode, name) for name in PROJECTS}
    require(check.read(root/"motion-spec.json") == expected and live["status"] == "passed", "Wrong project inputs")
    report = {"projects": {}, "requestedOrder": order, "streamMode": variant, "motion": mode, "issues": []}
    report["clean"] = clean
    report["stall"] = (marker/"monitor-stall.txt").is_file()
    report["uiDelays"] = (marker/"monitor-ui-delays.txt").is_file()
    require(not report["uiDelays"] or (clean and not report["stall"]
            and (marker/"monitor-ui-delays.txt").read_text(encoding="ascii").strip() == "350"),
            "Inconsistent delay snapshot")
    cache = {}
    for name,(cut,frames) in PROJECTS.items():
        segments = expected[name]
        p = check.read(root/name/"project.json")
        require(len(p["clips"]) == 4, "Expected two linked pairs")
        sound = bytearray()
        tiles = []
        for idx,seg in enumerate(segments):
            at = cut if idx else 0
            pair = [c for c in p["clips"] if c["start"] == at]
            a,b = seg["frames"]
            asset, = [v for v in p["assets"] if Path(v["path"]).name == seg["source"]]
            require(len(pair) == 2 and pair[0]["link"] == pair[1]["link"] and
                    {(c["track"],c["stream"]) for c in pair} == {(0,0),(1,seg["audio"])}
                    and all(c["asset"] == asset["id"] and c["duration"] == b-a and c["sourceIn"] == a*3000
                            for c in pair), f"{name}: incorrect linked edit")
            if seg["source"] not in cache:
                cache[seg["source"]] = inspect(root,seg,hash_packets=not clean)
            floats,packets,images = cache[seg["source"]]
            sound.extend(floats[a*SPF*8:b*SPF*8])
            tiles.append(images)
        fp = (root/name/"program.f32le").read_bytes()
        pcm = (root/name/"program.s16le").read_bytes()
        require(fp == sound, f"{name}: daily graph differs from independent FFmpeg float decode")
        quantization = max(abs(f*32768-s) for f,s in zip(monitor.unpack(fp,"f"),monitor.unpack(pcm,"h")))
        require(quantization <= 2, f"{name}: daily S16 exceeds quantization tolerance {quantization}")
        prior = {"cutFrame": cut, "frames": frames, "issues": [], "sameSourceProgramFloatPcm": True,
                 "programF32Sha256": monitor.sha(fp), "programS16Sha256": monitor.sha(pcm), "sources": segments}
        case = live["cases"][name]
        policy = "baseline" if mode == "fallback" else variant
        result = monitor.compare_project(root, name, prior, case, order, True, not clean, policy, motion=True)
        result["maxQuantizationLsb"] = quantization
        result["sources"] = segments
        for run in case["runs"]:
            row = result["runs"][run["name"]]
            row["display"] = display_path(run, cut, report["stall"], result["issues"], report["uiDelays"])
            row["pictures"] = visuals(run, cut, segments, tiles)
            if clean:
                require(not run.get("queueEvents") and "fileOpens" not in run, "Instrumented playback")
            elif run["name"] == "cold-before":
                row["aac"] = packet_check(run, packets, segments[1]["frames"][0])
        report["projects"][name] = result
        report["issues"].extend(f"{name}: {i}" for i in result["issues"])
    report["media"] = {file: check.sha(root/file) for file in cache}
    check.write(root/"monitor-pcm.json",report)
    require(not report["issues"], str(report["issues"]))


if __name__ == "__main__":
    action, case, snapshot = sys.argv[1:]
    marker = Path(snapshot)
    mode = (marker/"monitor-motion.txt").read_text(encoding="ascii").strip()
    require(mode in ("zero","trim","fallback") and action in ("prepare","compare"), "Bad motion mode")
    if action == "prepare":
        prepare(Path(case), mode)
    else:
        compare(Path(case), mode, marker)
