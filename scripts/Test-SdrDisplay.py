"""Isolated display baseline. Keep signal values, rasterized Qt pixels and ICC conversions separate."""
import json
import math
import os
import statistics
import sys
from fractions import Fraction
from pathlib import Path

from check import ff, probe, read, run, sha, write

FRAME, FIRST, END = 17, 14, 20
GRAY = (0, 3, 6, 9, 12, 16, 20, 24, 32, 48, 64, 80, 96, 112, 128, 144,
        160, 176, 192, 208, 224, 235, 244, 248, 251, 255)
COLORS = ((115, 82, 68), (194, 150, 130), (224, 184, 154), (192, 48, 48), (48, 192, 48), (48, 48, 192))
POINTS = [((20+40*(i % 8))/320, (54+36*(i//8))/180) for i in range(32)]
CASES = ('tv-small', 'pc-small', 'tv-native', 'pc-native')


def require(condition, message):
    if not condition:
        raise ValueError(message)


def codes(rgb, full):
    r, g, b = rgb
    y = .2126*r + .7152*g + .0722*b
    scale = 1 if full else 224/255
    return (round(y if full else 16+y*219/255), round(128+scale*(b-y)/1.8556),
            round(128+scale*(r-y)/1.5748))


def rgb709(yuv, full):
    y, cb, cr = yuv
    y = y if full else (y-16)*255/219
    scale = 1 if full else 255/224
    r, b = y+1.5748*(cr-128)*scale, y+1.8556*(cb-128)*scale
    g = (y-.2126*r-.0722*b)/.7152
    return tuple(max(0, min(255, round(v))) for v in (r, g, b))


def srgb(v):
    # Interpretation of the capture's BT.709 ICC TRC in an sRGB destination.
    # Not a measurement of a physical display, nor a video mastering EOTF.
    x = v/255
    linear = x/4.5 if x < .081 else ((x+.099)/1.099)**(1/.45)
    return round(255*(linear*12.92 if linear <= .0031308 else 1.055*linear**(1/2.4)-.055))


def pixels(full):
    return [codes((v,)*3, full) for v in GRAY] + [codes(c, full) for c in COLORS]


def make_chart(folder):
    full = folder.name.startswith("pc-")
    factor = 6 if folder.name.endswith("native") else 1
    fmt = "yuvj420p" if full else "yuv420p"
    size = f"{320*factor}x{180*factor}"
    colors = pixels(full)
    black, white = colors[0][0], colors[len(GRAY)-1][0]
    raw = folder/"chart.yuv"
    # First fifth contains a nine-bit time code. Every tile below it is uniform
    # in native Y'CbCr, with edges on even luma samples for 4:2:0.
    body = bytearray()
    for plane in range(3):
        unit = factor*(2 if plane == 0 else 1)
        if plane:
            body.extend(bytes([128])*(160*18*unit*unit))
        for row in range(4):
            stripe = b"".join(bytes([c[plane]])*(20*unit) for c in colors[8*row:8*row+8])
            body.extend(stripe*(18*unit))
    with raw.open("wb") as stream:
        for n in range(24):
            marks = b"".join(bytes([white if (256+n) & 1 << bit else black])*(34*factor)
                             for bit in range(9))
            stream.write((marks+bytes([black])*(14*factor))*(36*factor))
            stream.write(body)
    ff("-f", "rawvideo", "-pix_fmt", fmt, "-video_size", size, "-framerate", "30", "-i", raw,
       "-vf", "setparams=colorspace=bt709:color_primaries=bt709:color_trc=bt709:range="+("full" if full else "limited"),
       "-an", "-c:v", "libx264", "-preset", "ultrafast", "-qp", "0", "-pix_fmt", fmt,
       "-colorspace", "bt709", "-color_trc", "bt709", "-color_primaries", "bt709",
       "-color_range", "pc" if full else "tv", folder/"input.mp4")
    raw.unlink()


def video(path):
    return next(v for v in probe(path)["streams"] if v["codec_type"] == "video")


def planar(path, v, frame, start=None):
    # Use the decoder's native format, especially for yuvj420p.
    fmt = v["pix_fmt"]
    require(fmt in ("yuv420p", "yuvj420p"), f"Unexpected pixel format {fmt}")
    w, h = v["width"], v["height"]
    seek = ("-ss",start) if start else ()
    data = ff("-xerror", "-noautorotate", *seek, "-i", path, "-map", "0:v:0", "-an",
              "-vf", rf"select=eq(n\,{frame})", "-frames:v", "1", "-pix_fmt", fmt, "-f", "rawvideo", "pipe:1")
    area = w*h
    require(len(data) == area*3//2, f"Missing decoded picture in {path}")

    def sample(u, v):
        x, y = int(u*w), int(v*h)
        uv = (y//2)*(w//2)+x//2
        return (data[y*w+x], data[area+uv], data[5*area//4+uv])
    return data, sample


def tags(v):
    return {k:v.get(k) for k in ("width", "height", "avg_frame_rate", "pix_fmt", "color_range",
                                 "color_space", "color_transfer", "color_primaries")}


def pick_excerpt(original, folder):
    # Compare nearby luma in three bounded excerpts, before looking at any
    # application output. Avoid making a near-black intro the only real test.
    info = probe(original)
    length = float(info["format"]["duration"])
    v = video(original)
    rate = Fraction(v["avg_frame_rate"])
    require(rate in (30,60) and length >= 2, "Expected a 30/60 fps recording of at least two seconds")
    frame = int(FRAME*rate/30)
    candidates = {}
    for fraction in (.16,.43,.72):
        pos = max(0, int(length*fraction)-2)
        packets = json.loads(run([Path(os.environ["LOCALCUT_FFMPEG_BIN"])/"ffprobe.exe",
            "-v","error","-select_streams","v:0","-read_intervals",f"{pos}%+#6",
            "-show_entries","packet=pts_time,flags","-of","json",original]))["packets"]
        first = next((p["pts_time"] for p in packets if "K" in p["flags"]),None)
        if first is None or first in candidates or float(first)<0:
            continue
        # Decode only the selected GOP. The mean absolute change on a small
        # grid distinguishes motion from an unchanging title or fade.
        sample = ff("-ss", first, "-i",original,"-map","0:v:0","-an",
                    "-vf",rf"select=between(n\,{frame-1}\,{frame+1}),scale=160:90:flags=area,format=gray",
                    "-fps_mode","passthrough","-frames:v","3","-f","rawvideo","pipe:1")
        size = 160*90
        if len(sample)==size*3:
            target = sample[size:2*size]
            candidates[first] = min(sum(abs(a-b) for a,b in zip(target,adjacent))/size
                                    for adjacent in (sample[:size],sample[2*size:]))
    require(candidates and max(candidates.values())>0, "No temporally distinct recording sample")
    chosen = max(candidates,key=candidates.get)
    write(folder/"excerpt.json",dict(start=chosen, candidates=candidates))
    ff("-ss",chosen,"-i",original,"-t","2","-map","0:v:0","-c:v","copy",folder/"input.mp4")
    return chosen


def prepare(root, original=None):
    manifest = {}
    for name in CASES + (("recording",) if original else ()):
        folder = root/name
        folder.mkdir()
        path = folder/"input.mp4"
        if name == "recording":
            start = pick_excerpt(original,folder)
        else:
            make_chart(folder)
        v = video(path)
        rate = Fraction(v["avg_frame_rate"])
        require(rate in (30,60) and Fraction(v["r_frame_rate"]) == rate, "Expected constant 30/60 fps")
        offset = int(FRAME*rate/30)
        data, sample = planar(path,v,offset)
        if name == "recording":
            original_info = video(original)
            require(tags(v) == tags(original_info) and data == planar(original,original_info,offset,start)[0],
                    f"Remux changed the source frame or color information: {tags(original_info)} -> {tags(v)}")
            require(all(v.get(k) in (None,"bt709") for k in ("color_space","color_transfer","color_primaries")),
                    "Expected a supported SDR BT.709 sample")
        else:
            level = name.split("-")[0]
            require(v.get("color_range") == level and all(v.get(k)=="bt709" for k in
                    ("color_space","color_transfer","color_primaries")), f"{name} missing color tags: {tags(v)}")
            require([sample(*p) for p in POINTS] == pixels(level=="pc"), f"{name} chart levels changed")
        manifest[name] = dict(info=tags(v), frame=offset, sha256=sha(path))
    write(root/"display-inputs.json",manifest)


def code(sample, frame):
    levels = [sum(sample((16+i*34)/320,12/180))/3 for i in range(9)]
    return all(x < 64 or x > 192 for x in levels) and sum(
        1 << i for i, x in enumerate(levels) if x > 192) == 256+frame


def png(path):
    header = path.read_bytes()[:24]
    require(header.startswith(b"\x89PNG\r\n\x1a\n"), f"Invalid PNG: {path}")
    w, h = int.from_bytes(header[16:20],"big"), int.from_bytes(header[20:24],"big")
    data = ff("-i",path,"-pix_fmt","rgb24","-f","rawvideo","pipe:1")
    require(len(data)==w*h*3, f"Truncated {path}")

    def sample(u,v):
        at = (int(v*h)*w+int(u*w))*3
        return tuple(data[at:at+3])
    return (w,h), sample


def peak(a,b):
    return max(abs(x-y) for x,y in zip(a,b))


def areas(reference):
    # Only compare near-uniform parts of a real frame. The window and the
    # two resizers do not share an interpolation kernel or a pixel grid.
    points = []
    # A 320 x 180 grid with a 5 x 5 neighborhood covering one grid
    # cell (about two window pixels). Test every channel against the
    # center before looking at any of the rendered outputs.
    for row in range(1,179):
        for col in range(1,319):
            u,v = (col+.5)/320,(row+.5)/180
            base = reference(u,v)
            if all(peak(base,reference(u+dx/1280,v+dy/720)) <= 4
                   for dx in (-2,-1,0,1,2) for dy in (-2,-1,0,1,2)):
                points.append((u,v))
    return points


def metrics(got,ref):
    errors = sorted(peak(a,b) for a,b in zip(got,ref,strict=True))
    return dict(worst=errors[-1], p95=errors[math.ceil(.95*len(errors))-1], mean=statistics.mean(errors))


def compare(root, names):
    manifest = read(root/"display-inputs.json")
    require(list(manifest) == names and tuple(names) in (CASES,CASES+("recording",)), "Incomplete display plan")
    cases, issues = {}, []
    for name in names:
        folder, real = root/name, name=="recording"
        entry = manifest[name]
        proof = read(folder/"sdr-display.json")
        require(proof["status"]=="passed" and proof["frame"]==FRAME and
                sha(folder/"input.mp4")==entry["sha256"], f"Invalid display run {name}")
        info = entry["info"]
        full = info["color_range"]=="pc"
        _, native = planar(folder/"input.mp4",info,entry["frame"])
        ref = lambda u,v: rgb709(native(u,v),full)
        points = areas(ref) if real else POINTS
        require(len(points)>=32, f"Not enough flat locations in recording: {len(points)}")
        expected = [ref(*p) for p in points]
        levels, summary, sizes = {}, {}, {}
        cases[name] = dict(count=len(points), metrics=summary, sizes=sizes, source=entry, values=levels)
        if real:
            # Use high-change positions to reject an adjacent 60 fps frame.
            # Keep this independent of the low-gradient color sampling mask.
            grid = [((x+.5)/160,(y+.5)/90) for y in range(90) for x in range(160)]
            neighbors = {}
            for step in (-1,1):
                _, other = planar(folder/"input.mp4",info,entry["frame"]+step)
                points_by_change = sorted(grid, key=lambda p:abs(native(*p)[0]-other(*p)[0]), reverse=True)
                selected = [p for p in points_by_change[:500] if abs(native(*p)[0]-other(*p)[0])>=8]
                require(len(selected)>=16, "Ambiguous recording, select a different excerpt")
                neighbors[step] = (selected,other)
            cases[name]["timeCheck"] = {}
            cases[name]["excerpt"] = read(folder/"excerpt.json")
        else:
            levels["reference"] = expected
            require(code(ref,FRAME),"Invalid chart timecode")

        def compare_pixels(key, sample, baseline, limit):
            if not real and not code(sample,FRAME):
                issues.append(f"{name}/{key} wrong frame")
            values = [sample(*p) for p in points]
            if real and not key.endswith(("-srgb","-match-screen")):
                for step,(probes,neighbor) in neighbors.items():
                    def luma(rgb):
                        return sum(a*b for a,b in zip(rgb,(.2126,.7152,.0722)))
                    def error(get):
                        return statistics.mean(abs(luma(sample(*p))-luma(rgb709(get(*p),full))) for p in probes)
                    here, adjacent = error(native), error(neighbor)
                    cases[name]["timeCheck"][key+str(step)] = [here,adjacent,len(probes)]
                    if here >= adjacent:
                        issues.append(f"{key} closer to frame {step:+} than target: {here}, {adjacent}")
            stat = metrics(values,baseline)
            summary[key] = stat
            if not real:
                levels[key] = values
            if (stat["p95"] if real and not key.endswith("-srgb") else stat["worst"]) > limit:
                issues.append(f"{name}/{key} {stat}, limit {limit}")
            if not real and key.endswith(("capture","screen")):
                gray = [sum(x) for x in values[:len(GRAY)]]
                if not all(a < b for a,b in zip(gray,gray[1:])):
                    issues.append(f"{name}/{key} merged or reversed grays")
            return values

        for role in ("source","program"):
            for suffix in ("","-screen","-full","-full-screen","-capture","-srgb","-match-screen","-full-match-screen"):
                key = role+suffix
                size, sample = png(folder/f"{role}-{FRAME}{suffix}.png")
                sizes[key] = size
                if not suffix.endswith("-screen"):
                    native_size = (info["width"],info["height"])
                    wanted = ((960,540) if suffix=="" else native_size
                              if role=="source" and suffix in ("-capture","-srgb") else (1920,1080))
                    require(size==wanted, f"{key} wrong size {size}")
                baseline = expected
                if suffix=="-srgb":
                    baseline = [tuple(srgb(c) for c in rgb) for rgb in captured]
                if suffix.endswith("-match-screen"):
                    original = key.removesuffix("-match-screen")+"-screen"
                    require(size == sizes[original], "Display mode changed viewport dimensions")
                    # ICC conversion happens before the final rescale. Use the
                    # full-size ICC render as the independent display reference.
                    compare_pixels(key, sample, managed, 6 if real else 1)
                    continue
                values = compare_pixels(key, sample, baseline, 1 if suffix=="-srgb" else (6 if real else 3))
                if suffix=="-srgb":
                    managed = values
                if suffix=="-capture":
                    captured = values
        movie = folder/"range.mp4"
        v = video(movie)
        require(all(v[k]=="bt709" for k in ("color_space","color_primaries","color_transfer"))
                and v["color_range"]=="tv" and v["pix_fmt"]=="yuv420p" and v["codec_name"]=="h264"
                and (v["width"],v["height"])==(1920,1080) and int(v["nb_frames"])==END-FIRST
                and Fraction(v["avg_frame_rate"])==30 and int(v["start_pts"])==0
                and int(v["duration_ts"])*Fraction(v["time_base"])==Fraction(END-FIRST,30),
                f"{name} wrong delivery format or duration")
        _, yuv = planar(movie,v,FRAME-FIRST)
        compare_pixels("export",lambda u,v:rgb709(yuv(u,v),False),expected,8 if real else 5)
    write(root/"display-check.json",dict(cases=cases,issues=issues,status="failed" if issues else "passed"))
    require(not issues,str(issues[:6]))


if __name__=="__main__":
    task, folder, *args = sys.argv[1:]
    if task=="prepare":
        prepare(Path(folder),*args)
    elif task=="compare":
        compare(Path(folder),args)
    else:
        raise ValueError(task)
