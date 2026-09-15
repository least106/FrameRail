#pragma once
#include "model/Project.h"
#include <QObject>
#include <QProcess>
#include <QTimer>
namespace cut {
QString mediaTool(const QString& name);
Asset parseProbe(const QByteArray& json, const QString& path);
// Each job owns its child process. QProcess signals keep probing off the UI's
// blocking path; destroying the owner cancels only its own process.
class Probe final : public QObject {
    Q_OBJECT
public:
    explicit Probe(QString path, QObject* parent = nullptr);
    void start();
    void cancel();
    bool running()const{return process_.state()!=QProcess::NotRunning;}
signals:
    void ready(cut::Asset asset);
    void failed(QString error);
private:
    QString path_;
    QProcess process_;
    QTimer deadline_;
    bool cancelled_ = false;
    QString cancelReason_ = "素材探测已取消。";
};
}
