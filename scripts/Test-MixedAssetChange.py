"""Independent references for same-path audio and picture replacements in a mixed export."""
import hashlib
import math
import struct
import sys
import zlib
from array import array
from pathlib import Path

from check import ff, probe, read, sha, write

RATE, SPF = 48000, 1600
FIRST, END = 150, 1650
BED_IN, BED_OUT = 300, 1500
CARD_IN, CARD_OUT = 600, 1200
COLORS = {
    "old": ((208, 64, 40), (44, 134, 214)),
    "new": ((40, 200, 132), (224, 164, 44)),
}
CASES = {
    "baseline": ("baseline.mp4", "old", "old"),
    "audio": ("audio/retry.mp4", "new", "old"),
    "image": ("image/retry.mp4", "old", "new"),
}


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def write_card(path, colors):
    def chunk(kind, payload):
        return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload))
    # Store, rather than compress, so changing pixels cannot change the file size.
    scanline = b"\0" + bytes(colors[0])*160 + bytes(colors[1])*160
    with path.open("xb") as file:
        file.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", 320, 180, 8, 2, 0, 0, 0))
                   + chunk(b"sRGB", b"\0") + chunk(b"IDAT", zlib.compress(scanline*180, 0)) + chunk(b"IEND", b""))


def signal(frequencies, duration, amplitude):
    # Independent stereo chirps at integer cycle boundaries keep edits audible and seek offsets identifiable.
    channels = [f"{amplitude}*(sin(2*PI*({f}*t+2*t*t))+0.45*sin(2*PI*({f+293}*t+3*t*t)))" for f in frequencies]
    return "aevalsrc=" + "|".join(channels) + f":s={RATE}:d={duration}:c=stereo"


def prepare(folder):
    filters = ["drawbox=x=0:y=0:w=320:h=46:color=black:t=fill"]
    for bit in range(11):
        x, y = 6 + 34*(bit % 8), 4 if bit < 8 else 27
        filters.append(f"drawbox=x={x}:y={y}:w=20:h=16:color=white:t=fill:enable='bitand(n,{1<<bit})'")
    filters.append("setparams=range=limited:colorspace=bt709:color_trc=bt709:color_primaries=bt709")
    plate = folder / "plate.mkv"
    ff("-f","lavfi","-i","color=c=0x717171:s=320x180:r=30:d=60","-f","lavfi","-i",signal((167,239),60,.075),
       "-vf",",".join(filters),"-c:v","libx264","-threads:v","2","-crf","14","-g","30","-pix_fmt","yuv420p",
       "-colorspace","bt709","-color_primaries","bt709","-color_trc","bt709","-color_range","tv",
       "-bsf:v","h264_metadata=video_full_range_flag=0:colour_primaries=1:transfer_characteristics=1:matrix_coefficients=1",
       "-c:a","pcm_s16le","-avoid_negative_ts","disabled",plate)
    for version, pitches in (("old",(547,809)),("new",(383,977))):
        ff("-f","lavfi","-i",signal(pitches,40,.15),"-c:a","pcm_s16le",folder/f"bed-{version}.wav")
        write_card(folder/f"card-{version}.png", COLORS[version])
    for prefix, ext in (("bed","wav"),("card","png")):
        old, new = [folder/f"{prefix}-{v}.{ext}" for v in ("old","new")]
        require(old.stat().st_size == new.stat().st_size and sha(old) != sha(new), f"Invalid versions of {prefix}")
    require([s["codec_name"] for s in probe(plate)["streams"]] == ["h264","pcm_s16le"],"Invalid base video")
    files = [plate, *(folder/f"bed-{v}.wav" for v in COLORS), *(folder/f"card-{v}.png" for v in COLORS)]
    write(folder/"mixed-asset-inputs.json",{p.name:{"bytes":p.stat().st_size,"sha256":sha(p)} for p in files})


def make_short_wav(source, target):
    # Move 30 seconds of capacity into an inert RIFF chunk before the data chunk.
    # The container stays the same size while its only audio stream ends at 10 s.
    wav = source.read_bytes()
    require(wav[:4] == b"RIFF" and wav[8:12] == b"WAVE", "Expected a RIFF WAVE fixture")
    pos = 12
    while pos + 8 <= len(wav):
        kind, length = struct.unpack_from("<4sI", wav, pos)
        end = pos + 8 + length
        require(end <= len(wav), "Truncated original WAVE chunk")
        if kind == b"data":
            keep = 10 * RATE * 4
            require(length == 40 * RATE * 4, "Wrong original stereo PCM length")
            padding = length - keep - 8
            with target.open("xb") as out:
                out.write(wav[:pos])
                out.write(struct.pack("<4sI", b"JUNK", padding))
                out.write(bytes(padding))
                out.write(struct.pack("<4sI", b"data", keep))
                out.write(wav[pos+8:pos+8+keep])
                out.write(wav[end:])
            return
        pos = end + length % 2
    raise ValueError("No PCM data chunk in original fixture")


def idat_bounds(data):
    require(data[:8] == b"\x89PNG\r\n\x1a\n", "Invalid PNG fixture signature")
    pos = 8
    while pos + 12 <= len(data):
        length, kind = struct.unpack_from(">I4s", data, pos)
        end = pos + 8 + length
        require(end + 4 <= len(data), "Truncated PNG fixture chunk")
        if kind == b"IDAT":
            require(length > 2, "Missing compressed picture data")
            return pos + 8, end
        pos = end + 4
    raise ValueError("No PNG picture data chunk")


def invalid_input_evidence(folder):
    corrupt = folder / "card-corrupt.png"
    old_card = (folder / "card-old.png").read_bytes()
    bad_card = corrupt.read_bytes()
    start, end = idat_bounds(old_card)
    require(len(bad_card) == len(old_card) and bad_card[:start] == old_card[:start]
            and bad_card[start+1:] == old_card[start+1:] and bad_card[start] == (old_card[start] ^ 1),
            "Corrupt fixture must change exactly one IDAT payload byte")
    stored_crc = struct.unpack_from(">I", bad_card, end)[0]
    actual_crc = zlib.crc32(bad_card[start-4:end])
    require(zlib.crc32(old_card[start-4:end]) == stored_crc != actual_crc, "Expected a bad IDAT checksum")
    try:
        zlib.decompress(bad_card[start:end])
    except zlib.error:
        pass
    else:
        raise ValueError("Damaged PNG still has a decodable pixel payload")
    try:
        ff("-xerror", "-i", corrupt, "-frames:v", "1", "-f", "null", "-")
    except RuntimeError as exc:
        decode_error = str(exc)
    else:
        raise ValueError("FFmpeg unexpectedly decoded the damaged picture")

    short = folder / "bed-short.wav"
    old_wav = folder / "bed-old.wav"
    info = probe(short)
    streams = info["streams"]
    require(len(streams) == 1 and streams[0]["codec_name"] == "pcm_s16le"
            and streams[0]["sample_rate"] == str(RATE) and streams[0]["channels"] == 2
            and streams[0]["time_base"] == "1/48000" and int(streams[0]["duration_ts"]) == 10*RATE
            and float(info["format"]["duration"]) == 10, "Short WAVE is not valid 10-second stereo PCM")
    observed, digest = pcm(short)
    original, _ = pcm(old_wav)
    for channel, reference in zip(observed, original):
        require(len(channel) == 10*RATE and channel == reference[:10*RATE], "Wrong short audio samples")
    require(short.stat().st_size == old_wav.stat().st_size, "Short WAVE and original differ in file size")
    return {
        "image":{"bytes":len(bad_card), "sha256":sha(corrupt), "damagedChunk":"IDAT",
                 "storedCrc":stored_crc, "actualCrc":actual_crc, "decodeError":decode_error},
        "audio":{"bytes":short.stat().st_size, "sha256":sha(short), "seconds":10, "requiredSeconds":40,
                 "decodedSamplesPerChannel":len(observed[0]), "decodedPcmSha256":digest},
    }


def prepare_invalid(folder):
    prepare(folder)
    make_short_wav(folder / "bed-old.wav", folder / "bed-short.wav")
    data = bytearray((folder / "card-old.png").read_bytes())
    first, _ = idat_bounds(data)
    data[first] ^= 1
    with (folder / "card-corrupt.png").open("xb") as out:
        out.write(data)
    write(folder / "invalid-inputs.json", invalid_input_evidence(folder))


def frames(path):
    # Retain spatially separate color patches and every frame number at a bounded reference size.
    raw = ff("-i",path,"-map","0:v:0","-an","-vf","scale=80:45:flags=area:in_color_matrix=bt709,format=rgb24",
             "-fps_mode","passthrough","-f","rawvideo","pipe:1")
    size = 80*45*3
    require(len(raw)%size == 0, "Partial picture")
    return [memoryview(raw)[off:off+size] for off in range(0,len(raw),size)]


def rgb(picture,x,y):
    i = (y*80+x)*3
    return tuple(picture[i:i+3])


def bt709(value):
    srgb = value/255
    linear = srgb/12.92 if srgb <= .04045 else ((srgb+.055)/1.055)**2.4
    return round(255*(4.5*linear if linear < .018 else 1.099*linear**.45-.099))


def check_pictures(path, plate, card):
    decoded = frames(path)
    require(len(decoded)==END-FIRST,f"Wrong frame count in {path}")
    expected = [tuple(map(bt709,col)) for col in COLORS[card]]
    card_peak = plate_peak = 0
    for frame, picture in enumerate(decoded,FIRST):
        is_card = CARD_IN <= frame < CARD_OUT
        for x in (6,19,32,47,60,73):
            for y in (15,26,39):
                color = rgb(picture,x,y)
                reference = expected[x//40] if is_card else rgb(plate[frame],x,y)
                error = max(abs(v-r) for v,r in zip(color,reference))
                require(error <= 6,f"{path.name} frame {frame} at ({x},{y}): RGB {color} vs {reference}")
                if is_card:
                    card_peak = max(card_peak,error)
                else:
                    plate_peak = max(plate_peak,error)
        if not is_card:
            for bit in range(11):
                x, y = (16+34*(bit%8))//4, (12 if bit<8 else 35)//4
                value = rgb(picture,x,y)[1]
                require((value>200 if frame&(1<<bit) else value<50),f"{path.name} wrong source index at frame {frame}")
    raw_hash = ff("-i",path,"-map","0:v:0","-an","-pix_fmt","yuv420p","-fps_mode","passthrough",
                  "-f","hash","-hash","sha256","pipe:1").decode().strip()
    return {"frames":len(decoded),"videoFrames":len(decoded)-(CARD_OUT-CARD_IN),"pictureFrames":CARD_OUT-CARD_IN,
            "pictureVersion":card,"maxCardChannelError":card_peak,"maxPlateChannelError":plate_peak,
            "decodedVideoHash":raw_hash}


def pcm(path):
    raw = ff("-i",path,"-map","0:a:0","-ac","2","-ar",str(RATE),"-f","s16le","pipe:1")
    samples = array("h")
    samples.frombytes(raw)
    return [samples[::2],samples[1::2]], hashlib.sha256(raw).hexdigest()


def audio_refs(folder):
    plate, _ = pcm(folder/"plate.mkv")
    require(len(plate[0]) == 1800*SPF, "Base audio length")
    refs = {}
    for v in COLORS:
        clip, _ = pcm(folder/f"bed-{v}.wav")
        require(len(clip[0]) == (BED_OUT-BED_IN)*SPF, "Independent audio length")
        stems, mixed = [], []
        for base, bed in zip(plate,clip):
            stem = array("h",[0])*len(base)
            stem[BED_IN*SPF:BED_OUT*SPF] = bed
            stems.append(stem)
            mixed.append(array("h",(x+y for x,y in zip(base,stem))))
        refs[v] = stems,mixed
    return plate,refs


def best_lag(window,reference,offset):
    def distance(lag):
        return sum((window[i]-reference[offset+i+lag])**2 for i in range(0,SPF,4))
    return min(range(-96,97),key=distance)


def check_sound(path, version, base, refs):
    decoded, digest = pcm(path)
    count = (END-FIRST)*SPF
    require(count <= len(decoded[0]) <= count+1024,f"Output length differs from range: {path}")
    stems, mixed = refs[version]
    other = refs["new" if version=="old" else "old"][1]
    checks = {FIRST,END-1,900,*(f for c in (BED_IN,CARD_IN,CARD_OUT,BED_OUT) for f in (c-1,c))}
    channels = []
    for ch, sound in enumerate(decoded):
        peak = outside_peak = 0.
        closest_wrong = math.inf
        offsets = {}
        for at in range(FIRST,END):
            start = at*SPF
            local = (at-FIRST)*SPF
            window = sound[local:local+SPF]
            ref = mixed[ch][start:start+SPF]
            error = math.sqrt(sum((a-b)**2 for a,b in zip(window,ref))/sum(b*b for b in ref))
            require(error < .12,f"{path} ch{ch} frame {at} relative audio RMS {error:.4f}")
            peak = max(peak,error)
            bed_active = BED_IN <= at < BED_OUT
            if bed_active:
                obsolete = other[ch][start:start+SPF]
                wrong = math.sqrt(sum((a-b)**2 for a,b in zip(window,obsolete))/sum(b*b for b in obsolete))
                require(wrong > .6,f"{path.name} ch{ch} frame {at} cannot distinguish the two mixes")
                closest_wrong = min(closest_wrong,wrong)
            else:
                outside_peak = max(outside_peak,error)
            if at in checks:
                lags = {"mix":best_lag(window,mixed[ch],start)}
                primary = [a-b for a,b in zip(window,stems[ch][start:start+SPF])]
                lags["base"] = best_lag(primary,base[ch],start)
                if bed_active:
                    isolated = [a-b for a,b in zip(window,base[ch][start:start+SPF])]
                    lags["external"] = best_lag(isolated,stems[ch],start)
                require(all(v==0 for v in lags.values()),f"{path.name} ch{ch} frame {at}: offsets {lags}")
                offsets[str(at)] = lags
        channels.append({"channel":ch,"checkedWindows":END-FIRST,"worstRelativeRms":peak,
                         "worstOutsideBedRms":outside_peak,"minimumWrongBedRms":closest_wrong,"offsets":offsets})
    return {"externalVersion":version,"rangeSamplesPerChannel":count,"paddingSamples":len(decoded[0])-count,
            "decodedPcmSha256":digest,"channels":channels}


def compare(folder):
    base, refs = audio_refs(folder)
    plate = frames(folder/"plate.mkv")
    require(len(plate)==1800,"Base frame count")
    baseline_hash = sha(folder/"baseline.mp4")
    outputs = {}
    for case,(relative,bed,card) in CASES.items():
        path = folder/relative
        streams = probe(path)["streams"]
        require([s["codec_name"] for s in streams]==["h264","aac"] and
                (streams[0]["width"],streams[0]["height"],streams[0]["avg_frame_rate"])==(1920,1080,"30/1") and
                (streams[1]["sample_rate"],streams[1]["channels"])==("48000",2),"Unexpected output specification")
        if case != "baseline":
            sub = folder/case
            require(sha(sub/"protected.mp4")==baseline_hash,f"{case} previous film changed")
            require(sha(sub/"bed.wav")==sha(folder/f"bed-{bed}.wav") and
                    sha(sub/"card.png")==sha(folder/f"card-{card}.png"),f"Wrong input combination for {case}")
        outputs[case] = {"fileSha256":sha(path),"picture":check_pictures(path,plate,card),
                         "sound":check_sound(path,bed,base,refs)}
    require(outputs["baseline"]["picture"]["decodedVideoHash"]==outputs["audio"]["picture"]["decodedVideoHash"],
            "Audio replacement changed decoded video")
    require(outputs["baseline"]["sound"]["decodedPcmSha256"]==outputs["image"]["sound"]["decodedPcmSha256"],
            "Picture replacement changed decoded audio")
    write(folder/"mixed-asset-media.json",{"outputs":outputs,"protectedSha256":baseline_hash})


def compare_invalid(folder):
    inputs = read(folder / "invalid-inputs.json")
    gui = read(folder / "invalid-relocation.json")
    baseline = sha(folder / "baseline.mp4")
    require(gui["status"] == "passed", "Editor did not complete rejection and recovery")
    for case, filename in (("audio","bed-short.wav"), ("image","card-corrupt.png")):
        rejection = gui[case]["rejection"]
        require(rejection["invalidSha256"] == inputs[case]["sha256"] == sha(folder / filename),
                f"{case}: editor did not reject the independently checked input")
        require(rejection["projectFileSha256Before"] == rejection["projectFileSha256AfterFailure"]
                and rejection["filmSha256AfterFailure"] == baseline,
                f"{case}: rejection changed the saved project or baseline export")
        require(not (folder / case / "invalid.mp4").exists(), f"{case}: invalid media was published")
    compare(folder)


if __name__=="__main__":
    mode, destination = sys.argv[1:]
    {"prepare":prepare, "compare":compare, "prepare-invalid":prepare_invalid, "compare-invalid":compare_invalid}[mode](Path(destination).resolve(strict=True))
