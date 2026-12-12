"""Verify every retried picture and audio window against independent old/new sources."""
import math
import os
import subprocess
import tempfile
from contextlib import contextmanager
import sys
from array import array
from pathlib import Path

from check import ff, probe, read, sha, write

DURATION = 120
RATE = 48000
SPF = 1600
SOURCE_FRAMES = DURATION*30
FIRST, END = 15, 8*SOURCE_FRAMES-15


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def prepare(out):
    paths = [out / "old.mkv", out / "new.mkv"]
    for version, path in enumerate(paths):
        # The first row carries the low frame byte and the source version. The
        # second row disambiguates all 3600 frames even across counter wraps.
        filters = ["drawbox=x=0:y=0:w=320:h=46:color=black:t=fill"]
        for bit in range(12):
            shift = bit if bit < 8 else bit - 8
            y = 4 if bit < 8 else 27
            filters.append(f"drawbox=x={6 + 34*shift}:y={y}:w=20:h=16:color=white:"
                           f"t=fill:enable='bitand(n,{1 << bit})'")
        if version:
            filters.append("drawbox=x=278:y=4:w=20:h=16:color=white:t=fill")
        a, b = ((223, 473) if version else (607, 809))
        # Each version and each channel has a different two-tone signature.
        wave = "|".join(f"0.16*sin(2*PI*{f}*t)+0.07*sin(2*PI*{f+373}*t)" for f in (a,b))
        background = "0x2b9980" if version else "0xba5534"
        primary = "bt709" if version else "smpte170m"
        filters.append(f"setparams=range=limited:colorspace=bt709:color_trc=bt709:color_primaries={primary}")
        h264_tags = (f"h264_metadata=video_full_range_flag=0:colour_primaries={1 if version else 6}"
                     ":transfer_characteristics=1:matrix_coefficients=1")
        ff("-f","lavfi","-i",f"color=c={background}:s=320x180:r=30:d={DURATION}",
           "-f","lavfi","-i",f"aevalsrc={wave}:s={RATE}:d={DURATION}",
           "-vf",",".join(filters),"-c:v","libx264","-threads:v","2","-crf","14","-g","30",
           "-colorspace","bt709","-color_primaries",primary,"-color_trc","bt709",
           "-color_range","tv","-bsf:v",h264_tags,"-pix_fmt","yuv420p","-c:a","pcm_s16le",
           "-avoid_negative_ts","disabled",path)
    # Matroska allows a global Void element after the Segment. Both files then
    # support a write-in-place that preserves byte length and NTFS write time.
    padded_size = max(p.stat().st_size for p in paths) + 32
    versions = {}
    for version, path in enumerate(paths):
        payload = padded_size - path.stat().st_size - 5
        require(0 <= payload < (1 << 28) - 1, "Invalid EBML Void size")
        with path.open("ab") as f:
            f.write(b"\xec" + (0x10000000 + payload).to_bytes(4,"big") + bytes(payload))
        info = probe(path)
        require(path.stat().st_size == padded_size and float(info["format"]["duration"]) == DURATION
                and [s["codec_name"] for s in info["streams"]] == ["h264","pcm_s16le"], "Invalid fixture")
        color = {k:info["streams"][0].get(k) for k in ("color_range","color_space","color_transfer","color_primaries")}
        require(color==dict(color_range="tv",color_space="bt709",color_transfer="bt709",
                            color_primaries="bt709" if version else "smpte170m"),f"{path.name} fixture tags: {color}")
        versions[path.name] = {"bytes":path.stat().st_size,"sha256":sha(path),"tags":color}
    write(out/"fixture-inputs.json",versions)


@contextmanager
def decode_stream(path, arguments):
    command = [Path(os.environ["LOCALCUT_FFMPEG_BIN"])/"ffmpeg.exe","-v","error","-nostdin",
               "-i",path,*arguments,"pipe:1"]
    with tempfile.TemporaryFile() as errors, subprocess.Popen(command,stdin=subprocess.DEVNULL,
                                                               stdout=subprocess.PIPE,stderr=errors) as process:
        try:
            yield process.stdout
        finally:
            process.stdout.close()
            if sys.exc_info()[0] is not None:
                process.kill()
        if process.wait(timeout=30)!=0:
            errors.seek(0)
            raise RuntimeError(f"FFmpeg decode failed: {errors.read(4096).decode('utf-8','replace')}")


def check_video(path, version, first, end):
    size = 160*22
    seen = 0
    filters = "scale=320:180:flags=area,crop=320:44:0:0,scale=160:22:flags=neighbor,format=gray"
    with decode_stream(path,["-map","0:v:0","-an","-vf",filters,"-fps_mode","passthrough",
                             "-pix_fmt","gray","-f","rawvideo"]) as pipe:
        while pixels := pipe.read(size*64):
            require(len(pixels)%size==0, "Partial decoded frame")
            for base in range(0,len(pixels),size):
                def bit(x,y):
                    level = pixels[base + y*160 + x]
                    require(level<64 or level>192,f"{path.name} ambiguous barcode on frame {seen}")
                    return int(level>192)
                number = sum(bit(8+17*k,6)<<k for k in range(8))
                number += sum(bit(8+17*k,17)<<(k+8) for k in range(4))
                expected = (seen+first) % SOURCE_FRAMES
                require(number==expected and bit(144,6)==version,
                        f"{path.name} output frame {seen} is not source version {version}, frame {expected}")
                seen += 1
    require(seen==end-first,f"Wrong frame count in {path.name}: {seen}")
    return {"framesChecked":seen,"firstProjectFrame":first,"lastProjectFrame":end-1,"version":version}


def reference_audio(path):
    data = array("h")
    data.frombytes(ff("-i",path,"-map","0:a:0","-ac","2","-ar",str(RATE),"-f","s16le","pipe:1"))
    require(len(data)==2*SOURCE_FRAMES*SPF, f"Incomplete reference audio: {path.name}")
    return [data[channel::2] for channel in (0,1)]


def check_audio(path, old_path, new_path):
    # Hold one source period, not the full 16-minute export. Compare both channels
    # at the original sample positions in each frame, including all seven joins.
    new, old = reference_audio(new_path), reference_audio(old_path)
    records = [{"channel":ch,"checkedWindows":0,"maxRelativeRms":0.,"minOldRelativeRms":math.inf,
                "bestOffsets":{}} for ch in (0,1)]
    energy = {}
    points = {FIRST+1,(FIRST+END)//2,END-2}
    for cut in range(SOURCE_FRAMES,END,SOURCE_FRAMES):
        points.update((cut-1,cut))
    with decode_stream(path,["-map","0:a:0","-ac","2","-ar",str(RATE),"-f","s16le"]) as pipe:
        for at in range(FIRST,END):
            data = array("h")
            data.frombytes(pipe.read(SPF*4))
            require(len(data)==SPF*2, f"Incomplete audio at project frame {at}")
            off = (at % SOURCE_FRAMES)*SPF
            for ch,record in enumerate(records):
                a,b,c = data[ch::2],new[ch][off:off+SPF],old[ch][off:off+SPF]
                if (off,ch) not in energy:
                    energy[off,ch] = sum(y*y for y in b),sum(y*y for y in c)
                new_energy,old_energy = energy[off,ch]
                error = math.sqrt(sum((x-y)**2 for x,y in zip(a,b))/new_energy)
                old_error = math.sqrt(sum((x-y)**2 for x,y in zip(a,c))/old_energy)
                require(error < .12 and old_error > .6,
                        f"Wrong retry audio at frame {at}, channel {ch}: new/old error {error:.4f}/{old_error:.4f}")
                record["checkedWindows"] += 1
                record["maxRelativeRms"] = max(record["maxRelativeRms"],error)
                record["minOldRelativeRms"] = min(record["minOldRelativeRms"],old_error)
                if at in points:
                    ref = new[ch]
                    def lag_error(lag):
                        return sum((a[i]-ref[(off+i+lag)%len(ref)])**2 for i in range(0,SPF,4))
                    best = min(range(-96,97),key=lag_error)
                    require(best==0,f"Retry audio offset {best} at frame {at}, channel {ch}")
                    record["bestOffsets"][str(at)] = best
        tail = pipe.read(4097)
        require(len(tail)<=4096 and len(tail)%4==0,"Unexpected AAC tail after the selected range")
    return {"matchedSamplesPerChannel":(END-FIRST)*SPF,"tailPaddingSamples":len(tail)//4,"channels":records}


def compare(out):
    gui = read(out/"export-change.json")
    require(gui["status"]=="passed" and gui["positiveEncoderProgressToWriteMs"]>=60000
            and 0<gui["firstObservedPositiveEncoderProgress"]<gui["progressBeforeReplacement"]<90,
            "No full minute of positive encoder progress before replacement")
    old, new, preserved, retry = (out/name for name in ("old.mkv","new.mkv","protected.mp4","retry.mp4"))
    require(sha(out/"previous.mp4")==sha(preserved)==gui["previousSha256"],"Protected film changed")
    require(sha(out/"active.mkv")==sha(new) and sha(old)!=sha(new),"Wrong relocated source on disk")
    traces = out/".localcut-exports"
    cancelled, success = (read(traces/(gui[key]+".json")) for key in ("cancelledTrace","retryTrace"))
    require(cancelled["status"]=="source_changed" and cancelled["terminatedPhase"]=="encode"
            and success["status"]=="success" and success["range"]==[FIRST,END],"Unexpected diagnostic")
    require(not [p for p in out.glob(".localcut-*") if p.is_dir() and p!=traces],"Leftover task media")
    info = probe(retry)
    require([s["codec_name"] for s in info["streams"]]==["h264","aac"],"Wrong retry codecs")
    video, audio = info["streams"]
    require((video["width"],video["height"],video["avg_frame_rate"])==(1920,1080,"30/1")
            and audio["sample_rate"]=="48000" and audio["channels"]==2, "Wrong retry media profile")
    result = {"preserved":check_video(preserved,0,0,15),"retry":check_video(retry,1,FIRST,END),
              "audio":check_audio(retry,old,new),"retrySha256":sha(retry),"preservedSha256":sha(preserved)}
    write(out/"checked-media.json",result)


if __name__=="__main__":
    phase, folder = sys.argv[1:]
    {"prepare":prepare,"compare":compare}[phase](Path(folder).resolve(strict=True))
