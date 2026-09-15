#pragma once
#include <QtGlobal>
namespace cut {
// Windows job owns only this export worker and the validators it starts.
class ProcessJob {
public:
    ProcessJob();
    ~ProcessJob();
    void attach(qint64 processId);
    void terminate();
    bool active() const;
    void waitForFinished() const;
    ProcessJob(const ProcessJob&)=delete;
    ProcessJob& operator=(const ProcessJob&)=delete;
private:void* handle_=nullptr;
};
}
