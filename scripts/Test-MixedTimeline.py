"""Independent media references and checks for the mixed FrameRai timeline (Python 3)."""
import hashlib
import json
import math
import os
import shutil
import subprocess
import sys
import wave
from array import array
from fractions import Fraction
from pathlib import Path

FPS, RATE, SPF = 30, 48000, 1600
CUTS = (24, 45, 90, 105)
EXPORT = (15, 112)
PLAY = (12, 114)
NAMES = ("pcm.mkv", "aac.mp4", "bed.mp3")


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def write(path, data):
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False, allow_nan=False) + "\n", encoding="utf-8")


def sha(path):
    with path.open("rb") as src:
        h = hashlib.sha256()
        for block in iter(lambda: src.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def run(args):
    result = subprocess.run(args, capture_output=True, timeout=90)
    if result.returncode:
        raise RuntimeError(f"{args[0]} returned {result.returncode}: {result.stderr.decode('utf-8', 'replace')[-3000:]}")
    return result.stdout


def ff(*args):
    return run([Path(os.environ["LOCALCUT_FFMPEG_BIN"]) / "ffmpeg.exe", "-v", "error", "-nostdin", *args])


def probe(path):
    return json.loads(run([Path(os.environ["LOCALCUT_FFMPEG_BIN"]) / "ffprobe.exe", "-v", "error",
                           "-show_streams", "-show_format", "-of", "json", path]))


def signal(path, rate, source):
    # Distinct nonperiodic stereo chirps. Both stems are audible at both picture cuts.
    data = array("h")
    for i in range(5 * rate):
        t = i / rate
        for ch in range(2):
            a = (137 + 173 * source + 83 * ch) * t + (53 + 31 * source + 9 * ch) * t * t
            b = (1237 + 211 * source - 101 * ch) * t + (9 + 6 * ch + source) * t ** 3
            sample = .115 * math.sin(math.tau * a) + .055 * math.sin(math.tau * b + .4 * source)
            data.append(round(32767 * sample))
    with wave.open(str(path), "wb") as f:
        f.setparams((2, 2, rate, 0, "NONE", "not compressed"))
        f.writeframes(data.tobytes())


def prepare(out):
    original, refs = out / "original", out / "references"
    original.mkdir()
    refs.mkdir()
    for source, (name, rate) in enumerate(zip(NAMES, (44100, 48000, 48000))):
        wav = refs / f"{source}.wav"
        signal(wav, rate, source)
        path = original / name
        if source == 2:
            run([os.environ["LOCALCUT_MP3_ENCODER"], "-v", "error", "-nostdin", "-i", wav,
                 "-c:a", "libmp3lame", "-q:a", "2", path])
        else:
            filters = ["hflip"] if source else []
            filters.append("drawbox=x=0:y=0:w=320:h=24:color=black:t=fill")
            for bit in range(9):
                if bit == 8 and not source:
                    continue
                box = f"drawbox=x={6 + 34 * bit}:y=4:w=20:h=16:color=white:t=fill"
                filters.append(box if bit == 8 else box + f":enable='bitand(n,{1 << bit})'")
            audio = ["-c:a", "aac", "-b:a", "320k"] if source else ["-c:a", "pcm_s16le"]
            ff("-f", "lavfi", "-i", "testsrc2=size=320x180:rate=30:duration=5", "-i", wav,
               "-map", "0:v:0", "-map", "1:a:0", "-vf", ",".join(filters), "-c:v", "libx264",
               "-threads:v", "2", "-crf", "14", "-g", "30", "-bf", "2", "-pix_fmt", "yuv420p",
               "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709",
               *audio, "-avoid_negative_ts", "disabled", path)
        pcm = ff("-i", path, "-map", "0:a:0", "-ac", "2", "-ar", "48000", "-f", "f32le", "pipe:1")
        if len(pcm) < 5 * RATE * 8:
            raise ValueError(f"Short sequential decode of {name}")
        (refs / (name + ".f32")).write_bytes(pcm)
    info = {n: {"sha256": sha(original/n), "probe": probe(original/n)} for n in NAMES}
    write(out / "inputs.json", info)
    expected = (("h264", "pcm_s16le"), ("h264", "aac"), ("mp3",))
    for name, codecs in zip(NAMES, expected):
        if tuple(s["codec_name"] for s in info[name]["probe"]["streams"]) != codecs:
            raise ValueError(f"Unexpected streams in {name}")


def move_inputs(out):
    original = (out / "original").resolve(strict=True)
    target = out / "media"
    target.mkdir()
    target = target.resolve(strict=True)
    if original.parent != out or target.parent != out or original == target:
        raise ValueError("Unexpected relocation directories")
    shutil.copyfile(out / "mixed.json", out / "before.project.json")
    info = read(out / "inputs.json")
    for name in NAMES:
        src, dst = original / name, target / name
        if src.resolve(strict=True).parent != original or dst.exists() or sha(src) != info[name]["sha256"]:
            raise ValueError(f"Unexpected original or destination for {name}")
        src.rename(dst)
        if src.exists() or sha(dst) != info[name]["sha256"]:
            raise ValueError(f"Relocation changed {name}")


def source_at(frame):
    if frame < 45:
        return "pcm.mkv", frame + 11
    if frame < 90:
        return "aac.mp4", frame - 45 + 19
    return "pcm.mkv", frame - 90 + 67


def code_at(frame):
    name, at = source_at(frame)
    return at + (256 if name == "aac.mp4" else 0)


def samples(raw, kind="f"):
    result = array(kind)
    result.frombytes(raw)
    return result


def reference(out):
    refs = {name: samples((out/"references"/(name+".f32")).read_bytes()) for name in NAMES}
    primary, bed = array("f"), array("f")
    for frame in range(120):
        file, at = source_at(frame)
        primary.extend(refs[file][at*SPF*2:(at+1)*SPF*2])
        if 24 <= frame < 105:
            at = frame - 24 + 13
            bed.extend(refs["bed.mp3"][at*SPF*2:(at+1)*SPF*2])
        else:
            bed.extend([0.] * (SPF*2))
    mixed = array("f", (a+b for a,b in zip(primary,bed)))
    return primary, bed, mixed


def local_lag(delivered, reference_channel, origin):
    # Search only for diagnosis. Error limits always apply at the unshifted position.
    def error(lag):
        return sum((delivered[i] - reference_channel[origin + i + lag]) ** 2 for i in range(0, SPF, 4))
    return min(range(-96, 97), key=error)


def inspect_audio(actual, interval, stems, device, issues, label):
    begin, end = interval
    first = begin * SPF
    count = (end-begin) * SPF
    if len(actual) < 2 * count or len(actual) > 2 * (count + (0 if device else 2048)):
        raise ValueError(f"Wrong number of {label} decoded samples: {len(actual)//2}")
    windows, full = [], []
    for ch in range(2):
        primary, bed, mixed = (stem[ch::2] for stem in stems)
        sound = actual[ch::2]
        delta = [sound[i] - mixed[first+i] for i in range(count)]
        peak = max(map(abs, delta))
        rms = math.sqrt(sum(x*x for x in delta)/sum(x*x for x in mixed[first:first+count]))
        full.append({"channel": ch, "maxError": peak, "relativeRms": rms})
        if not math.isfinite(peak+rms) or (device and peak >= .001) or rms >= .12:
            issues.append(f"{label} channel {ch} full-span error (peak {peak:.6f}, relative RMS {rms:.4f})")
        for frame in sorted({begin, end-1, *(f for cut in CUTS for f in (cut-1, cut))}):
            origin = frame*SPF
            start = origin-first
            chunk = sound[start:start+SPF]
            err = delta[start:start+SPF]
            relative = math.sqrt(sum(x*x for x in err)/sum(x*x for x in mixed[origin:origin+SPF]))
            lag = local_lag(chunk, mixed, origin)
            # Subtract the other independently decoded stem before checking each active source.
            primary_lag = local_lag([v-bed[origin+i] for i,v in enumerate(chunk)], primary, origin)
            bed_lag = None
            if 24 <= frame < 105:
                bed_lag = local_lag([v-primary[origin+i] for i,v in enumerate(chunk)], bed, origin)
            windows.append({"frame":frame,"channel":ch,"mixLag":lag,"primaryLag":primary_lag,"mp3Lag":bed_lag,
                            "relativeRms":relative,"maxError":max(map(abs,err))})
            if lag or primary_lag or bed_lag or relative >= .12:
                issues.append(f"{label} frame {frame} ch{ch}: lags {(lag,primary_lag,bed_lag)}, relative RMS {relative:.4f}")
    return {"interval":interval,"decodedSamples":len(actual)//2,"comparedSamplesPerChannel":count,
            "channels":full,"windows":windows}


def color_patches(path, frame):
    # Decode at native resolution before sampling the centers of the moving pattern's flat bars.
    pixels = ff("-i",path,"-map","0:v:0","-an","-vf",
                rf"select=eq(n\,{frame}),format=rgb24,scale=160:90:flags=neighbor",
                "-frames:v","1","-pix_fmt","rgb24","-f","rawvideo","pipe:1")
    if len(pixels) != 160*90*3:
        raise ValueError(f"Missing RGB frame {frame} of {path}")
    centers = [(x,y) for y in (66,75) for x in (8,40,68,94,118,148)]
    def rgb(x,y):
        at = (y*160+x)*3
        return list(pixels[at:at+3])
    points, flat = [], []
    for x,y in centers:
        center = rgb(x,y)
        points.append(center)
        # Keep the source mask independent of the monitor and the export.
        if all(max(abs(a-b) for a,b in zip(center,rgb(x+dx,y+dy))) <= 3
               for dy in range(-2,3) for dx in range(-2,3)):
            flat.append(len(points)-1)
    return points, flat


def color_evidence(out):
    result, summary = {}, {}
    errors = {"monitor":[], "export":[]}
    for at in (44,45,89,90):
        name, source_frame = source_at(at)
        source, flat = color_patches(out/"media"/name,source_frame)
        if len(flat) < 3:
            raise ValueError(f"Too few uniform source color patches at {at}")
        monitor,_ = color_patches(out/f"after-{at}.png",0)
        exported,_ = color_patches(out/"after.mp4",at-EXPORT[0])
        result[str(at)] = {"source":source, "monitor":monitor, "export":exported, "flatSourceIndices":flat}
        for key, observed in (("monitor",monitor),("export",exported)):
            errors[key].extend(a-b for i in flat for a,b in zip(source[i],observed[i]))
    for key, values in errors.items():
        summary[key] = {"sourceFlatPatches":len(values)//3, "maxRgbError":max(map(abs,values)),
                        "rgbRmse":math.sqrt(sum(v*v for v in values)/len(values))}
    write(out/"color-patches.json",{"frames":result,"summary":summary})
    return summary


def export_picture_codes(path):
    pixels = ff("-i",path,"-map","0:v:0","-an","-vf","scale=320:180:flags=area,crop=320:24:0:0,format=rgb24",
                "-fps_mode","passthrough","-pix_fmt","rgb24","-f","rawvideo","pipe:1")
    size = 24*320*3
    if len(pixels) % size:
        raise ValueError("Incomplete decoded image")
    codes = []
    for base in range(0,len(pixels),size):
        code = 0
        for bit in range(9):
            at = base + (12*320 + 16 + 34*bit)*3
            level = sum(pixels[at:at+3])/3
            if 64 <= level <= 192:
                raise ValueError(f"Ambiguous frame code at export frame {len(codes)}, bit {bit}")
            code |= int(level > 192) << bit
        codes.append(code)
    return codes


def compare(out):
    issues = []
    def check(ok, message):
        if not ok:
            issues.append(message)
    old, new = read(out/"before.project.json"), read(out/"mixed.json")
    inputs = read(out/"inputs.json")
    asset_names = {}
    for orig, moved in zip(old["assets"],new["assets"]):
        name = Path(orig["path"]).name
        check(orig["path"] == "original/"+name and moved["path"] == "media/"+name, "Wrong saved path for "+name)
        check(not (out/orig["path"]).exists() and sha(out/moved["path"]) == inputs[name]["sha256"], "Moved bytes differ: "+name)
        asset_names[moved["id"]] = name
        orig["path"] = moved["path"]
    check(old == new and len(asset_names) == 3, "Relocation changed more than the three paths")
    actual_layout = sorted((c["track"],asset_names[c["asset"]],c["start"],c["duration"],c["sourceIn"]//3000)
                           for c in new["clips"])
    expected_layout = sorted((track,name,start,length,at) for start,length,name,at in
                             [(0,45,NAMES[0],11),(45,45,NAMES[1],19),(90,30,NAMES[0],67)] for track in [0,1])
    expected_layout.append((2,NAMES[2],24,81,13))
    check(actual_layout == expected_layout and new["version"]==6, "Unexpected clip layout")
    stages = {p:read(out/(p+".json")) for p in ("before","relocate","after")}
    plan = read(out/"job.json")
    snap = read(Path(plan["snapshot"])/"snapshot.json")
    results = {"job":plan["job"],"session":plan["session"],"protocol":plan["protocol"],"snapshot":plan["snapshot"],
               "mediaSha256":{n:inputs[n]["sha256"] for n in NAMES},"cuts":CUTS,"audio":{},"exports":{}}
    keys = set(stages["before"]["paused"])
    required = {0,14,15,23,24,25,43,44,45,46,88,89,90,91,104,105,106,111,112,119}
    check({int(k) for k in keys} == required, "Missing paused frame checks")
    for phase,record in stages.items():
        for module,relative in [("ffmpeg","runtime/avformat-63.dll"),("reader","observed/mltavformat.dll"),
                                ("sdl","observed/mltsdl2.dll")]:
            path = Path(record[module]).resolve()
            check(path == (Path(plan["snapshot"])/relative).resolve() and sha(path)==snap["files"][relative].lower(),
                  phase+": unexpected "+module)
        check(record["paused"] == stages["before"]["paused"], phase+": same-frame RGB or source code changed")
        for key,row in record["paused"].items():
            check(row["sourceCode"]==code_at(int(key)),f"{phase}: wrong paused picture at {key}")
        if phase != "relocate":
            folder = "original" if phase=="before" else "media"
            reads = {Path(k).resolve():v for k,v in record["headerReads"].items()}
            check(set(reads)=={(out/folder/NAMES[0]).resolve()} and sum(reads.values())>0 and not record["fallbacks"],
                  phase+": preview index did not read the expected PCM MKV")
            live = record["playback"]
            check(live["contiguous"] and live["firstSample"]==PLAY[0]*SPF and
                  live["samples"]==(PLAY[1]-PLAY[0])*SPF,phase+": SDL stream discontinuity")
            seen = {int(k):v for k,v in live["pictures"].items()}
            boundary_keys = {str(f) for cut in CUTS for f in (cut-1, cut)}
            check(live["boundaryRgb"] == {k:stages["before"]["paused"][k]["rgb"] for k in boundary_keys},
                  phase+": live cut picture differs from the original paused RGB")
            check(all(seen.get(int(k))==code_at(int(k)) for k in boundary_keys),
                  phase+": actual playback missed or mispainted a cut boundary")
            check(all(v==code_at(k) for k,v in seen.items()),phase+": incorrect source picture during playback")
    results["sameRgbFrames"]=len(keys)
    results["paintedDuringPlayback"]={p:len(stages[p]["playback"]["pictures"]) for p in ("before","after")}
    results["colorAgainstSource"] = color_evidence(out)
    check(results["colorAgainstSource"]["export"]["rgbRmse"] < 8, "Export differs from the source color patches")
    check(results["colorAgainstSource"]["monitor"]["maxRgbError"] <= 3, "Program monitor changes uniform source colors")
    stems = reference(out)
    for phase in ("before","after"):
        sound = samples((out/(phase+"-device.s16")).read_bytes(),"h")
        results["audio"][phase+"Playback"] = inspect_audio(array("f",(v/32768 for v in sound)),PLAY,stems,True,issues,phase+" playback")
        path = out/(phase+".mp4")
        meta = probe(path)
        video, audio = (next(s for s in meta["streams"] if s["codec_type"]==kind) for kind in ("video","audio"))
        frames = EXPORT[1]-EXPORT[0]
        check(video["codec_name"]=="h264" and audio["codec_name"]=="aac" and int(audio["sample_rate"])==RATE
              and audio["channels"]==2 and int(video["nb_frames"])==frames and int(video["start_pts"])==0
              and int(video["duration_ts"])*Fraction(video["time_base"])==Fraction(frames,FPS),phase+": MP4 range timing/streams")
        coded = export_picture_codes(path)
        check(coded==[code_at(f) for f in range(*EXPORT)],phase+": exported source-frame sequence differs")
        raw = ff("-i",path,"-map","0:a:0","-ac","2","-ar","48000","-f","f32le","pipe:1")
        decoded = samples(raw)
        results["audio"][phase+"Export"] = inspect_audio(decoded,EXPORT,stems,False,issues,phase+" export")
        presented = int(audio["duration_ts"])*Fraction(audio["time_base"])*RATE
        required_samples = frames*SPF
        check(int(audio["start_pts"])==0 and 0 <= presented-required_samples <= 1024 and
              0 <= len(decoded)//2-required_samples <= 1024, phase+": unexpected AAC presentation boundaries")
        tail = decoded[2*required_samples:]
        following = stems[2][2*EXPORT[1]*SPF:2*EXPORT[1]*SPF+len(tail)]
        tail_ratio = math.sqrt(sum(v*v for v in tail)/sum(v*v for v in following)) if tail else 0.
        check(tail_ratio < .12, phase+": AAC tail contains energy comparable to the following program")
        results["audio"][phase+"Export"].update({"presentedSamples":float(presented),"tailSamples":len(tail)//2,
                                                 "tailRmsRelativeToFollowingProgram":tail_ratio})
        rgb = ff("-i",path,"-map","0:v:0","-an","-pix_fmt","rgb24","-c:v","rawvideo","-f","hash","-hash","sha256","pipe:1")
        strict = read(out/(phase+"-export.json"))
        check(strict.get("pictureReference")=="encoder-input-yuv422" and strict.get("pictureTolerancePassed") and strict.get("audioComparisonPassed"),phase+": strict product export comparison")
        results["exports"][phase]={"frames":len(coded),"decodedRgbSha256":rgb.decode().strip(),
                                   "decodedPcmSha256":hashlib.sha256(raw).hexdigest(),"audioStart":audio["start_time"],
                                   "worstRgbRmse":strict["worstRgbRmse"],"firstSourceCode":coded[0],"lastSourceCode":coded[-1]}
    check((out/"before-device.s16").read_bytes()==(out/"after-device.s16").read_bytes(),"SDL bytes changed after relocation")
    check(results["exports"]["before"]==results["exports"]["after"],"Decoded export changed after relocation")
    results["issues"]=issues
    results["status"]="failed" if issues else "passed"
    write(out/"acceptance.json",results)
    if issues:
        raise RuntimeError("; ".join(issues[:12]))


if __name__ == "__main__":
    if sys.byteorder != "little" or not os.environ.get("FRAMERAI_TEST_JOB_ID") or os.environ.get("SDL_AUDIODRIVER")!="dummy":
        raise SystemExit("Use the isolated mixed-timeline suite")
    destination = Path(sys.argv[2]).resolve(strict=True)
    if destination.name != os.environ["FRAMERAI_TEST_JOB_ID"]:
        raise SystemExit("Job ID and output directory differ")
    {"prepare":prepare,"move":move_inputs,"compare":compare}[sys.argv[1]](destination)
