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
// Validates MP4 presentation boundaries without treating reorder DTS as presentation time.
QJsonObject exportMp4TimingEvidence(const QJsonObject& probe, const QJsonArray& headPackets,
                                   const QJsonArray& tailPackets, Frame expectedFrames);
struct ExportInputs;
class Export final:public QObject {
    Q_OBJECT
public:
    explicit Export(QObject* parent=nullptr);
    ~Export() override;
    // Product quality and the bounded benchmark overrides are mutually exclusive.
    void start(const Project& project,const QString& target,Range range,const QString& codec,
               std::optional<int> experimentalH264Threads = std::nullopt,
               std::optional<NvencSettings> h264NvencSettings = std::nullopt,
               std::optional<H264Quality> quality = std::nullopt,
               ExportContainer container = ExportContainer::Mkv);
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
    void commitValidated();
    void stop(const std::optional<QString>& changedPath);
    void readOutput(bool notify = true);
    void readErrors();
    void beginCleanup(const QString& result);
    QProcess process_;
    QTimer cleanup_;
    std::unique_ptr<QTemporaryDir> temporary_;
    std::unique_ptr<ProcessJob> job_;
    std::unique_ptr<ExportTrace> trace_;
    std::unique_ptr<ExportInputs> inputs_;
    QString finalStatus_;
    bool retained_=false;
    QString target_, staged_, finalError_;
    QByteArray output_, errors_;
    bool cancelled_=false, busy_=false;
};
}
