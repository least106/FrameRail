#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QtGlobal>
#include <chrono>

namespace cut {
// Opt-in monotonic timestamps. No I/O or system-policy query on the paint path.
inline bool previewTimingEnabled() { static const bool enabled=qEnvironmentVariable("LOCALCUT_PREVIEW_TIMING")=="1";return enabled; }
inline qint64 previewClockNs() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
struct PreviewTiming {
    qint64 request=0,worker=0,stopped=0,graphBegin=0,graphEnd=0,consumerReady=0;
    qint64 frameRequest=0,frameReady=0,imageBegin=0,imageEnd=0,copyEnd=0,published=0,uiTaken=0;
    QJsonArray producers;
    QJsonObject json() const {
        if(!request)return {};
        return {{"clock","steady_clock/QPC nanoseconds; nested intervals must not be summed"},
            {"requestNs",request},{"workerNs",worker},{"stoppedNs",stopped},
            {"graphBeginNs",graphBegin},{"graphEndNs",graphEnd},{"consumerReadyNs",consumerReady},
            {"frameRequestNs",frameRequest},{"frameReadyNs",frameReady},{"imageBeginNs",imageBegin},
            {"imageEndNs",imageEnd},{"copyEndNs",copyEnd},{"publishedNs",published},{"uiTakenNs",uiTaken},
            {"producerConstruction",producers}};
    }
};
}
