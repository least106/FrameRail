#pragma once
#include "model/Project.h"
#include <QObject>
#include <QProcess>
#include <QFutureWatcher>
#include <QTimer>
#include <atomic>
#include <memory>
namespace cut {
QString mediaTool(const QString& name);
Asset parseProbe(const QByteArray& json, const QString& path);
// Each job owns its child process. QProcess signals keep probing off the UI's
// blocking path; destroying the owner cancels only its own process.
class Probe final : public QObject {
    Q_OBJECT
public:
    explicit Probe(QString path, QObject* parent = nullptr);
    ~Probe() override;
    enum class Purpose { Inspect, Relocate };
    void start(Purpose purpose = Purpose::Inspect);
    void cancel();
    QJsonObject timing()const{return startedNs_?QJsonObject{{"beginNs",startedNs_},{"endNs",readyNs_}}:QJsonObject{};}
    bool running()const{return imageJob_?imageJob_->running:process_.state()!=QProcess::NotRunning;}
signals:
    void ready(cut::Asset asset);
    void failed(QString error);
private:
    struct ImageJob {
        std::atomic_bool cancelled=false;
        bool running=true; // Updated on the owning thread after the worker exits.
        Asset asset;
        QString error;
    };
    QFutureWatcher<void> imageFinished_;
    std::shared_ptr<ImageJob> imageJob_;
    QString path_;
    QProcess process_;
    QTimer deadline_;
    bool cancelled_ = false;
    qint64 startedNs_=0,readyNs_=0;
    QString cancelReason_ = "素材探测已取消。";
};
}
