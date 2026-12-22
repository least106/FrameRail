"""Verify trim project A captures and range export with each scoped reader."""
import hashlib
import math
import sys
from fractions import Fraction
from pathlib import Path

from check import FPS, RATE, SPF, ff, local_lag, probe, samples, write

WIDTH, HEIGHT = 1920, 1080
START, CUT, END = 20, 24, 32
DURATION = Fraction(END - START, FPS)
READERS = ("scope-baseline", "scope-off", "scope-on")


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def pictures(path, codes, still):
    info = probe(path)
    streams = info["streams"]
    video = streams[0]
    require((video["width"], video["height"]) == (WIDTH, HEIGHT), f"Wrong size: {path}")
    if still:
        require(len(streams) == 1 and video["codec_name"] == "png", f"Expected PNG: {path}")
        fmt, size, stride = "rgb24", WIDTH*HEIGHT*3, 3
    else:
        require([s["codec_name"] for s in streams] == ["h264", "aac"]
                and video["pix_fmt"] == "yuv420p" and Fraction(video["avg_frame_rate"]) == FPS
                and streams[1]["channels"] == 2 and int(streams[1]["sample_rate"]) == RATE,
                f"Wrong H.264/AAC format: {path}")
        require(Fraction(info["format"]["duration"]) == DURATION
                and all(int(s["start_pts"]) == 0 and int(s["duration_ts"])*Fraction(s["time_base"]) == DURATION
                        for s in streams), f"Unexpected stream or container duration: {path}")
        fmt, size, stride = "yuv420p", WIDTH*HEIGHT*3//2, 1
    raw = ff("-xerror", "-i", path, "-map", "0:v:0", "-fps_mode", "passthrough",
             "-pix_fmt", fmt, "-f", "rawvideo", "pipe:1")
    require(len(raw) == len(codes)*size, f"Wrong decoded picture count: {path}")
    hashes = []
    for i, code in enumerate(codes):
        frame = memoryview(raw)[i*size:(i+1)*size]
        # Native-size centers of the nine motion cells. Read red in PNG, luma in MP4.
        cells = [frame[stride*(72*WIDTH+96+204*bit)] for bit in range(9)]
        require(all(c < 64 or c > 192 for c in cells)
                and sum(1 << bit for bit,c in enumerate(cells) if c > 192) == code,
                f"Wrong motion code: {path} frame {i}, expected {code}")
        hashes.append(digest(frame))
    return hashes


def stereo(path):
    return ff("-xerror", "-i", path, "-map", "0:a:0", "-f", "f32le", "pipe:1")


def reference(fixture):
    # Rebuild the full splice from sequential source decodes so the lag search
    # has real samples on both sides even at the ends of the exported range.
    graph = (fixture/"splice-a/program.f32le").read_bytes()
    left, right = stereo(fixture/"left.mp4"), stereo(fixture/"right.mp4")
    step = SPF*8
    require(len(graph) == 63*step and graph == left[9*step:33*step]+right[11*step:50*step],
            "Program reference differs from the independently trimmed source audio")
    return samples(graph)


def inspect_sound(path, expected):
    pcm = stereo(path)
    count = (END-START)*SPF
    require(len(pcm) == count*8, f"Expected {count} stereo presentation samples: {path}")
    lead, edge = START*SPF, (CUT-START)*SPF
    channels = []
    for ch in range(2):
        got, ref = samples(pcm)[ch::2], expected[ch::2]
        per_frame = []
        for at in range(0, count, SPF):
            frame, base = got[at:at+SPF], ref[lead+at:lead+at+SPF]
            error = sum((v-u)**2 for v,u in zip(frame, base))
            energy = sum(v*v for v in base)
            require(energy > 0 and error < .12**2 * energy
                    and local_lag(frame, ref, lead+at) == 0,
                    f"AAC mismatch: {path} channel {ch} frame {at//SPF}")
            per_frame.append(math.sqrt(error/energy))
        edges = {}
        for side, first in (("before", edge-256), ("after", edge)):
            scores = {lag: sum((got[i]-ref[lead+i+lag])**2 for i in range(first,first+256))
                      for lag in range(-96,97)}
            require(scores[0] < min(v for k,v in scores.items() if k),
                    f"AAC misaligned {side} cut: {path} channel {ch}")
            edges[side] = 0
        channels.append({"channel": ch, "cutBestOffsets": edges, "worstFrameRelativeRms": max(per_frame)})
    return {"samplesPerChannel": count, "decodedFloatSha256": digest(pcm), "channels": channels}


def check_gain(case, fixture):
    reference = (fixture/"splice-a/program.s16le").read_bytes()[23*SPF*4:28*SPF*4]
    normal = (case/"splice-a/monitor-program.s16le").read_bytes()
    changed = (case/"splice-a/monitor-gain.s16le").read_bytes()
    require(normal == reference and len(changed) == len(normal) == 5*SPF*4,
            f"Program capture does not match reference: {case}")
    gain = 10**(-6/20)
    error = max(abs(a-gain*b) for a,b in zip(samples(changed, "h"), samples(reference, "h")))
    require(error <= 2, f"Gain or alignment mismatch: {case}")
    return {"changedPcm": digest(changed), "maxErrorLsb": error}


def compare(out):
    expected = reference(out/"fixture")
    codes = [128+9+f if f < CUT else 256+11+f-CUT for f in range(START,END)]
    readers = {}
    for name in READERS:
        case = out/name
        video = case/"range.mp4"
        result = {"volume": check_gain(case, out/"fixture"),
                  "sourceRgb": pictures(case/"source.png", [267], True)[0],
                  "programRgb": pictures(case/"program.png", [267], True)[0],
                  "exportYuv": pictures(video, codes, False),
                  "audio": inspect_sound(video, expected)}
        require(not readers or result == readers["scope-baseline"],
                f"Capture pixels, decoded video or stereo PCM differ from the original reader: {name}")
        readers[name] = result
    write(out/"scope-output.json", {"status": "passed", "range": [START, END], "cut": CUT,
                                    "expectedCodes": codes, "durationSeconds": float(DURATION),
                                    "readers": readers})


if __name__ == "__main__":
    compare(Path(sys.argv[1]))
