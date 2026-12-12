"""Cross-check both paired experiments against stock ffprobe and actual file-read intervals."""
import argparse
from bisect import bisect_right
import hashlib
import json
from pathlib import Path
from statistics import median
import subprocess

def load(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))

def sha(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest().upper()

def packet_map(ffprobe, path):
    command = [ffprobe, "-v", "error", "-show_packets", "-show_streams", "-show_data_hash", "sha256",
               "-show_entries", "packet=stream_index,pts,pos,size,data_hash:stream=index,codec_type", "-of", "json", path]
    info = json.loads(subprocess.check_output(command, creationflags=getattr(subprocess,"CREATE_NO_WINDOW",0)))
    audio, = [s["index"] for s in info["streams"] if s["codec_type"]=="audio"]
    video = []
    with path.open("rb") as raw:
        for n,p in enumerate(info["packets"]):
            pos, size = int(p["pos"]), int(p["size"])
            raw.seek(pos)
            first, = raw.read(1)
            assert first and size>0
            length = 9-first.bit_length()
            raw.seek(pos+length+2)
            flags, = raw.read(1)
            assert flags & 6 == 0
            # Packet position points at the Block track number; cross-check the derived
            # payload address against packet hashes independently calculated by ffprobe.
            if n%157==0:
                assert hashlib.sha256(raw.read(size)).hexdigest() == p["data_hash"].split(":")[1].lower()
            if p["stream_index"]!=audio:
                begin = pos+length+3
                video.append((begin, begin+size))
    video.sort()
    assert all(a[1]<=b[0] for a,b in zip(video,video[1:]))
    return info["packets"], audio, video

def expected(packets,audio,frame):
    first=frame*1470
    start=max(0,first-128)//147*147
    end=(first+1470+128+146)//147*147
    preroll=max(0,start-11025)
    anchor=None
    entries=[]; distance=44100; last_pos=-1
    next_sample=-1; payload_hash=14695981039346656037; n=0; delivered=0
    for index,p in enumerate(packets,1):
        if p["stream_index"]!=audio: continue
        pos,pts,size=int(p["pos"]), int(p["pts"]), int(p["size"])
        for value in (pos,pts,size):
            payload_hash=((payload_hash^value)*1099511628211)&((1<<64)-1)
        stamp=(pts*44100+500)//1000
        if next_sample<0 or abs(stamp-next_sample)>45: next_sample=stamp
        sample=next_sample
        next_sample+=size//4
        delivered+=max(0,min(next_sample,end)-max(start,sample))
        n+=1
        if anchor is None:
            if pos!=last_pos and (not entries or sample>=entries[-1][2]+distance):
                if len(entries)==4096:
                    entries=entries[::2]
                    distance*=2
                entries.append([pos,pts,sample,size])
            last_pos=pos
            if next_sample>preroll: anchor=(pts,size)
        if next_sample>=end:
            digest=14695981039346656037
            for entry in entries:
                for v in entry: digest=((digest^v)*1099511628211)&((1<<64)-1)
            return dict(indexAnchors=len(entries),indexAnchorHash=format(digest,"x"),traceAnchors=entries,
                        blocks=index,audioBlocks=n,videoBlocks=index-n,audioMetadataHash=format(payload_hash,"x"),
                        prerollBlockPtsMs=anchor[0],prerollBlockBytes=anchor[1],copiedNativeSamples=delivered)
    raise AssertionError("Incomplete native packet prefix")

def video_reads(ranges,video,open_bytes,index_bytes):
    ends=[v[1] for v in video]
    scanned=overlap=0
    for lo,hi in ranges:
        lo2=lo+max(0,open_bytes-scanned)
        hi2=min(hi,lo+open_bytes+index_bytes-scanned)
        if lo2<hi2:
            i=bisect_right(ends,lo2)
            while i<len(video) and video[i][0]<hi2:
                overlap+=max(0,min(hi2,video[i][1])-max(lo2,video[i][0]))
                i+=1
        scanned+=hi-lo
    assert scanned>=open_bytes+index_bytes
    return scanned,overlap

def suite(directory,arms,media):
    state=load(directory/"run.json")
    build=Path(state["modulePath"]).parent.parent
    assert build.is_relative_to(directory.parent.resolve())
    assert state["status"]=="passed" and state["protocol"]==2 and state["session"]>0
    assert state["exe"]==sha(build/"bin/matroska-pcm-index.exe") and state["module"]==sha(build/"bin/avformat-63.dll")
    assert len(state["runs"])==len(arms)*2*9
    measured={}; traced={}; cancelled={}; checks=0; silent=0; identical=0; error=0
    ids=set()
    for entry in state["runs"]:
        arm,fx,kind,run=entry["arm"],entry["fixture"],entry["case"],entry["pass"]
        rid=entry["id"]
        assert entry["exit"]==0 and rid not in ids
        ids.add(rid)
        r=load(directory/(rid+".json"))
        assert (r["mode"],r["case"],r["fixture"],r["status"],r["session"])==(arm,kind,fx,"passed",state["session"])
        assert Path(r["avformat"])==Path(state["modulePath"])
        rows=r["measurements"]
        assert [x["frame"] for x in rows if "pcm" in x]==(
            [14400,28770] if kind in ("timing","trace") else [0,30,90,91,28650,28651,28770] if kind=="edges" else [30])
        for x in rows:
            if kind=="cancel" and "cancelled" in x:
                assert x["cancelled"] and x["completedAtStop"]-x["completedAtRequest"]==1
                assert 479900<=x["lastBlockPtsMs"]<=481000 and x["stopMs"]>=0
                if fx=="sparse": assert x["audioBlocks"]==134 and x["lastBlockStream"]!=x["audioStream"]
                cancelled.setdefault(fx+"/"+arm,[]).append(x["stopMs"])
                continue
            exp=media[fx][0][x["frame"]]
            assert all(x[k]==v for k,v in exp.items() if k!="traceAnchors"), (rid,x["frame"])
            if kind=="trace": assert x["traceAnchors"]==exp["traceAnchors"]
            else: assert x["traceAnchors"]==[]
            assert x["passed"] and x["openBytes"]+x["indexBytes"]<=x["scanFileBytes"]<=x["fileBytes"]
            if arm=="packets": assert x["targetPayloadBytes"]==0
            else: assert x["targetPayloadBytes"]==x["copiedNativeSamples"]*4
            for q in x["pcm"]:
                checks+=1
                assert q["passed"]
                if q["peak"]:
                    assert q["lagIdentifiable"] and q["bestLag"]==0 and q["maxError"]<.0001
                else:
                    assert fx=="sparse" and x["frame"] in (91,14400) and q["bestLag"] is None and q["maxError"]==0
                    silent+=1
                if q["identical"]: identical+=1
                if q["rate"]==44100: assert q["identical"]
                error=max(error,q["maxError"])
            key=f'{fx}/{arm}/{x["frame"]}'
            if run.startswith("round"): measured.setdefault(key,[]).append(x)
            if kind=="trace":
                with Path(str(directory/(rid+".json"))+f'.{x["frame"]}.reads').open() as f:
                    ranges=[tuple(map(int,line.split())) for line in f]
                full,vid=video_reads(ranges,media[fx][1],x["openBytes"],x["indexBytes"])
                assert full==x["scanFileBytes"]
                if arm=="exact": assert vid==0
                traced[key]={"videoPayloadRead":vid,"indexBytes":x["indexBytes"],"openBytes":x["openBytes"],
                             "targetPayloadBytes":x["targetPayloadBytes"],"readsToReady":x["reads"]}
    metrics={}
    for key, rows in measured.items():
        assert len(rows)==3
        assert all(x["indexBytes"]==traced[key]["indexBytes"] for x in rows)
        metrics[key]={field:{"rounds":[x[field] for x in rows],"median":median(x[field] for x in rows)}
                      for field in ("indexMs","readyMs","indexBytes","fileBytes","reads","seeks")}
    assert len(metrics)==len(arms)*4 and len(cancelled)==len(arms)*2 and all(len(v)==3 for v in cancelled.values())
    return {"session":state["session"],"account":state["account"],"exe":state["exe"],"module":state["module"],
            "checks":checks,"silentChecks":silent,"identicalChecks":identical,"maxError":error,"timings":metrics,
            "readTrace":traced,"cancelMs":cancelled}

def main():
    if not __debug__:
        raise RuntimeError("Run with Python assertions enabled")
    ap=argparse.ArgumentParser()
    ap.add_argument("ffprobe",type=Path);ap.add_argument("fixtures",type=Path)
    ap.add_argument("sparse",type=Path);ap.add_argument("experiment",type=Path)
    a=ap.parse_args()
    media={}
    for fx,path in (("continuous",a.fixtures/"video-pcm.mkv"),("sparse",a.sparse)):
        pk,ai,vi=packet_map(a.ffprobe,path)
        media[fx]=({f:expected(pk,ai,f) for f in (0,30,90,91,14400,28650,28651,28770)},vi)
    result={"primary":suite(a.experiment/"formal",["packets","exact","buffer64"],media),
            "bufferControl":suite(a.experiment/"buffer-control",["packets","buffer32k"],media)}
    result["media"]={fx:{f:{k:v for k,v in row.items() if k!="traceAnchors"} for f,row in vals[0].items()} for fx,vals in media.items()}
    control=result["bufferControl"]["timings"]
    pairs={}
    for fx in ("continuous","sparse"):
        for frame in (14400,28770):
            before=control[f"{fx}/packets/{frame}"]; after=control[f"{fx}/buffer32k/{frame}"]
            faster=sum(x>y for x,y in zip(before["indexMs"]["rounds"],after["indexMs"]["rounds"]))
            pairs[f"{fx}/{frame}"]={"fasterPairs":faster,
                "medianTimeSavedPct":100*(1-after["indexMs"]["median"]/before["indexMs"]["median"]),
                "indexReadSavedPct":100*(1-after["indexBytes"]["median"]/before["indexBytes"]["median"])}
    result["decision"]={"bufferedIndexTrial":all(p["fasterPairs"]==3 and p["indexReadSavedPct"]>0 for p in pairs.values()),
        "scope":"standalone index and PCM-window experiment; real MLT preview integration remains to be tested",
        "pairedControl":pairs}
    dest=a.experiment/"decision.json"
    dest.write_text(json.dumps(result,indent=2)+"\n",encoding="utf-8")
    for group in ("primary","bufferControl"):
        s=result[group]
        print(group,s["checks"],"windows,",s["identicalChecks"],"identical,",s["silentChecks"],"silent")
        for k,row in s["timings"].items():
            print(k,round(row["indexMs"]["median"],2),row["indexBytes"]["median"],s["readTrace"][k]["videoPayloadRead"])
        print("cancellation medians ms:",{k:round(median(v),4) for k,v in s["cancelMs"].items()})
if __name__=="__main__":
    main()
