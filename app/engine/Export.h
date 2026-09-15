#pragma once
#include "model/Project.h"
#include "ProcessJob.h"
#include <QObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>
#include <memory>
namespace cut {
int renderProject(const QStringList& arguments);
class Export final:public QObject {
    Q_OBJECT
public:
    explicit Export(QObject* parent=nullptr);
    ~Export() override;
    void start(const Project& project,const QString& target,Range range,const QString& codec);
    void cancel();
    bool running() const { return busy_; }
signals:
    void progress(int percent);
    void done(QString target,QString error);
private:
    void finish();
    QProcess process_;
    QTimer cleanup_;
    std::unique_ptr<QTemporaryDir> temporary_;
    std::unique_ptr<ProcessJob> job_;
    QString target_, staged_, finalError_;
    QByteArray output_, errors_;
    bool cancelled_=false, busy_=false;
};
}
