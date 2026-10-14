#pragma once
#include "model/Project.h"
#include "ProcessJob.h"
#include "ExportTrace.h"
#include <QObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>
#include <memory>
#include <optional>
namespace cut {
int renderProject(const QStringList& arguments);
class Export final:public QObject {
    Q_OBJECT
public:
    explicit Export(QObject* parent=nullptr);
    ~Export() override;
    // The optional override is a bounded benchmark experiment, not an editor setting.
    void start(const Project& project,const QString& target,Range range,const QString& codec,
               std::optional<int> experimentalH264Threads = std::nullopt,
               std::optional<NvencSettings> h264NvencSettings = std::nullopt);
    void cancel();
    bool running() const { return busy_; }
    QString diagnosticPath() const { return trace_?trace_->path():QString(); }
    QString diagnosticWarning() const { return trace_?trace_->warning():QString(); }
signals:
    void progress(int percent);
    void stageChanged(QString text);
    void done(QString target,QString error);
private:
    void finish();
    void readOutput(bool notify = true);
    void beginCleanup(const QString& result);
    QProcess process_;
    QTimer cleanup_;
    std::unique_ptr<QTemporaryDir> temporary_;
    std::unique_ptr<ProcessJob> job_;
    std::unique_ptr<ExportTrace> trace_;
    QString finalStatus_;
    bool retained_=false;
    QString target_, staged_, finalError_;
    QByteArray output_, errors_;
    bool cancelled_=false, busy_=false;
};
}
