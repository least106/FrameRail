"""Build two tagged BT.601 sources and verify their displayed and exported BT.709 colors in RDP."""
import hashlib
import json
import math
import os
import shutil
import subprocess
import sys
from pathlib import Path

from check import EXPORT, code_at, color_patches, export_picture_codes, ff, probe, read, sha, source_at, write


# SMPTE-C (525 lines) and EBU (625 lines) linear RGB to BT.709 linear RGB.
# Matrices are derived from the three sets of primary xy coordinates with the same D65 white.
INPUTS = {
    "pcm.mkv": (1280, 720, "smpte170m", "smpte170m",
                ((.93954206, .05018136, .01027658),
                 (.01777222, .96579286, .01643491),
                 (-.00162160, -.00436975, 1.00599135))),
    "aac.mp4": (1920, 1080, "bt470bg", "bt709",
                ((1.04404321, -.04404321, 0), (0, 1, 0), (0, .01179338, .98820662))),
}
PALETTE = ("df2931", "2bd440", "303de0", "24c4d4", "db2bbd", "d4c12c",
           "353535", "999999", "e3802a", "782bce", "21a36f", "bf567a")
POINTS = [(x, y) for y in (66, 75) for x in (8, 40, 68, 94, 118, 148)]
SURFACES = ("source", "program", "source-screen", "program-screen", "source-capture", "program-capture", "export")
FRAMES = (44, 45, 89, 90)
PATCH_LIMIT = 3
EXPORT_LIMIT = 4


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def video_info(path):
    return next(s for s in probe(path)["streams"] if s["codec_type"] == "video")


def video_tags(video):
    return {key: video.get(key) for key in ("codec_name", "width", "height", "pix_fmt", "color_range",
                                             "color_space", "color_primaries", "color_transfer")}


def native_framehash(path):
    # Keep the decoder's native planar layout. Forcing limited yuv420p on a decoder
    # that returns full-range yuvj420p could rescale the very samples under test.
    fmt = video_info(path)["pix_fmt"]
    require(fmt in ("yuv420p", "yuvj420p"), f"Unexpected raw layout: {fmt}")
    return ff("-copyts", "-i", path, "-map", "0:v:0", "-map", "0:a:0", "-c:v", "rawvideo",
              "-pix_fmt", "+" + fmt, "-fps_mode:v", "passthrough", "-enc_time_base:v", "demux",
              "-threads:v", "1", "-c:a", "pcm_s16le", "-f", "framehash", "-hash", "SHA256", "pipe:1")


def prepare_retagged_sources(media):
    # Relabel both H.264 SPS and Matroska track. The other stream and coded pictures stay untouched.
    original = media / "pcm.mkv"
    hashes = native_framehash(original)
    rows = [s.split(",") for s in hashes.decode("ascii").splitlines() if s and not s.startswith("#")]
    frames = sum(row[0].strip() == "0" for row in rows)
    samples = sum(int(row[4]) for row in rows if row[0].strip() == "1") // 4
    require(frames == 150 and samples == 5 * 44100, "Retagged fixture is incomplete")
    result = {}
    for name, primary, value, full in (("retag709.mkv", "bt709", 1, False),
                                        ("primaries.mkv", "smpte170m", 6, False),
                                        ("full.mkv", "bt709", 1, True)):
        dst = media.parent / name
        level = "pc" if full else "tv"
        metadata = (f"h264_metadata=colour_primaries={value}:transfer_characteristics=1:"
                    f"matrix_coefficients=1:video_full_range_flag={int(full)}")
        ff("-copyts", "-i", original, "-map", "0:v:0", "-map", "0:a:0", "-c", "copy", "-bsf:v", metadata,
           "-colorspace", "bt709", "-color_primaries", primary, "-color_trc", "bt709", "-color_range", level,
           "-avoid_negative_ts", "disabled", dst)
        tags = video_tags(video_info(dst))
        require(tags["pix_fmt"] in (("yuv420p","yuvj420p") if full else ("yuv420p",)), f"{name} native format")
        require(tags == dict(codec_name="h264", width=1280, height=720, pix_fmt=tags["pix_fmt"], color_range=level,
                             color_space="bt709", color_primaries=primary, color_transfer="bt709"), f"{name} tags: {tags}")
        annex_b = ff("-i", dst, "-map", "0:v:0", "-c:v", "copy", "-frames:v", "1",
                     "-bsf:v", "h264_mp4toannexb", "-f", "h264", "pipe:1")
        ffprobe = Path(os.environ["LOCALCUT_FFMPEG_BIN"]) / "ffprobe.exe"
        sps = subprocess.run([ffprobe, "-v", "error", "-f", "h264", "-show_streams", "-of", "json", "pipe:0"],
                             input=annex_b, capture_output=True, check=True, timeout=30)
        require(video_tags(json.loads(sps.stdout)["streams"][0]) == tags, f"{name}: SPS and Matroska tags disagree")
        require(hashes == native_framehash(dst), f"{name}: decoded YUV, PCM or timestamps changed")
        result[name] = {"video": tags, "sha256": sha(dst), "identicalNativeFrames": frames,
                        "identicalPcmSamplesPerChannel": samples, "timestampedFramehashSha256": hashlib.sha256(hashes).hexdigest()}
    return result


def prepare(out, snapshot):
    archived = snapshot / "fixture" / "media"
    media = out / "fixture" / "media"
    media.mkdir(parents=True)
    inputs = {}
    for variant, (name, (width, height, space, transfer, _)) in enumerate(INPUTS.items()):
        src, dst = archived / name, media / name
        # Keep the original per-frame barcode and stream-copied audio. Draw in YUV420p before upscaling.
        filters = ["drawbox=x=0:y=24:w=320:h=156:color=0x242424:t=fill"]
        for cell in range(12):
            col, row = cell % 6, cell // 6
            left, top = (col * 160 // 6) * 2, 108 + row * 32
            right = ((col + 1) * 160 // 6) * 2
            for late in (0, 1):
                index = (cell + 4 * variant + 5 * late) % len(PALETTE)
                when = "gte" if late else "lt"
                filters.append(f"drawbox=x={left}:y={top}:w={right-left}:h=32:color=0x{PALETTE[index]}"
                               f":t=fill:enable='{when}(n,60)'")
        filters += [f"setparams=range=limited:colorspace={space}:color_primaries={space}:color_trc={transfer}",
                    f"scale={width}:{height}:flags=neighbor", "setsar=1"]
        ff("-i", src, "-map", "0:v:0", "-map", "0:a:0", "-vf", ",".join(filters),
           "-c:v", "libx264", "-threads:v", "2", "-preset", "veryfast", "-crf", "12", "-g", "30",
           "-bf", "2", "-pix_fmt", "yuv420p", "-colorspace", space, "-color_primaries", space,
           "-color_trc", transfer, "-color_range", "tv", "-c:a", "copy", "-avoid_negative_ts", "disabled", dst)
        tags = video_tags(video_info(dst))
        require(tags == dict(codec_name="h264", width=width, height=height, pix_fmt="yuv420p", color_range="tv",
                             color_space=space, color_primaries=space, color_transfer=transfer), f"{name} tags: {tags}")
        ids = export_picture_codes(dst)
        require(ids == [i + 256 * variant for i in range(150)], f"{name} source barcode sequence")
        inputs[name] = {"originalSha256": sha(src), "generatedSha256": sha(dst), "video": tags}
    shutil.copyfile(archived / "bed.mp3", media / "bed.mp3")
    inputs["bed.mp3"] = {"sha256": sha(media / "bed.mp3")}
    inputs.update(prepare_retagged_sources(media))
    write(out / "bt601-inputs.json", inputs)


def raw_source_patches(path, frame):
    data = ff("-i", path, "-map", "0:v:0", "-an", "-vf",
              rf"select=eq(n\,{frame}),scale=160:90:flags=neighbor:in_range=tv:out_range=tv,format=yuv420p",
              "-frames:v", "1", "-f", "rawvideo", "pipe:1")
    plane = 160 * 90
    require(len(data) == plane * 3 // 2, "Missing native YUV source frame")
    points = []
    for x, y in POINTS:
        def yuv(i, j):
            uv = j // 2 * 80 + i // 2
            return [data[j * 160 + i], data[plane + uv], data[plane * 5 // 4 + uv]]
        center = yuv(x, y)
        require(all(yuv(x + dx, y + dy) == center for dy in range(-2, 3) for dx in range(-2, 3)),
                f"Nonuniform fixture cell in {path.name} at {frame} ({x},{y})")
        points.append(center)
    return points


def project_rgb(yuv, primaries, space601=True, full=False):
    # Tagged 8-bit Y'CbCr -> source R'G'B' -> linear light -> BT.709 -> full-range R'G'B'.
    # SMPTE 170M and the BT.709 digital transfer use the same piecewise curve here.
    y = yuv[0] / 255 if full else (yuv[0] - 16) / 219
    chroma_scale = 255 if full else 224
    cb, cr = (yuv[1] - 128) / chroma_scale, (yuv[2] - 128) / chroma_scale
    kr, kb = (.299, .114) if space601 else (.2126, .0722)
    r, b = y + 2 * (1 - kr) * cr, y + 2 * (1 - kb) * cb
    rgb = (r, (y - kr * r - kb * b) / (1 - kr - kb), b)
    linear = [v / 4.5 if v < .081 else ((v + .099) / 1.099) ** (1 / .45) for v in rgb]
    if primaries:
        linear = [sum(a * b for a, b in zip(row, linear)) for row in primaries]
    encoded = [4.5 * v if v < .018 else 1.099 * v ** .45 - .099 for v in linear]
    return [max(0, min(255, round(v * 255))) for v in encoded]


def ffmpeg_reference(path, frame):
    # Independent managed FFmpeg conversion at 12 bits, followed by explicit 709 limited YUV to full RGB.
    vf = (rf"select=eq(n\,{frame}),colorspace=all=bt709:range=tv:format=yuv444p12:dither=none,"
          "scale=in_color_matrix=bt709:in_range=tv:out_range=pc,format=rgb24,scale=160:90:flags=neighbor")
    data = ff("-i", path, "-map", "0:v:0", "-an", "-vf", vf, "-threads:v", "1",
              "-frames:v", "1", "-pix_fmt", "rgb24", "-f", "rawvideo", "pipe:1")
    require(len(data) == 160 * 90 * 3, "Missing FFmpeg reference frame")
    return [list(data[(y*160+x)*3:(y*160+x)*3+3]) for x, y in POINTS]


def differences(observed, reference):
    return [v - r for a, b in zip(observed, reference) for v, r in zip(a, b)]


def stats(values):
    return {"maxChannelError": max(map(abs, values)), "rmse": math.sqrt(sum(v*v for v in values) / len(values))}


def compare_relocations(out, inputs):
    fixture = out / "fixture"
    cpp = read(fixture / "stale-color.json")
    at = 55
    # The shared native sample values were checked across every input frame before import.
    yuv = raw_source_patches(fixture / "retag709.mkv", at)
    cases = (("primaries-to-smpte", "retag709.mkv", "primaries.mkv"),
             ("primaries-to-709", "primaries.mkv", "retag709.mkv"),
             ("range-to-full", "retag709.mkv", "full.mkv"),
             ("range-to-limited", "full.mkv", "retag709.mkv"))
    expected = {}
    for name in ("retag709.mkv", "primaries.mkv", "full.mkv"):
        tags = inputs[name]["video"]
        matrix = INPUTS["pcm.mkv"][4] if tags["color_primaries"] == "smpte170m" else None
        expected[name] = [project_rgb(p, matrix, space601=False, full=tags["color_range"] == "pc") for p in yuv]
    cases_report, issues = {}, []
    for direction, old, new in cases:
        d = fixture / direction
        observation = cpp[direction]
        require(observation["openMonitorDetected"] and observation["sourceFrame"] == at and
                set(observation["rejections"]) == {"source","program","export","nativeCapture"}, direction + " stale guards")
        meta = inputs[new]["video"]
        project = read(d / "project.json")
        require(len(project["assets"]) == 1, direction + " wrong project after save")
        asset = project["assets"][0]
        stream = next(s for s in asset["streams"] if s["video"])
        require(sha(d / asset["path"]) == inputs[new]["sha256"], direction + " file after same-path relocation")
        for key, tag in (("primaries","color_primaries"), ("transfer","color_transfer"),
                         ("colorSpace","color_space"), ("colorRange","color_range")):
            require(stream[key] == meta[tag], direction + " persisted " + key)
        exported = d / "range.mp4"
        require(export_picture_codes(exported) == [54,55,56], direction + " exported different source frames")
        tags = video_tags(video_info(exported))
        require(tags == dict(codec_name="h264",width=1920,height=1080,pix_fmt="yuv420p",color_range="tv",
                             color_space="bt709",color_primaries="bt709",color_transfer="bt709"), direction + " export tags")

        reference = expected[new]
        cross = stats(differences(ffmpeg_reference(fixture / new, at), reference))
        stale = stats(differences(expected[old], reference))
        if cross["maxChannelError"] > 2 or stale["maxChannelError"] < 8:
            issues.append(f"{direction} reference/negative control failed, {cross}, {stale}")
        observed, errors = {}, {}
        for surface in SURFACES:
            if surface == "export":
                path, frame = exported, at - 54
            else:
                mode, sep, kind = surface.partition("-")
                path, frame = d / f"{mode}-{at}{sep}{kind}.png", 0
            observed[surface], _ = color_patches(path, frame)
            errors[surface] = stats(differences(observed[surface], reference))
            if errors[surface]["maxChannelError"] > (EXPORT_LIMIT if surface == "export" else PATCH_LIMIT):
                issues.append(f"{direction} {surface}: {errors[surface]}")
        cases_report[direction] = {"replacement": new, "exportedFrameCodes":[54,55,56], "exportTags":tags,
                                   "sourceYuv":yuv, "reference":reference, "ffmpeg12bit":cross,
                                   "staleInterpretation":stale, "colors":observed, "errors":errors}
    write(out / "tag-replacement-accuracy.json", {"passed":not issues, "issues":issues, "cases":cases_report,
          "sourcePatches":len(POINTS)*len(cases), "monitorAndCaptureLimit":PATCH_LIMIT, "exportLimit":EXPORT_LIMIT})
    require(not issues, "; ".join(issues))


def compare(out, snapshot):
    case = out / "production"
    fixture = out / "fixture"
    inputs = read(out / "bt601-inputs.json")
    run = read(case / "color.json")
    require(run["status"] == "passed", "Editor did not finish color capture/export")
    for field, relative in (("reader", "production/mltavformat.dll"), ("sdl", "production/mltsdl2.dll"),
                            ("ffmpeg", "runtime/avformat-63.dll")):
        require(Path(run[field]).resolve() == (snapshot / relative).resolve(), f"Unexpected loaded {field}")
    project = read(fixture / "mixed.json")
    for asset in project["assets"]:
        name = Path(asset["path"]).name
        if name in INPUTS:
            width, height, space, transfer, _ = INPUTS[name]
            stream = next(s for s in asset["streams"] if s["video"])
            expected = (width, height, space, space, transfer)
            require(tuple(stream[k] for k in ("width", "height", "colorSpace", "primaries", "transfer")) == expected,
                    f"Imported project metadata mismatch in {name}")
            require(sha(fixture / asset["path"]) == inputs[name]["generatedSha256"], f"Changed source {name}")
    require(project["color"] == "SDR-BT709-8" and len(project["assets"]) == 3, "Unexpected project inputs/profile")
    exported = case / "range.mp4"
    tags = video_tags(video_info(exported))
    require(tags == dict(codec_name="h264", width=1920, height=1080, pix_fmt="yuv420p", color_range="tv",
                         color_space="bt709", color_primaries="bt709", color_transfer="bt709"), f"Export tags: {tags}")
    codes = export_picture_codes(exported)
    require(codes == [code_at(at) for at in range(*EXPORT)], "Wrong export source frame sequence")

    errors = {s: [] for s in SURFACES}
    observations, issues = {}, []
    for at in FRAMES:
        name, frame = source_at(at)
        src = fixture / "media" / name
        yuv = raw_source_patches(src, frame)
        matrix = INPUTS[name][4]
        expected = [project_rgb(p, matrix) for p in yuv]
        reference = ffmpeg_reference(src, frame)
        controls = {"ffmpeg12bit": reference, "wrong709Matrix": [project_rgb(p, matrix, False) for p in yuv],
                    "skippedPrimaries": [project_rgb(p, None) for p in yuv]}
        control_errors = {k: stats(differences(values, expected)) for k, values in controls.items()}
        for control, low, high in (("ffmpeg12bit", 0, 2), ("wrong709Matrix", 15, 255), ("skippedPrimaries", 5, 255)):
            value = control_errors[control]["maxChannelError"]
            if not low <= value <= high:
                issues.append(f"{name} at {frame}: {control} error {value} outside [{low},{high}]")
        surfaces = {}
        for surf in SURFACES:
            if surf == "export":
                colors, _ = color_patches(exported, at - EXPORT[0])
            else:
                mode, _, kind = surf.partition("-")
                suffix = "-" + kind if kind else ""
                colors, _ = color_patches(case / f"{mode}-{at}{suffix}.png", 0)
            delta = differences(colors, expected)
            errors[surf].extend(delta)
            peak = max(map(abs, delta))
            if peak > (EXPORT_LIMIT if surf == "export" else PATCH_LIMIT):
                issues.append(f"{surf} at {at}: max channel error {peak}")
            surfaces[surf] = colors
        observations[str(at)] = {"source": name, "sourceFrame": frame, "yuv": yuv, "reference": expected,
                                 "controls": controls, "controlErrors": control_errors, "surfaces": surfaces}

    report = {"passed": not issues, "issues": issues, "frames": observations, "uniformPatches": len(FRAMES)*len(POINTS),
              "inputs": inputs, "exportTags": tags, "exportFrames": len(codes), "errors": {s: stats(v) for s, v in errors.items()},
              "limits": {"monitorAndCapture": PATCH_LIMIT, "export": EXPORT_LIMIT, "analyticalVsFfmpeg12bit": 2}}
    write(out / "bt601-accuracy.json", report)
    require(not issues, "; ".join(issues))
    compare_relocations(out, inputs)


if __name__ == "__main__":
    out = Path(sys.argv[2]).resolve(strict=True)
    job = read(out / "job.json")
    require(out.name == os.environ.get("FRAMERAI_TEST_JOB_ID") and job["job"] == out.name and job["protocol"] == 2
            and os.environ.get("SDL_AUDIODRIVER") == "dummy", "Run inside the BT.601 RDP job")
    {"prepare": prepare, "compare": compare}[sys.argv[1]](out, Path(job["snapshot"]).resolve(strict=True))
