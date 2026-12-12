"""Compressed external audio at a nonzero trim and an exact end, using independent FFmpeg references."""
import hashlib
import json
import math
import os
import struct
import sys
import wave
from array import array
from fractions import Fraction
from pathlib import Path

from check import ff, probe, read, run, sha, write

RATE, SPF, SOURCE_IN = 48000, 1600, 12
FRAMES = {"old": 90, "exact": 63, "short": 62}
EXT = {"mp3": "mp3", "aac": "m4a"}


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def media(folder, codec, version):
    return folder / f"{codec}-{version}.{EXT[codec]}"


def source_signal(path, version, length):
    # Different stereo material for every version. The final valid sample is
    # deliberately audible even when a decoder rounds to an AAC or MP3 block.
    pitches = {"old": (331, 487), "exact": (701, 863), "short": (1051, 1291)}
    sound = array("h")
    for sample in range(length):
        t = (sample + 1 - length) / RATE
        for ch, pitch in enumerate(pitches[version]):
            v = (.20 * math.cos(math.tau * (pitch * t + 11 * t * t) + .2 * ch)
                 + .08 * math.cos(math.tau * ((pitch + 601) * t - 9 * t * t) + .4))
            sound.append(round(v * 32767))
    with wave.open(str(path), "wb") as wav:
        wav.setparams((2, 2, RATE, 0, "NONE", "not compressed"))
        wav.writeframes(sound.tobytes())


def decode(path, pcm="s16le"):
    raw = ff("-i", path, "-map", "0:a:0", "-vn", "-ac", "2", "-ar", str(RATE), "-f", pcm, "pipe:1")
    sound = array({"s16le": "h", "f32le": "f"}[pcm])
    sound.frombytes(raw)
    require(len(sound) % 2 == 0, f"Incomplete stereo sample in {path}")
    return sound


def packets(path, payload_hash=False):
    fields = "packet=pts,duration" + (",data_hash" if payload_hash else "")
    hash_option = ["-show_data_hash", "sha256"] if payload_hash else []
    raw = run([Path(os.environ["LOCALCUT_FFMPEG_BIN"]) / "ffprobe.exe", "-v", "error", "-select_streams", "a:0",
               "-show_packets", "-show_entries",
               fields + ":packet_side_data=side_data_type,skip_samples,discard_padding", *hash_option,
               "-of", "json", path])
    return json.loads(raw)["packets"]


def input_details(path, codec, length):
    info = probe(path)
    streams = info["streams"]
    require(len(streams) == 1 and streams[0]["codec_name"] == codec
            and (int(streams[0]["sample_rate"]), streams[0]["channels"]) == (RATE, 2), f"Wrong streams in {path}")
    s = streams[0]
    units = Fraction(s["time_base"]) * RATE
    pkts = packets(path)
    side = [entry for p in pkts for entry in p.get("side_data_list", [])]
    priming = sum(int(e.get("skip_samples", 0)) for e in side)
    discard = sum(int(e.get("discard_padding", 0)) for e in side)
    sound = decode(path)
    samples = len(sound) // 2
    block = 1152 if codec == "mp3" else 1024
    physical = len(pkts) * block
    require(priming > 0 and physical > length, f"{path.name}: no encoded lead-in or padding")
    if codec == "mp3":
        require(discard > 0 and physical - priming - discard == samples == length,
                f"{path.name}: Xing/LAME extent differs from sequential decode: {physical}, {priming}, {discard}, {samples}")
    else:
        # The MOV edit list removes AAC priming. Its sample table or skip side
        # data delimits the final access unit even if a PCM decoder emits it whole.
        packet_end = (int(pkts[-1]["pts"]) + int(pkts[-1]["duration"])) * units
        require(int(pkts[0]["pts"]) * units == -priming and
                Fraction(int(s["duration_ts"])) * units == length and
                (packet_end == length or packet_end - discard == length) and
                0 <= samples - length < block,
                f"{path.name}: AAC presentation differs from {length} samples: {s}, {pkts[0]}, {pkts[-1]}, decoded={samples}")
    last = list(sound[2*(length-1):2*length])
    require(min(abs(v) for v in last) > 500, f"{path.name}: last valid source sample too quiet: {last}")
    return {"file": path.name, "sha256": sha(path), "codec": codec, "sampleRate": RATE, "channels": 2,
            "validSamplesPerChannel": length, "decodedSamplesPerChannel": samples, "decodedTailPadding": samples-length,
            "streamDurationTicks": int(s["duration_ts"]), "timeBase": s["time_base"],
            "formatDuration": info["format"]["duration"], "streamStart": s["start_time"],
            "codecBlockSamples": block, "packets": len(pkts), "physicalPacketSamples": physical,
            "skipSamples": priming, "discardPadding": discard, "encodedTailPadding": physical-priming-length,
            "firstPacket": pkts[0], "lastPacket": pkts[-1], "lastEffectiveStereoSample": last,
            "validPcmSha256": hashlib.sha256(sound[:length*2].tobytes()).hexdigest()}


def prepare(folder):
    plate = folder / "plate.mkv"
    ff("-f", "lavfi", "-i", "color=c=0x777777:s=320x180:r=30", "-frames:v", "90", "-an", "-c:v", "libx264",
       "-threads:v", "2", "-pix_fmt", "yuv420p", "-colorspace", "bt709", "-color_primaries", "bt709",
       "-color_trc", "bt709", "-color_range", "tv", plate)
    inputs = {}
    for version, frames in FRAMES.items():
        n = frames * SPF
        wav = folder / f"reference-{version}.wav"
        source_signal(wav, version, n)
        for codec in EXT:
            path = media(folder, codec, version)
            if codec == "mp3":
                run([os.environ["LOCALCUT_MP3_ENCODER"], "-v", "error", "-nostdin", "-i", wav, "-map", "0:a:0",
                     "-c:a", "libmp3lame", "-q:a", "2", "-write_xing", "1", path])
            else:
                ff("-i", wav, "-map", "0:a:0", "-c:a", "aac", "-b:a", "320k", "-use_editlist", "1",
                   "-movie_timescale", str(RATE), path)
            inputs[path.name] = input_details(path, codec, n)
    write(folder / "compressed-inputs.json", {"sourceInFrame": SOURCE_IN, "inputs": inputs})


def relative_rms(actual, reference):
    signal = sum(v*v for v in reference)
    require(len(actual) == len(reference) and signal > 0, "Invalid comparison window")
    return math.sqrt(sum((a-b)**2 for a, b in zip(actual, reference)) / signal)


def lag(actual, reference, start):
    # Keep the comparison window inside the finite source at both extremes;
    # the rest of this frame, including its last sample, is checked at lag 0.
    return min(range(-96, 97), key=lambda shift: sum(
        (actual[i]-reference[start+i+shift])**2 for i in range(96, len(actual)-96, 4)))


def diagnose_offset(frame, reference, start):
    # Production acceptance is always evaluated at offset zero. A wider search
    # on a failed frame distinguishes an AAC access unit of delay from a short
    # numerical residual. Compare the same interior positions at every lag.
    at = range(256, 1024, 4)
    low = max(-4096, -start - 256)
    high = min(4096, len(reference)-start-1024)
    def error(shift):
        return sum((frame[i]-reference[start+i+shift])**2 for i in at)
    offset = min(range(low, high+1), key=error)
    signal = sum(reference[start+i+offset]**2 for i in at)
    return {"bestOffset": offset, "relativeRms": math.sqrt(error(offset)/signal)}


def child_box(data, wanted):
    """Read the immediate MP4 box, skipping siblings by their declared size."""
    pos = 0
    while pos + 8 <= len(data):
        size, kind = struct.unpack_from(">I4s", data, pos)
        header = 8
        if size == 1:
            size = struct.unpack_from(">Q", data, pos+8)[0]
            header = 16
        elif size == 0:
            size = len(data)-pos
        require(header <= size <= len(data)-pos, f"Invalid MP4 box length {kind!r}")
        if kind == wanted:
            return data[pos+header:pos+size]
        pos += size
    raise ValueError(f"Missing MP4 box {wanted!r}")


def movie_duration(path):
    # ffprobe prints format.duration rounded to microseconds. The movie header
    # distinguishes an exact 50/30 s endpoint from a millisecond-rounded one.
    moov = child_box(memoryview(path.read_bytes()), b"moov")
    mvhd = child_box(moov, b"mvhd")
    require(mvhd[0] in (0, 1), "Unknown movie header version")
    return struct.unpack_from(">IQ" if mvhd[0] else ">II", mvhd, 20 if mvhd[0] else 12)


def presentation(path, info, pkts, count, decoded):
    video, audio = info["streams"]
    scale, ticks = movie_duration(path)
    duration = Fraction(count, RATE)
    vtime, atime = (Fraction(stream["time_base"]) for stream in (video, audio))
    packet_unit = atime * RATE
    first, last = pkts[0], pkts[-1]
    priming = sum(int(side.get("skip_samples", 0)) for side in first.get("side_data_list", []))
    discard = sum(int(side.get("discard_padding", 0)) for side in last.get("side_data_list", []))
    end = (int(last["pts"]) + int(last["duration"])) * packet_unit
    metadata = {"movieTimescale": scale, "movieDurationTicks": ticks,
                "formatDuration": info["format"]["duration"], "sampleRate": RATE,
                "audioTimeBase": audio["time_base"], "audioDurationTicks": int(audio["duration_ts"]),
                "videoTimeBase": video["time_base"], "videoDurationTicks": int(video["duration_ts"]),
                "firstPacket": first, "lastPacket": last, "packetEndSamples": str(end),
                "firstSkip": priming, "lastDiscard": discard}
    issues = []
    if int(video["start_pts"]) != 0 or int(video["duration_ts"])*vtime != duration:
        issues.append("Video presentation does not match the requested interval")
    if int(audio["start_pts"]) != 0 or int(audio["duration_ts"])*atime != duration:
        issues.append(f"Audio presentation differs from {count} samples")
    if Fraction(ticks, scale) != duration or abs(Fraction(info["format"]["duration"])-duration) > Fraction(1, 1_000_000):
        issues.append(f"Movie presentation {ticks}/{scale} differs from {duration}")
    if not (priming > 0 and int(first["pts"])*packet_unit == -priming and
            (end == count or end-discard == count)):
        issues.append(f"AAC packet presentation differs: first PTS {first['pts']}, skip {priming}, end {end}, discard {discard}")
    if decoded != count:
        issues.append(f"Independent sequential decode emitted {decoded} samples per channel, expected {count}")
    return metadata, issues


def compare_baseline(path, old_path, old_report, pkts, count):
    require(sha(old_path) == old_report["fileSha256"] and old_report["validSamplesPerChannel"] == count,
            f"Wrong reference for {path.name}")
    old_packets = packets(old_path, payload_hash=True)
    old_hashes = [p["data_hash"] for p in old_packets]
    hashes = [p["data_hash"] for p in pkts]
    require(all(h.startswith("SHA256:") for h in hashes + old_hashes), "Missing AAC access-unit fingerprint")
    same_units = hashes == old_hashes
    old_pcm, current = decode(old_path, "f32le"), decode(path, "f32le")
    needed = 2*count
    require(len(old_pcm) > needed and len(current) >= needed, "Reference or candidate is missing the valid range")
    old_valid, valid = old_pcm[:needed].tobytes(), current[:needed].tobytes()
    first_tail = needed-2*SPF
    old_tail, tail = old_pcm[first_tail:needed], current[first_tail:needed]
    same_pcm = old_valid == valid
    evidence = {"baselineFileSha256": sha(old_path), "sameAacAccessUnits": same_units,
                "aacAccessUnits": len(hashes), "baselineAacAccessUnits": len(old_hashes),
                "aacAccessUnitListSha256": hashlib.sha256("\n".join(hashes).encode("ascii")).hexdigest(),
                "sameValidDecodedFloatPcm": same_pcm, "validDecodedFloatPcmSha256": hashlib.sha256(valid).hexdigest(),
                "baselineValidDecodedFloatPcmSha256": hashlib.sha256(old_valid).hexdigest(),
                "baselineDecodedTailSamplesPerChannel": len(old_pcm)//2-count,
                "lastFrameExactSamplesPerChannel": [sum(a == b for a,b in zip(tail[ch::2],old_tail[ch::2])) for ch in (0,1)],
                "lastFrameMaxAbsDifference": max(abs(a-b) for a,b in zip(tail,old_tail))}
    return evidence, ([] if same_pcm and same_units else ["AAC access units or effective float PCM differ from previous export"])


def compare_case(folder, codec, version, stem, inputs, baseline):
    path = media(folder, codec, version)
    effective = inputs[path.name]["validSamplesPerChannel"]
    require(sha(path) == inputs[path.name]["sha256"], "Immutable input changed")
    source = decode(path)[:effective*2]
    frames = FRAMES[version] - SOURCE_IN
    count = frames * SPF
    end = folder / codec
    film = end / f"{stem}.mp4"
    info = probe(film)
    video, audio = info["streams"]
    require(video["codec_name"] == "h264" and audio["codec_name"] == "aac" and
            int(video["duration_ts"])*Fraction(video["time_base"]) == Fraction(frames, 30)
            and audio["channels"] == 2 and int(audio["sample_rate"]) == RATE,
            f"Unexpected output streams in {film}")
    exported = decode(film)
    presented = int(audio["duration_ts"]) * Fraction(audio["time_base"]) * RATE
    require(len(exported)//2 >= count, f"Output is missing valid samples: {film}")
    pkts = packets(film, payload_hash=baseline is not None)
    timing, issues = presentation(film, info, pkts, count, len(exported)//2)
    preservation = {}
    if baseline:
        old = read(baseline / "compressed-media.json")["outputs"][f"{codec}/{stem}"]
        preservation["previousExport"], preservation_issues = compare_baseline(
            film, baseline / codec / film.name, old, pkts, count)
        issues.extend(preservation_issues)
    raw_graph = (end / f"{stem}-last.s16le").read_bytes()
    graph = array("h")
    graph.frombytes(raw_graph)
    require(len(graph) == SPF*2, f"Missing final stereo samples from the program graph: {stem}")
    channels = []
    for ch in range(2):
        ref = source[ch::2]
        out = exported[ch::2]
        final = ref[-SPF:]
        program = graph[ch::2]
        deltas = [abs(a-b) for a, b in zip(program, final)]
        windows, worst = {}, 0.
        for frame in range(frames):
            pos = frame * SPF
            src = (SOURCE_IN + frame) * SPF
            got = out[pos:pos+SPF]
            rms = relative_rms(got, ref[src:src+SPF])
            worst = max(worst, rms)
            if frame in (0, frames//2, frames-2, frames-1):
                shift = lag(got, ref, src)
                windows[str(frame)] = {"relativeRms": rms, "bestOffset": shift}
                if shift or rms >= .12:
                    windows[str(frame)]["wideOffsetDiagnostic"] = diagnose_offset(got, ref, src)
                if shift:
                    issues.append(f"ch{ch} output frame {frame}: lag {shift}")
        tail = out[count-64:count]
        tail_rms = relative_rms(tail, final[-64:])
        last_rms = windows[str(frames-1)]["relativeRms"]
        channels.append({"channel": ch, "framesChecked": frames, "worstFrameRelativeRms": worst, "windows": windows,
                         "lastFrameRelativeRms": last_rms, "last64RelativeRms": tail_rms,
                         "sourceLastSample": final[-1], "graphLastSample": program[-1], "exportLastSample": out[count-1],
                         "graphFrameMaxAbsErrorLsb": max(deltas), "graphLast64MaxAbsErrorLsb": max(deltas[-64:]),
                         "graphExactSamples": deltas.count(0)})
        if max(deltas) > 1:
            channels[-1]["graphWideOffsetDiagnostic"] = diagnose_offset(program, ref, effective-SPF)
        if max(deltas) > 1 or worst >= .12 or tail_rms >= .15:
            issues.append(f"ch{ch}: graph peak {max(deltas)} LSB, worst frame RMS {worst:.4f}, last64 RMS {tail_rms:.4f}")
    return {"fileSha256": sha(film), "sourceSha256": sha(path), "validFrameCount": frames,
            "validSamplesPerChannel": count, "presentedSamples": float(presented),
            "decodedSamplesPerChannel": len(exported)//2, "decodedTailPadding": len(exported)//2-count,
            "lastSourceSampleIndex": effective-1, "lastOutputSampleIndex": count-1,
            "presentation": timing, **preservation, "channels": channels, "issues": issues}


def source_monitor(folder):
    source = decode(media(folder, "aac", "exact"))
    results, issues = {}, []
    for mode in ("fresh", "sequential", "reseek"):
        for frame in (0, 7, 8, 12):
            name = f"{mode}-{frame}"
            stored = array("h")
            stored.frombytes((folder / "aac" / f"source-{name}.s16le").read_bytes())
            require(len(stored) == 2*SPF, f"Incomplete source monitor frame {name}")
            results[name] = []
            for channel in range(2):
                ref = source[channel::2]
                pos = frame * SPF
                actual = stored[channel::2]
                expected = ref[pos:pos+SPF]
                error = max(abs(a-b) for a,b in zip(actual, expected))
                detail = {"channel": channel, "maxAbsErrorLsb": error,
                          "relativeRms": relative_rms(actual, expected)}
                if error > 1:
                    detail["wideOffsetDiagnostic"] = diagnose_offset(actual, ref, pos)
                    issues.append(f"AAC source {name} ch{channel}: {error} LSB")
                results[name].append(detail)
    return results, issues


def compare(folder):
    inputs = read(folder / "compressed-inputs.json")["inputs"]
    baseline_path = os.environ.get("FRAMERAI_AUDIO_TAIL_BASELINE")
    baseline = Path(baseline_path) if baseline_path else None
    reports, issues = {}, []
    for codec in EXT:
        for version, stem in (("exact", "exact"), ("short", "prefix")):
            name = f"{codec}/{stem}"
            reports[name] = compare_case(folder, codec, version, stem, inputs, baseline)
            issues.extend(name + " " + msg for msg in reports[name]["issues"])
        require(not (folder / codec / "short.mp4").exists(), f"{codec}: published an incomplete full export")
    monitor, monitor_issues = source_monitor(folder)
    issues.extend(monitor_issues)
    write(folder / "compressed-media.json", {"outputs": reports, "sourceMonitor": monitor, "issues": issues})
    require(not issues, "Compressed audio differs: " + "; ".join(issues))


if __name__ == "__main__":
    mode, directory = sys.argv[1:]
    {"prepare": prepare, "compare": compare}[mode](Path(directory).resolve(strict=True))
