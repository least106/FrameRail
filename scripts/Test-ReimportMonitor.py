"""Compare the program monitor's actual SDL pulls with the verified edit, in sample time."""
import hashlib
import json
import sys
from array import array
from pathlib import Path

SPF = 1600  # 48 kHz, 30 fps. All sample positions below are per channel.
PROJECTS = {"splice-a": (24, 63), "splice-b": (31, 69)}
# Rolling seeks reuse the editor opened for cold-after.
PLAYBACK = (
    ("cold-before", -1, 4), ("inside-before", -12, -6), ("inside-after", 12, 18),
    ("cold-after", 1, 7), ("cross", -8, 8),
    ("early", -18, -12), ("jump-after", 4, 10), ("return-before", -8, 8), ("return-after", 1, 7),
)


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def sha(data):
    return hashlib.sha256(data).hexdigest()


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def unpack(data, fmt):
    samples = array(fmt)
    samples.frombytes(data)
    if sys.byteorder != "little":
        samples.byteswap()
    return samples


def edge_comparison(actual, reference, start, index):
    # Identical positions in the actual signal for every candidate offset.
    # No shifted sample participates in acceptance.
    window = actual[index:index+256]
    at = start + index
    require(len(window) == 256 and at >= 96 and at + len(window) + 96 <= len(reference),
            "Boundary correlation would leave the reference")
    zero = sum((value - reference[at+i])**2 for i, value in enumerate(window))
    nearest = min((sum((value - reference[at+i+offset])**2 for i, value in enumerate(window)),
                   abs(offset), offset) for offset in range(-96, 97) if offset)
    return {"firstSample": at, "samples": len(window), "exactSamples": sum(
                value == reference[at+i] for i, value in enumerate(window)),
            "bestOffset": 0 if zero <= nearest[0] else nearest[2],
            "uniqueZeroOffset": zero < nearest[0]}


def channel_comparison(actual, reference, floats, start, cut):
    expected = reference[start:start+len(actual)]
    errors = [abs(v-r) for v,r in zip(actual, expected)]
    frames = []
    for i in range(0, len(actual), SPF):
        frame = errors[i:i+SPF]
        frames.append({"frame": (start+i)//SPF, "mismatches": sum(bool(e) for e in frame),
                       "maxDifferenceLsb": max(frame)})
    edges = {"first": 0, "last": len(actual)-256}
    if start < cut < start + len(actual):
        edges.update({"beforeCut": cut-start-256, "afterCut": cut-start})
    windows = {name: edge_comparison(actual, reference, start, index) for name,index in edges.items()}
    wrong = next((i for i,e in enumerate(errors) if e), None)
    result = {"samples": len(actual), "exactSamples": errors.count(0), "maxDifferenceLsb": max(errors),
              "maxDifferenceFromFloatReference": max(abs(v/32768.0-floats[start+i]) for i,v in enumerate(actual)),
              "firstSampleValue": actual[0], "lastSampleValue": actual[-1],
              "expectedFirstValue": expected[0], "expectedLastValue": expected[-1],
              "windows": windows, "frames": frames}
    if wrong is not None:
        # Identify an old position when a complete wrong PCM window matches another point.
        offset = min(wrong, len(actual) - 256)
        head = actual[offset:offset+256].tobytes()
        raw = reference.tobytes()
        found = raw.find(head)
        while found >= 0 and found % 2:
            found = raw.find(head, found+1)
        result["firstMismatch"] = {"sample": start+wrong, "actual": actual[wrong],
                                   "expected": expected[wrong], "windowStart": start+offset,
                                   "windowMatchesProgramAt": found//2 if found >= 0 else None}
    return result


def queue_timing(events, stages, play, first, prior, tag, stream_mode=None):
    # The producer can be working on frame two before SDL asks for it.
    # Only the overlap with the second call contributes to its latency.
    begin, returned, request, ready = [stage["ns"] for stage in stages]
    target = first + 1
    rows = sorted(events, key=lambda row: row["ns"])

    def single(records, event, position):
        hits = [r for r in records if r["event"] == event and r["position"] == position]
        require(len(hits) == 1, f"{tag}: expected one {event} for frame {position}")
        return hits[0]

    push1 = single(rows, "enqueue", first)
    push = single(rows, "enqueue", target)
    pop1 = single(rows, "dequeue", first)
    pop = single(rows, "dequeue", target)
    require(play <= push1["ns"] <= push["ns"] <= pop["ns"] <= ready
            and max(begin, push1["ns"]) <= pop1["ns"] <= returned and request <= pop["ns"],
            f"{tag}: invalid read-ahead or SDL queue order")
    worker = push["thread"]
    require(push1["thread"] == worker and pop1["thread"] == pop["thread"] != worker,
            f"{tag}: unexpected producer or consumer thread")
    frame = [r for r in rows[rows.index(push1)+1:rows.index(push)] if r["thread"] == worker]
    steps = ("getBegin", "getEnd", "audioBegin", "audioEnd", "imageBegin", "imageEnd")
    marks = [single(frame, step, -1 if step == "getBegin" else target)["ns"] for step in steps]
    require(marks == sorted(marks), f"{tag}: unexpected second frame rendering order")
    get_begin, get_end, audio_begin, audio_end, image_begin, image_end = marks
    phases = {"get": (get_begin, get_end), "audio": (audio_begin, audio_end),
              "image": (image_begin, image_end), "queueWake": (push["ns"], pop["ns"])}

    def overlap(start, end):
        return max(0, min(end, ready) - max(start, request))

    times = {key: overlap(*pair) for key, pair in phases.items()}
    times["other"] = ready - request - sum(times.values())
    times["enqueued"] = push["ns"] - play
    for key, (start, end) in phases.items():
        times[key + "Full"] = end - start

    cut = prior["cutFrame"]
    segment = prior["sources"][int(target >= cut)]
    resource = Path(segment["source"]).name
    source_frame = segment["frames"][0] + target - (cut if target >= cut else 0)
    audio = single(frame, "audioSource", source_frame)
    # The unlinked control shifts only video, retaining the archived program PCM.
    video_frame = source_frame - 3 if stream_mode == "offset" else source_frame
    video = single(frame, "videoSource", video_frame)
    require(audio["reader"] != video["reader"], f"{tag}: expected independent timeline readers")
    require(audio_begin <= audio["ns"] <= audio_end and image_begin <= video["ns"] <= image_end,
            f"{tag}: wrong source timing")
    for source, position in ((audio, source_frame), (video, video_frame)):
        require(source["resource"] == resource and source["reader"] > 0,
                f"{tag}: expected source {resource} at {position}")
        reader = [r for r in frame if r["reader"] == source["reader"]]
        setup = single(reader, "setupBegin", position)
        require(setup["resource"] == resource and get_begin <= setup["ns"] <= get_end,
                f"{tag}: source setup disagrees with reader")

    if stream_mode:
        # Only count the second frame on the read-ahead thread. Do not credit
        # fewer calls when a reader or a probe was missing from the trace.
        skip = stream_mode != "baseline" and target == cut
        expected = (2 if skip else 3) if target == cut else 0
        for source, marker in ((audio, "reuseVideoClock"), (video, "skipAudioOpen")):
            own = [r for r in frame if r["reader"] == source["reader"]]
            for event in ("formatOpenBegin", "streamInfoBegin"):
                require(sum(r["event"] == event for r in own) == expected,
                        f"{tag}: expected {expected} {event} events for {source['event']}")
            markers = [r["event"] for r in own if r["event"] in ("reuseVideoClock", "skipAudioOpen")]
            require(markers == ([marker] if skip else []), f"{tag}: wrong stream policy for {source['event']}")

    # These nested durations describe the phases above. In particular,
    # packet-worker reads may overlap the video decoder's work.
    calls = {}
    for key in ("setup", "formatOpen", "streamInfo", "basicInfo", "codecOpen",
                "audioSeek", "audioRead", "audioSend", "audioReceive",
                "videoSeek", "videoWait", "videoSend", "videoReceive", "videoConvert", "videoRead"):
        background = key == "videoRead"
        scope = rows if background else frame
        pair = [r for r in scope if r["event"] in (key + "Begin", key + "End")
                and (not background or r["reader"] == video["reader"])]
        if background:
            lower, upper = video["ns"], image_end
        elif key.startswith("audio"):
            lower, upper = audio_begin, audio_end
        elif key.startswith("video"):
            lower, upper = image_begin, image_end
        else:
            lower, upper = get_begin, get_end
        times[key] = calls[key] = 0
        start = None
        for i, row in enumerate(pair):
            if row["event"] == key + "Begin":
                require(start is None, f"{tag}: nested {key} calls")
                start = row
                continue
            if start is None and background and i == 0:
                # A worker read already in progress when the trace was armed.
                start = dict(row, ns=play)
            require(start and start["thread"] == row["thread"] and start["reader"] == row["reader"],
                    f"{tag}: unmatched {key} end")
            if background:
                require(row["thread"] != worker, f"{tag}: packet reader ran on the render thread")
            else:
                if key.startswith(("audio", "video")):
                    source = audio if key.startswith("audio") else video
                    require(row["reader"] == source["reader"], f"{tag}: wrong {key} reader")
                require(lower <= start["ns"] <= row["ns"] <= upper, f"{tag}: misplaced {key}")
            if start["ns"] <= upper and row["ns"] >= lower:
                times[key] += overlap(max(lower, start["ns"]), min(upper, row["ns"]))
                calls[key] += 1
            start = None
        if start is not None:
            require(background, f"{tag}: unmatched {key} start")
            if start["ns"] < upper:
                times[key] += overlap(max(lower, start["ns"]), upper)
                calls[key] += 1
    if stream_mode:
        require(calls["formatOpen"] == calls["streamInfo"] == 2 * expected and calls["setup"] == 2,
                f"{tag}: unexpected stream setup or probe count")
        if target == cut:
            require(calls["audioSeek"] and calls["videoSeek"], f"{tag}: missing independent seeks")
    if target == cut:
        require(calls["formatOpen"] == calls["streamInfo"] > 0 and calls["basicInfo"] > 0,
                f"{tag}: missing next-source open or stream probe")
        require(calls["audioSend"] and calls["audioReceive"] and calls["videoSend"]
                and calls["videoReceive"] and calls["videoWait"] and calls["audioRead"],
                f"{tag}: incomplete next-source packet and codec trace")
    for stream in ("audio", "video"):
        times[stream + "Decode"] = times[stream + "Send"] + times[stream + "Receive"]
    return {key: ns / 1e6 for key, ns in times.items()}, calls


def compare_project(root, name, prior, live, order, require_stages, require_queue=False, stream_mode=None, *, motion=False):
    cut, frames = PROJECTS[name]
    require((prior["cutFrame"], prior["frames"]) == (cut, frames) and not prior["issues"]
            and prior["sameSourceProgramFloatPcm"] and (motion or prior["sameDecodedFloatPcm"]),
            f"{name} needs the verified previous program")
    binary = (root/name/"program.s16le").read_bytes()
    fp = (root/name/"program.f32le").read_bytes()
    require(len(binary) == frames*SPF*4 and sha(binary) == prior["programS16Sha256"]
            and len(fp) == frames*SPF*8 and sha(fp) == prior["programF32Sha256"],
            f"{name} reference changed")
    reference = unpack(binary, "h")
    floats = unpack(fp, "f")
    ref_ch = [reference[ch::2] for ch in (0, 1)]
    float_ch = [floats[ch::2] for ch in (0, 1)]
    labels = [run["name"] for run in live["runs"]]
    reverse = PLAYBACK[3:] + PLAYBACK[2::-1]
    playback = reverse if order == "reverse" else PLAYBACK
    require((live["cutFrame"], live["frames"]) == (cut, frames)
            and labels == [row[0] for row in playback], f"{name} playback order disagrees with requested {order}: {labels}")
    runs, issues = {}, []
    last_version = 0
    for run, (label, left, right) in zip(live["runs"], playback):
        a, b = cut+left, cut+right
        start, end = a*SPF, b*SPF
        count = end - start
        pcm = f"{name}/monitor-{label}.s16le"
        require(run["pcm"] == pcm, f"{name}/{label} capture path mismatch")
        raw = (root/pcm).read_bytes()
        if (run["startFrame"], run["endFrame"], run["pausedFrame"]) != (a, b, a):
            issues.append(f"{label}: wrong requested range or displayed seek target")
        if not (run["playVersion"] > run["pausedVersion"] > run["previousPlayingVersion"] == last_version):
            issues.append(f"{label}: wrong playback/seek request generation")
        if run["pullSamplesAfterPausedPaint"] != 0:
            issues.append(f"{label}: old audio after target was displayed")
        clock = run["clockNs"]
        seek, paint, play = (clock[key] for key in ("seekPress", "pausedPaint", "playRelease"))
        audio, video, old = (clock[key] for key in ("firstAudio", "firstVideo", "lastOldAudio"))
        if not (0 < seek <= paint < play <= min(audio, video)) or run["firstVideoFrame"] != a:
            issues.append(f"{label}: invalid click, callback or first painted frame")
        stages = run.get("mltFrameReads", [])
        mlt = {}
        events = run.get("queueEvents", [])
        queue_ms, queue_calls = {}, {}
        if stages or require_stages or require_queue or events:
            require(len(stages) == 4 and [s["position"] for s in stages] == [-1, a, -1, a + 1],
                    f"{name}/{label}: missing preroll or wrong MLT frame positions")
            begin, first, preroll, second = [s["ns"] for s in stages]
            require(play <= begin <= first <= preroll <= second <= min(audio, video),
                    f"{name}/{label}: unexpected MLT, SDL or Qt event order")
            mlt = {"firstReadStart": (begin-play)/1e6, "firstReady": (first-play)/1e6,
                   "secondReadStart": (preroll-play)/1e6, "secondReady": (second-play)/1e6,
                   "firstReadDuration": (first-begin)/1e6, "secondReadDuration": (second-preroll)/1e6}
        if events or require_queue:
            queue_ms, queue_calls = queue_timing(events, stages, play, a, prior, f"{name}/{label}", stream_mode)
        direction = None
        if last_version:
            presented = run["frameAtSeekPress"]
            last_sample = run["lastAudioSampleAtSeekPress"]
            require(0 <= presented < frames and 0 <= last_sample < frames * SPF,
                    f"{name}/{label}: invalid rolling position at ruler press")
            audio_frame = last_sample // SPF
            if label == "jump-after":
                direction = "forward"
                if not (max(presented, audio_frame) < cut <= a):
                    issues.append(f"{label}: forward seek did not cross the cut from both observed positions")
            else:
                direction = "backward"
                if not a < min(presented, audio_frame):
                    issues.append(f"{label}: expected backward seek from both observed positions")
            if old is None or not (0 < old <= paint) or (old >= seek) != (run["pullSamplesWhileSeeking"] > 0):
                issues.append(f"{label}: last old delivery contradicts the seek observations")
        elif old is not None:
            issues.append(f"{label}: unexpected old delivery on fresh start")
        last_version = 0 if label in ("cold-before", "inside-before", "inside-after", "return-after") else run["playVersion"]
        if (run["firstSample"] != start or run["samples"] != count or run["channels"] != 2
                or not run["contiguous"] or run["callbacks"] <= 0):
            issues.append(f"{label}: discontinuous, incomplete or stale SDL callback positions")
        # The queue observer sees only media. The device observer also sees SDL's
        # zero-fill when the device asks for more samples than the queue holds.
        device = run["deviceRequests"]
        if stream_mode and device["startupEmptySamples"]:
            issues.append(f"{label}: device requested empty audio during startup")
        if (device["firstSample"] != start or device["samples"] != count or device["callbacks"] <= 0
                or not device["validFormat"] or device["underflowSamples"] or device["underflows"]):
            issues.append(f"{label}: device request window has missing PCM, invalid format or zero-fill")
        require(len(raw) == count * 4, f"{label}: captured {len(raw)//4} stereo samples, expected {count}")
        actual = unpack(raw, "h")
        channels = [channel_comparison(actual[ch::2], ref_ch[ch], float_ch[ch], start, cut*SPF)
                    for ch in (0, 1)]
        same = raw == binary[start*4:end*4]
        if not same:
            issues.append(f"{label}: SDL differs from program at requested sample positions")
        if any(not w["uniqueZeroOffset"] for channel in channels for w in channel["windows"].values()):
            issues.append(f"{label}: audio window does not uniquely match offset zero")
        runs[label] = {"mltMs": mlt, "queueMs": queue_ms, "queueCalls": queue_calls,
                       "firstFrame": a, "endFrameExclusive": b, "firstSample": start, "lastSample": end-1,
                       "seekDirection": direction, "frameAtSeekPress": run["frameAtSeekPress"],
                       "lastAudioSampleAtSeekPress": run["lastAudioSampleAtSeekPress"],
                       "observedFirstSample": run["firstSample"], "callbacks": run["callbacks"],
                       "deviceRequests": device, "firstVideoFrame": run["firstVideoFrame"],
                       "pullSamplesWhileSeeking": run["pullSamplesWhileSeeking"],
                       "pullSamplesAfterPausedPaint": run["pullSamplesAfterPausedPaint"],
                       "responseMs": {"firstAudio": (audio-play)/1e6, "firstVideo": (video-play)/1e6,
                                      "pausedPaintAfterSeek": (paint-seek)/1e6,
                                      "lastOldAfterSeek": None if old is None else (old-seek)/1e6},
                       "samplesPerChannel": count, "sameProgramS16": same, "pcmSha256": sha(raw),
                       "referenceSliceSha256": sha(binary[start*4:end*4]), "channels": channels}
    for first, repeat in (("cold-after", "return-after"), ("cross", "return-before")):
        if runs[first]["pcmSha256"] != runs[repeat]["pcmSha256"]:
            issues.append(f"{repeat}: replay differs from {first}")
    return {"cutFrame": cut, "frames": frames, "programS16Sha256": sha(binary),
            "programF32Sha256": sha(fp), "runs": runs, "issues": issues}


def compare(root, order_path):
    report = {"projects": {}, "issues": []}
    try:
        order = order_path.read_text(encoding="ascii").strip()
        require(order in ("forward", "reverse"), f"Invalid requested monitor order: {order}")
        report["requestedOrder"] = order
        previous = read_json(root/"reimport-media.json")
        live = read_json(root/"splice-monitor.json")
        require(not previous["issues"] and live["status"] == "passed", "Invalid input or monitor capture")
        require_stages = order_path.with_name("monitor-stages.txt").is_file()
        require_queue = order_path.with_name("monitor-queue.txt").is_file()
        marker = order_path.with_name("monitor-streams.txt")
        stream_mode = None
        if marker.is_file():
            stream_mode = marker.read_text(encoding="ascii").strip()
            require(require_queue and require_stages and stream_mode in ("baseline", "candidate", "offset"),
                    "Invalid stream experiment configuration")
            report["streamMode"] = stream_mode
        for name in PROJECTS:
            case = compare_project(root, name, previous["cases"][name], live["cases"][name],
                                   order, require_stages, require_queue, stream_mode)
            report["projects"][name] = case
            report["issues"].extend(f"{name}: {issue}" for issue in case["issues"])
    except (KeyError, ValueError, OSError, TypeError) as exc:
        report["issues"].append(str(exc))
    (root/"monitor-pcm.json").write_text(json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False)
                                         + "\n", encoding="utf-8")
    require(not report["issues"], "\n".join(report["issues"]))


if __name__ == "__main__":
    compare(Path(sys.argv[1]).resolve(strict=True), Path(sys.argv[2]))
