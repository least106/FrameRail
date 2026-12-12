"""Check color and first-paint pairing for the archived mixed project inside its RDP job."""
import os
import statistics
import sys
from pathlib import Path

from check import EXPORT, code_at, color_patches, export_picture_codes, ff, read, sha, source_at, write

VERSIONS = ("baseline", "production")
CUT_FRAMES = (44, 45, 89, 90)
SURFACES = ("source", "program", "source-screen", "program-screen", "source-capture", "program-capture", "export")


def decoded_hashes(path):
    def digest(args):
        return ff("-i",path,*args,"-f","hash","-hash","sha256","pipe:1").decode().strip()
    return {"rgb":digest(("-map","0:v:0","-an","-pix_fmt","rgb24","-c:v","rawvideo")),
            "pcm":digest(("-map","0:a:0","-vn","-ac","2","-ar","48000","-c:a","pcm_f32le"))}


def stats(values):
    return {"maxChannelError":max(map(abs,values)), "rmse":(sum(x*x for x in values)/len(values))**.5}


def accuracy(out, snapshot):
    fixture = snapshot/"fixture"
    original_export = decoded_hashes(fixture/"previous.mp4")
    result = {"projectSha256":sha(fixture/"mixed.json"), "previousExport":original_export, "versions":{}}
    failures = []
    def check(ok, message):
        if not ok:
            failures.append(message)

    reference = {}
    for at in CUT_FRAMES:
        name, src = source_at(at)
        reference[at] = color_patches(fixture/"media"/name,src)
    patches = sum(len(flat) for colors,flat in reference.values())
    check(patches == 27, "The four source frames no longer have the archived 27 uniform patches")
    for version in VERSIONS:
        case = out/version
        report = read(case/"color.json")
        check(report["status"]=="passed" and Path(report["reader"]).resolve()==(snapshot/version/"mltavformat.dll").resolve(),
              version+" loaded a different reader/scaler")
        check(Path(report["sdl"]).resolve()==(snapshot/version/"mltsdl2.dll").resolve()
              and Path(report["ffmpeg"]).resolve()==(snapshot/"runtime/avformat-63.dll").resolve(),version+" runtime mismatch")
        totals = {surface:[] for surface in SURFACES}
        observations = {}
        for at in CUT_FRAMES:
            source, flat = reference[at]
            expected = [source[i] for i in flat]
            record = {"indices":flat, "original":expected}
            for surface in SURFACES:
                if surface == "export":
                    path,frame = case/"range.mp4",at-EXPORT[0]
                else:
                    mode,_,kind = surface.partition("-")
                    suffix = "-"+kind if kind else ""
                    path,frame = case/f"{mode}-{at}{suffix}.png",0
                colors,_ = color_patches(path,frame)
                observed = [colors[i] for i in flat]
                record[surface] = observed
                totals[surface].extend(a-b for p,q in zip(observed,expected) for a,b in zip(p,q))
            if version=="production":
                check(all(record[k]==record["source-capture"] for k in ("source","program","program-capture")),
                      f"Monitors or full-size screenshots change native source colors at {at}")
            observations[at] = record
        errors = {name:stats(values) for name,values in totals.items()}
        raw = report["sourceRgbAtNativeAndPreviewSize"]
        control = report["rgbScalerControl"]
        for name,red in raw.items():
            delta=max(abs(a-b) for a,b in zip(red["320"],red["960"]))
            check(delta>=15 if version=="baseline" else delta<=2,version+" unexpected native-to-scaled red "+name)
            check(red["properties320"]=={"colorspace":0,"fullRange":1,"profileColorspace":709},version+" native RGB tags "+name)
            check(red["properties960"]["fullRange"]==int(version=="production"),version+" scaled RGB range "+name)
            check(red["320"]==control["defaultRgbResize"] and red["960"]==control[
                "rgbDefaultToBt709" if version=="baseline" else "defaultRgbResize"],version+" isolated matrix reproduction "+name)
        # Allow native YUV-to-RGB rounding and compare against the independent FFmpeg decode.
        for surface in SURFACES:
            limit = 3
            expect_failure = version=="baseline" and surface in ("source","program","source-screen","program-screen","program-capture")
            peak = errors[surface]["maxChannelError"]
            check(peak>=15 if expect_failure else peak<=limit, f"{version} {surface} max channel error {peak}")
        codes = export_picture_codes(case/"range.mp4")
        check(codes==[code_at(f) for f in range(*EXPORT)],version+" exported different source frames")
        hashes = decoded_hashes(case/"range.mp4")
        check(hashes==original_export,version+" decoded export changed from the prior mixed project")
        result["versions"][version]={"sourceToPreviewRed":raw,"rgbScalerControl":report["rgbScalerControl"],
                                     "patchErrors":errors,"patches":observations,"decodedExport":hashes,"frames":len(codes)}
    for at in CUT_FRAMES:
        # The full-size native source capture does not invoke the scaler.
        check(sha(out/"baseline"/f"source-{at}-capture.png")==sha(out/"production"/f"source-{at}-capture.png"),
              f"Native source screenshot changed at {at}")
    for key,mode in (("direct-rgb","direct-project-rgb"),("encoder-input","encoder-input-yuv422")):
        evidence = read(out/(key+".json"))
        check(evidence["pictureReference"]==mode and evidence["pictureTolerancePassed"]
              and evidence.get("audioComparisonPassed") and evidence["audioSlices"][0]["audioLagSamples"]==0,
              key+" failed the existing RGB/PCM limits")
        result[key] = {k:evidence.get(k) for k in ("pictureReference","worstFrame","worstRgbRmse","audioComparisonPassed")}
    result.update({"uniformSourcePatches":patches,"issues":failures,"passed":not failures})
    write(out/"color-accuracy.json",result)
    if failures:
        raise ValueError("; ".join(failures))


def timing(out, snapshot):
    results, checked_pngs, warnings = {}, {}, []
    def verify(ok, why):
        if not ok:
            raise ValueError(why)
    def metric(sample, process, expected_code):
        verify(sample["position"]==sample["target"]==0 and sample["serial"]>0 and sample["version"]==sample["requestVersion"],
               process+" presented an unrelated frame")
        verify(sample["imageWidth"]==960 and sample["imageHeight"]==540 and sample["milliseconds"]>0,
               process+" timing or resolution mismatch")
        path = out/sample["imagePath"]
        key = sha(path)
        verify(key==sample["imageSha256"],process+" paint image changed")
        if key not in checked_pngs:
            checked_pngs[key]=export_picture_codes(path)
        verify(checked_pngs[key]==[expected_code],f"{process}: {path.name} expected {expected_code}, saw {checked_pngs[key]}")
        return sample["milliseconds"]

    for name in ("pcm.mkv","aac.mp4"):
        rows = []
        for round_no in range(7):
            pair = {}
            for version in VERSIONS:
                key = f"{name}-r{round_no}-{version}"
                p = read(out/(key+".json"))
                verify(p["status"]=="success" and p["startupOnly"] and not p["timingEnabled"] and not p["decodeDiagnostic"],
                       key+" unexpected timing mode")
                verify(Path(p["readerModule"]).resolve()==(snapshot/version/"mltavformat.dll").resolve(),key+" wrong MLT module")
                verify(Path(p["source"]).resolve()==(snapshot/"fixture/media"/name).resolve()
                       and Path(p["project"]).resolve()==(snapshot/"fixture/mixed.json").resolve(),key+" wrong inputs")
                known_name=Path(p["knownSourcePath"]).name
                verify(known_name in ("pcm.mkv","aac.mp4") and len(p["knownSourceOpens"])==3,key+" missing known opens")
                pair[version]={"source":metric(p["sourceFirstOpen"],key,256 if name=="aac.mp4" else 0),
                               "program":metric(p["projectFirstOpen"],key,11),
                               "knownSource":statistics.median(metric(s,key,256 if known_name=="aac.mp4" else 0)
                                                               for s in p["knownSourceOpens"])}
                pair[version]["knownSourceFile"] = known_name
            rows.append(pair)
        report = {}
        for field in ("source","program","knownSource"):
            original = [r["baseline"][field] for r in rows[1:]]
            fixed = [r["production"][field] for r in rows[1:]]
            differences = [b-a for a,b in zip(original,fixed)]
            guards=[]
            for start in (0,3):
                a,b=original[start:start+3],fixed[start:start+3]
                guard=all(q>p for p,q in zip(a,b)) and statistics.median(b)-statistics.median(a)>max(a)-min(a)
                guards.append(guard)
            if any(guards):
                warnings.append({"source":name,"metric":field,"threePairGroups":guards})
            report[field]={"baselineMedianMs":statistics.median(original),"fixedMedianMs":statistics.median(fixed),
                           "pairedDeltaMedianMs":statistics.median(differences),"slowerPairs":sum(d>0 for d in differences),
                           "regressionInThreePairGroups":guards}
        results[name]={"warmup":rows[0],"pairs":rows[1:],"metrics":report}
    write(out/"color-timing.json",{"project":"mixed.json","samples":results,"newProcessRuns":28,
                                   "distinctPaintedImages":len(checked_pngs),"regressionSignals":warnings})


if __name__ == "__main__":
    out = Path(sys.argv[2]).resolve(strict=True)
    job = read(out/"job.json")
    if out.name!=os.environ.get("FRAMERAI_TEST_JOB_ID") or job["protocol"]!=2 or os.environ.get("SDL_AUDIODRIVER")!="dummy":
        raise SystemExit("Use the PreviewColor RDP job")
    {"accuracy":accuracy,"timing":timing}[sys.argv[1]](out, Path(job["snapshot"]))
