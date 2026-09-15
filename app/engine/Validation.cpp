#include "Validation.h"
#include "Graph.h"
#include <QFileInfo>
#include <QProcess>
#include <limits>

namespace cut {
int validationTimeoutMs(Frame exportedFrames)
{
    require(exportedFrames.value > 0, "验证范围不能为空。");
    // Allow four times the exported duration plus five minutes of startup/I/O
    // slack for each full scan. Use project time, never source nominal fps.
    const qint64 durationMs = (frameTime(exportedFrames).ticks + 89) / 90;
    const qint64 budget = 300000 + 4 * durationMs;
    require(budget <= std::numeric_limits<int>::max(), "导出验证时间预算超出支持范围。");
    return static_cast<int>(budget);
}

QByteArray runValidationProcess(const QString& tool, const QStringList& arguments, int timeoutMs)
{
    require(timeoutMs > 0, "导出验证时间预算无效。");
    QProcess process;
    process.start(tool, arguments);
    require(process.waitForStarted(5000), "导出检查进程无法启动：" + process.errorString());
    if (process.state() != QProcess::NotRunning && !process.waitForFinished(timeoutMs)) {
        const bool timedOut = process.error() == QProcess::Timedout;
        const auto reason = process.errorString();
        process.kill();
        if (process.state() != QProcess::NotRunning)
            require(process.waitForFinished(-1), "停止导出检查进程失败：" + process.errorString());
        if (timedOut) {
            throw ValidationTimeout(QString("%1 验证超过片长对应的 %2 毫秒预算，输出尚未验证。")
                .arg(QFileInfo(tool).fileName()).arg(timeoutMs).toUtf8().constData());
        }
        require(false, "等待导出检查进程失败：" + reason);
    }
    require(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
            "导出检查失败：" + QString::fromUtf8(process.readAllStandardError()));
    return process.readAllStandardOutput();
}
}
