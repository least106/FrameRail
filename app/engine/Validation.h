#pragma once
#include "model/Project.h"
#include <QStringList>
#include <stdexcept>

namespace cut {
// This worker exit code means the encoded file exists but validation timed out.
inline constexpr int validationTimeoutExitCode = 3;
class ValidationTimeout final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

int validationTimeoutMs(Frame exportedFrames);
QByteArray runValidationProcess(const QString& tool, const QStringList& arguments, int timeoutMs);
}
