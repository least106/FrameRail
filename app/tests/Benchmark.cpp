#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#include "engine/Preview.h"
#include "media/Probe.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QProcess>
#include <QThread>
#include <cstdio>
using namespace cut;
namespace {
PreviewFrame waitFrame(Preview& preview,int at)
{
    QElapsedTimer timer;timer.start();while(timer.elapsed()<20000){auto f=preview.latest();require(f.error.isEmpty(),f.error);if(!f.image.isNull()&&f.position==at)return f;QCoreApplication::processEvents();QThread::msleep(2);}
    require(false,"真实性能检查定位超时。");return {};
}
quint64 cpuTicks(){FILETIME created{},exited{},kernel{},user{};require(GetProcessTimes(GetCurrentProcess(),&created,&exited,&kernel,&user),"无法读取进程 CPU 时间。");ULARGE_INTEGER k{},u{};k.LowPart=kernel.dwLowDateTime;k.HighPart=kernel.dwHighDateTime;u.LowPart=user.dwLowDateTime;u.HighPart=user.dwHighDateTime;return k.QuadPart+u.QuadPart;}
}
int main(int argc,char** argv)
{
    QApplication app(argc,argv);
    try {
        Runtime runtime;const auto args=app.arguments();require(args.size()==3,"用法：benchmark-tests <素材或工程> <结果.json>");
        Project p;QElapsedTimer probeTime;probeTime.start();
        if(args[1].endsWith(".json"))p=Project::load(args[1]);
        else{QProcess probe;probe.start(mediaTool("ffprobe"),{"-v","error","-show_streams","-show_format","-of","json",args[1]});require(probe.waitForFinished(15000)&&probe.exitCode()==0,"真实素材探测失败。");auto a=parseProbe(probe.readAllStandardOutput(),args[1]);p.assets.push_back(a);p.insert(a.id,{0},Track::Video,a.audioIndex());}
        const auto probeMs=probeTime.elapsed();p.validate();
        QJsonArray runs;
        for(bool half:{true,false}){
            Preview preview;QJsonArray seeks;preview.setGraph([p,half]{return projectGraph(p,half);},0,false);auto first=waitFrame(preview,0);
            const int length=p.length().value;
            for(int at:{length/4,length/2,std::max(0,length-60),length/3,0}){preview.transport(at,false);seeks.append(waitFrame(preview,at).requestMs);}
            const auto cpuStart=cpuTicks();QElapsedTimer elapsed;elapsed.start();preview.transport(0,true);
            quint64 serial=0;int observed=0,missed=0,repeats=0,last=-1;double firstArrival=-1,lastArrival=0;
            while(elapsed.elapsed()<6000){auto frame=preview.latest();require(frame.error.isEmpty(),frame.error);if(!frame.image.isNull()&&frame.serial!=serial){serial=frame.serial;++observed;const auto now=double(elapsed.nsecsElapsed())/1e6;if(firstArrival<0)firstArrival=now;lastArrival=now;if(last>=0){missed+=std::max(0,frame.position-last-1);if(last==frame.position)++repeats;}last=frame.position;}QCoreApplication::processEvents();QThread::msleep(2);}
            const double seconds=elapsed.elapsed()/1000.0,cpuSeconds=(cpuTicks()-cpuStart)/10000000.0;
            PROCESS_MEMORY_COUNTERS memory{};memory.cb=sizeof(memory);GetProcessMemoryInfo(GetCurrentProcess(),&memory,sizeof(memory));
            runs.append(QJsonObject{{"preview",half?"960x540":"1920x1080"},{"firstFrameMs",first.requestMs},{"seekMs",seeks},
                {"playSeconds",seconds},{"observedFrames",observed},{"positionGaps",missed},{"repeatedPositions",repeats},
                {"observedFps",lastArrival>firstArrival?(observed-1)*1000/(lastArrival-firstArrival):0},
                {"cpuSeconds",cpuSeconds},{"workingSetMiB",double(memory.WorkingSetSize)/(1024*1024)}});
            preview.shutdown();
        }
        QJsonObject result{{"inputFrames",p.length().value},{"probeOrLoadMs",probeMs},{"runs",runs},
            {"cacheCondition","OS cache uncontrolled; single process; warmed by prior tests; retained video graph for paused seeks, fresh graph on playback start"},
            {"measurementEnd","MLT frame-show callback / test polling, not monitor scanout or audio device loopback"},
            {"hardwareDecode",false},{"profile","1080p30 SDR BT709"}};
        QFile file(args[2]);require(file.open(QIODevice::WriteOnly),"无法写入性能记录。");file.write(QJsonDocument(result).toJson());std::printf("PASS: benchmark saved\n");return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"FAIL: %s\n",e.what());return 1;}
}
