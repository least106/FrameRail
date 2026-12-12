"""Check the second export against independently decoded, trimmed first-generation MP4s."""
import hashlib
import sys
from array import array
from pathlib import Path

from boundary import RATE, SPF, decode, diagnose_offset, lag, packets, presentation, relative_rms, require
from check import ff, probe, read, sha, write


# Timeline frame zero is the first selected source frame in each program.
SPLICES = {
    "splice-a": (("mp3/exact", 27, 51), ("aac/prefix", 11, 50)),
    "splice-b": (("mp3/prefix", 19, 50), ("aac/exact", 13, 51)),
}


def pcm_hash(sound):
    return hashlib.sha256(sound.tobytes()).hexdigest()


def raw_samples(path, fmt, stereo_count):
    sound = array(fmt)
    sound.frombytes(path.read_bytes())
    require(len(sound) == stereo_count * 2, f"Incomplete program PCM: {path}")
    return sound


def pictures(path):
    # The first-generation movies all show the same gray plate. Count decoded
    # frames and check this plate; the distinct sound identifies the two clips.
    tile = 16 * 16
    data = ff("-i", path, "-map", "0:v:0", "-an", "-vf", "scale=16:16:flags=area,format=gray",
              "-fps_mode", "passthrough", "-f", "rawvideo", "-pix_fmt", "gray", "pipe:1")
    require(len(data) % tile == 0, f"Incomplete decoded video frame: {path}")
    return [data[i:i+tile] for i in range(0, len(data), tile)]


def track_format(info, path):
    streams = info["streams"]
    require(len(streams) == 2 and streams[0]["codec_name"] == "h264" and streams[1]["codec_name"] == "aac"
            and streams[1]["channels"] == 2 and int(streams[1]["sample_rate"]) == RATE,
            f"Expected H.264 and 48 kHz stereo AAC: {path}")


def inputs(folder, spans):
    archive = read(folder / "inputs" / "compressed-media.json")
    require(not archive["issues"], "First-generation media verification failed")
    reference, float_reference, video, evidence = array("h"), array("f"), [], []
    for key, first, end in spans:
        source = folder / "inputs" / (key + ".mp4")
        report = archive["outputs"][key]
        require(sha(source) == report["fileSha256"], f"First-generation SHA-256 differs: {source}")
        info = probe(source)
        track_format(info, source)
        sound, floating, images = decode(source), decode(source, "f32le"), pictures(source)
        count = report["validFrameCount"] * SPF
        timing, issues = presentation(source, info, packets(source), count, len(sound)//2)
        require(0 < first < end == len(images) == report["validFrameCount"], f"Wrong source bounds: {key}")
        require(not issues and len(floating) == 2 * count and
                pcm_hash(floating) == report["previousExport"]["validDecodedFloatPcmSha256"],
                f"First-generation PCM or duration differs: {key} {issues}")
        sample_slice = slice(2 * first * SPF, 2 * end * SPF)
        reference.extend(sound[sample_slice])
        float_reference.extend(floating[sample_slice])
        video.extend(images[first:end])
        evidence.append({"source": key + ".mp4", "sha256": report["fileSha256"], "frames": [first, end],
                         "samplesPerChannel": [first * SPF, end * SPF], "firstGenerationTiming": timing})
    return reference, float_reference, video, evidence


def independent_aac(folder, program_s16):
    # The MLT read-ahead workers request s16, then the AAC consumer converts
    # it to interleaved float. Feed the same integer samples to FFmpeg.
    output = folder / "independent.m4a"
    ff("-f", "s16le", "-ar", str(RATE), "-ac", "2", "-i", program_s16, "-vn", "-c:a", "aac",
       "-b:a", "320000", "-threads:a", "2", "-sample_fmt", "fltp", "-profile:a", "aac_low",
       "-movie_timescale", str(RATE), "-use_editlist", "1", output)
    return output


def access_units(path):
    hashes = [p["data_hash"] for p in packets(path, payload_hash=True)]
    require(hashes and all(h.startswith("SHA256:") for h in hashes), f"Missing AAC payload hashes: {path}")
    return hashes


def compare_channel(ch, frames, cut, source, source_float, program, program_float, output, actual, control):
    issues = []
    count = frames * SPF
    diff = [abs(x-y) for x, y in zip(program, source)]
    peak = max(diff)
    float_peak = max(abs(x-y) for x,y in zip(program_float, source_float))
    locations = (0, cut-1, cut, frames-2, frames-1)
    boundary = {}
    worst_rms = 0
    for frame in range(frames):
        pos = frame * SPF
        span = slice(pos, pos + SPF)
        got, expected = output[span], source[span]
        rms = relative_rms(got, expected)
        worst_rms = max(worst_rms, rms)
        if frame in locations:
            shift = lag(got, source, pos)
            detail = {"sourceVsGraphMaxLsb": max(diff[span]), "aacRelativeRms": rms, "bestOffset": shift,
                      "vsIndependentAacEqualSamples": sum(a == b for a,b in zip(actual[span], control[span]))}
            if shift or max(diff[span]) > 1:
                detail["diagnosticOffset"] = diagnose_offset(got, source, pos)
            if shift:
                issues.append(f"ch{ch} frame {frame}: best lag {shift}")
            boundary[str(frame)] = detail
    # Include positions immediately adjacent to the sharp splice. Every offset
    # candidate uses the exact same sample positions, including the cut edge.
    splice = cut * SPF
    edge_offsets = {}
    for side, window in (("before", range(splice-256, splice)), ("after", range(splice, splice+256))):
        best = min(range(-96, 97), key=lambda shift: sum((output[i]-source[i+shift])**2 for i in window))
        edge_offsets[side] = best
        if best:
            issues.append(f"ch{ch}: {side} splice immediate 256-sample window lag {best}")
    tail_rms = relative_rms(output[-64:], source[-64:])
    if peak > 1 or float_peak > 1.0 / 32768 or worst_rms >= .12 or tail_rms >= .15:
        issues.append(f"ch{ch}: source/program peak {peak} LSB, float peak {float_peak}, "
                      f"AAC worst frame RMS {worst_rms}, final 64 RMS {tail_rms}")
    return {"sourceVsGraphMaxLsb": peak, "sourceVsGraphFloatMaxDifference": float_peak,
            "sourceVsGraphFirstSampleBeyondOneLsb": next((i for i,v in enumerate(diff) if v > 1), None),
            "cutAdjacentBestOffsets": edge_offsets, "windows": boundary,
            "worstFrameRelativeRms": worst_rms, "last64RelativeRms": tail_rms,
            "lastFrameGraphMaxLsb": max(diff[-SPF:]), "lastSampleIndex": count-1,
            "sourceLastSample": source[-1], "graphLastSample": program[-1],
            "outputLastSample": actual[-1], "independentLastSample": control[-1],
            "lastFrameVsIndependentMaxAbsDifference": max(abs(a-b) for a,b in zip(actual[-SPF:], control[-SPF:]))}, issues


def compare_case(root, name, spans):
    case = root / name
    reference, float_reference, video, source_details = inputs(root, spans)
    out = case / "second.mp4"
    info = probe(out)
    track_format(info, out)
    cut = spans[0][2] - spans[0][1]
    frames = len(video)
    count = frames * SPF
    program = raw_samples(case / "program.s16le", "h", count)
    graph = raw_samples(case / "program.f32le", "f", count)
    output = decode(out)
    actual = decode(out, "f32le")
    timing, issues = presentation(out, info, packets(out), count, len(output)//2)
    # Keep explicit track and decode extent failures in the report even when
    # there is extra padding; never permit it to satisfy the valid-range check.
    require(len(output) >= 2*count and len(actual) >= 2*count, f"{name} is missing valid samples")
    same_source_program = graph.tobytes() == float_reference.tobytes()
    if not same_source_program:
        issues.append("Program float PCM differs from the independently decoded and trimmed source samples")
    independent = independent_aac(case, case / "program.s16le")
    control = decode(independent, "f32le")
    require(len(control) == 2*count, f"{name} independent encode has incorrect effective duration")
    out_hashes, independent_hashes = access_units(out), access_units(independent)
    same_pcm = actual.tobytes() == control.tobytes()
    if out_hashes != independent_hashes or not same_pcm:
        issues.append("Second-generation AAC payloads or decoded float PCM differ from independent program encoding")
    image = pictures(out)
    pixel_error = max((abs(a-b) for x,y in zip(image,video) for a,b in zip(x,y)), default=None)
    if len(image) != frames or pixel_error is None or pixel_error > 2:
        issues.append(f"Unexpected decoded video: {len(image)} frames, gray difference {pixel_error}")
    channels = []
    for ch in (0,1):
        values, errors = compare_channel(ch, frames, cut, reference[ch::2], float_reference[ch::2], program[ch::2],
                                         graph[ch::2], output[ch:2*count:2], actual[ch:2*count:2], control[ch::2])
        channels.append(values)
        issues.extend(errors)
    return {"sources": source_details, "cutFrame": cut, "cutSamplePerChannel": cut*SPF, "frames": frames,
            "expectedSamplesPerChannel": count, "decodedSamplesPerChannel": len(output)//2, "presentation": timing,
            "decodedVideoFrames": len(image), "grayPlateMaxCodeDifference": pixel_error,
            "secondMp4Sha256": sha(out), "sourceReferenceF32Sha256": pcm_hash(float_reference),
            "sameSourceProgramFloatPcm": same_source_program,
            "programF32Sha256": pcm_hash(graph), "programS16Sha256": pcm_hash(program),
            "independentInput": "program.s16le", "independentFileSha256": sha(independent),
            "secondDecodedF32Sha256": pcm_hash(actual), "independentDecodedF32Sha256": pcm_hash(control),
            "sameDecodedFloatPcm": same_pcm, "sameAacAccessUnits": out_hashes == independent_hashes,
            "aacAccessUnits": len(out_hashes), "independentAccessUnits": len(independent_hashes),
            "firstDifferentAccessUnit": next((i for i,p in enumerate(zip(out_hashes, independent_hashes))
                                              if p[0] != p[1]), None), "channels": channels, "issues": issues}


def compare(root):
    cases, issues = {}, []
    for name, spans in SPLICES.items():
        cases[name] = compare_case(root, name, spans)
        issues.extend(name + ": " + issue for issue in cases[name]["issues"])
    write(root / "reimport-media.json", {"cases": cases, "issues": issues})
    require(not issues, "Second-generation media differs: " + "; ".join(issues))


if __name__ == "__main__":
    compare(Path(sys.argv[1]).resolve(strict=True))
