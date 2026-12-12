"""Build a timestamp-aware PCM oracle for the fixed sparse Matroska experiment."""
import argparse
import hashlib
import json
from fractions import Fraction
from pathlib import Path
import subprocess

def run(args):
    return subprocess.check_output([str(x) for x in args], creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))

def main():
    if not __debug__:
        raise RuntimeError("Run with Python assertions enabled")
    ap = argparse.ArgumentParser()
    ap.add_argument("ffmpeg_dir", type=Path)
    ap.add_argument("sparse", type=Path)
    ap.add_argument("directory", type=Path)
    ap.add_argument("--keep-tail", action="store_true",
                    help="retain every decoded suffix sample before resampling the last preview frame")
    args = ap.parse_args()
    dest = args.directory
    dest.mkdir(parents=True, exist_ok=False)
    ffmpeg = args.ffmpeg_dir / "ffmpeg.exe"
    meta = json.loads(run([args.ffmpeg_dir / "ffprobe.exe", "-v", "error", "-select_streams", "a:0",
                           "-show_streams", "-show_packets", "-show_entries",
                           "stream=codec_name,time_base,sample_rate,channels:packet=pts,size", "-of", "json", args.sparse]))
    st, = meta["streams"]
    assert st["codec_name"] == "pcm_s16le" and int(st["sample_rate"]) == 44100 and st["channels"] == 2
    packets = meta["packets"]
    gaps = [i for i in range(1, len(packets)) if int(packets[i]["pts"]) - int(packets[i-1]["pts"]) > 100]
    split, = gaps
    assert int(packets[split-1]["pts"]) == 3007 and int(packets[split]["pts"]) == 955027
    prefix = sum(int(p["size"]) for p in packets[:split])
    suffix = round(Fraction(st["time_base"]) * int(packets[split]["pts"]) * 44100)
    raw = run([ffmpeg, "-nostdin", "-v", "error", "-i", args.sparse, "-map", "0:a:0", "-c:a", "pcm_s16le", "-f", "s16le", "-"])
    assert len(raw) == sum(int(p["size"]) for p in packets) and prefix % 4 == 0
    timeline = dest / "timeline.s16"
    packet_end = suffix + (len(raw)-prefix)//4
    native_length = max(960 * 44100, packet_end) if args.keep_tail else 960 * 44100
    with timeline.open("xb") as f:
        f.write(raw[:prefix])
        f.seek(suffix * 4)
        f.write(raw[prefix:])
        f.truncate(native_length * 4)
    hashes = {}
    for rate in (44100, 48000):
        ref = dest / f"reference-{rate}.f32"
        run([ffmpeg, "-nostdin", "-v", "error", "-n", "-f", "s16le", "-ar", 44100, "-ac", 2, "-i", timeline,
             "-ar", rate, "-ac", 2, "-c:a", "pcm_f32le", "-f", "f32le", ref])
        assert ref.stat().st_size == ((native_length * rate + 44099) // 44100) * 8
        with ref.open("rb") as f:
            hashes[ref.name] = hashlib.file_digest(f, "sha256").hexdigest()
    (dest / "reference.json").write_text(json.dumps({"nativeLength":native_length, "decodedPacketEnd":packet_end, "keptTail":args.keep_tail, "prefixSamples":prefix//4,"suffixFirstSample":suffix,
        "basis":"sequentially decoded native samples; re-anchor once at the first post-gap packet PTS, rounded to nearest native sample",
        "sha256":hashes},indent=2), encoding="utf-8")

if __name__ == "__main__":
    main()
