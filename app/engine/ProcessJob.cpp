#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "ProcessJob.h"
#include "Graph.h"
#include <QThread>
namespace cut {
ProcessJob::ProcessJob()
{
    handle_=CreateJobObjectW(nullptr,nullptr);
    if(!handle_)throw std::runtime_error("无法创建导出进程任务对象。");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if(!SetInformationJobObject(handle_,JobObjectExtendedLimitInformation,&limits,sizeof(limits))){CloseHandle(handle_);handle_=nullptr;require(false,"无法设置导出进程清理策略。");}
}
ProcessJob::~ProcessJob(){if(handle_)CloseHandle(handle_);}
void ProcessJob::terminate()
{
    require(TerminateJobObject(handle_,1)!=FALSE,"无法终止导出进程任务。");
}
bool ProcessJob::active() const
{
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
    require(QueryInformationJobObject(handle_,JobObjectBasicAccountingInformation,&info,sizeof(info),nullptr)!=FALSE,
            "无法查询导出进程退出状态。");
    return info.ActiveProcesses!=0;
}
void ProcessJob::waitForFinished() const
{
    // Called only after termination, during synchronous owner teardown.
    // Normal editor cancellation uses the nonblocking cleanup timer instead.
    while(active())QThread::msleep(5);
}
void ProcessJob::attach(qint64 pid)
{
    const auto process=OpenProcess(PROCESS_SET_QUOTA|PROCESS_TERMINATE,FALSE,static_cast<DWORD>(pid));
    if(!process)throw std::runtime_error("无法获取导出子进程句柄。");
    const bool assigned=AssignProcessToJobObject(handle_,process)!=FALSE;CloseHandle(process);
    require(assigned,"无法隔离导出子进程，已取消启动。");
}
}
