#pragma once
#include "Graph.h"
#include <QObject>
#include <QImage>
#include <atomic>
#include <mutex>
#include <thread>

namespace cut {
struct CaptureRequest {
    Project project;
    std::optional<Asset> source;
    Frame frame;
    QString label;
    quint64 projectEpoch=0;
};
QImage captureImage(const CaptureRequest& request);
// One immutable request, independent graph and PNG transaction per worker.
class FrameCapture final:public QObject {
    Q_OBJECT
public:
    explicit FrameCapture(QObject* parent=nullptr):QObject(parent){}
    ~FrameCapture() override;
    void start(CaptureRequest request,const QString& requestedFile);
    void cancel();
    bool running()const{return running_.load();}
signals:
    void done(QString path,QString error,QString label,int frame,double milliseconds,quint64 projectEpoch);
private:
    std::thread worker_;
    std::atomic_bool running_=false,cancelled_=false;
    std::mutex commitMutex_;
};
}
