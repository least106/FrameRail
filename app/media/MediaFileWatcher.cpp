#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "MediaFileWatcher.h"
#include "WindowsPath.h"
#include <QDir>
#include <QFileInfo>
#include <QWinEventNotifier>
#include <windows.h>
#include <array>
#include <cstddef>
#include <utility>

namespace cut {
struct MediaFileWatcher::Directory {
    MediaFileWatcher& owner;
    HANDLE directory = INVALID_HANDLE_VALUE;
    OVERLAPPED request{};
    QWinEventNotifier notifier;
    // Windows queues directory records until the next read. On overflow we recheck all visible media.
    alignas(DWORD) std::array<unsigned char,8192> buffer{};
    QString parentPath;
    QSet<QString> names;
    bool pending = false;

    explicit Directory(MediaFileWatcher& watcher) : owner(watcher) {}
    ~Directory()
    {
        notifier.setEnabled(false);
        if (pending) {
            CancelIoEx(directory,&request);
            DWORD ignored = 0;
            GetOverlappedResult(directory,&request,&ignored,TRUE);
        }
        if (directory != INVALID_HANDLE_VALUE) CloseHandle(directory);
        if (request.hEvent) CloseHandle(request.hEvent);
    }

    bool read()
    {
        const HANDLE event = request.hEvent;
        request = {};
        request.hEvent = event;
        ResetEvent(event);
        constexpr DWORD flags = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME
            | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_ATTRIBUTES;
        pending = ReadDirectoryChangesW(directory,buffer.data(),DWORD(buffer.size()),FALSE,flags,
                                        nullptr,&request,nullptr) != FALSE;
        return pending;
    }

    bool open(const QString& path)
    {
        parentPath = path;
        const auto native = windowsAbsolutePath(path);
        directory = CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()),FILE_LIST_DIRECTORY,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
                                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,nullptr);
        if (directory == INVALID_HANDLE_VALUE) return false;
        request.hEvent = CreateEventW(nullptr,TRUE,FALSE,nullptr);
        if (!request.hEvent || !read()) return false;
        notifier.setHandle(request.hEvent);
        QObject::connect(&notifier,&QWinEventNotifier::activated,&notifier,[this]{
            if (auto changedPath = takeChange()) emit owner.changed(*changedPath);
        });
        notifier.setEnabled(true);
        return true;
    }

    std::optional<QString> relevant(DWORD count) const
    {
        constexpr auto header = offsetof(FILE_NOTIFY_INFORMATION,FileName);
        for (size_t pos=0; pos+header<=count;) {
            const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer.data()+pos);
            const auto remaining = count-pos;
            if (info->FileNameLength>remaining-header || info->FileNameLength%sizeof(wchar_t)) return QString();
            const auto name = QString::fromWCharArray(info->FileName,info->FileNameLength/sizeof(wchar_t));
            if (names.contains(name.toCaseFolded())) return QDir(parentPath).filePath(name);
            if (!info->NextEntryOffset) return std::nullopt;
            if (info->NextEntryOffset<header || info->NextEntryOffset>remaining || info->NextEntryOffset%alignof(DWORD)) return QString();
            pos += info->NextEntryOffset;
        }
        return QString();
    }

    std::optional<QString> takeChange()
    {
        if (!pending) return QString();
        DWORD count = 0;
        const BOOL success = GetOverlappedResult(directory,&request,&count,FALSE);
        const DWORD error = success ? ERROR_SUCCESS : GetLastError();
        if (error == ERROR_IO_INCOMPLETE) return std::nullopt;
        pending = false;
        auto change = error != ERROR_SUCCESS || !count ? std::optional<QString>(QString()) : relevant(count);
        if ((error != ERROR_SUCCESS && error != ERROR_NOTIFY_ENUM_DIR) || !read()) {
            notifier.setEnabled(false);
            return change.value_or(QString());
        }
        return change;
    }
};

MediaFileWatcher::MediaFileWatcher(QObject* parent) : QObject(parent) {}
MediaFileWatcher::~MediaFileWatcher() = default;

std::optional<QString> MediaFileWatcher::pendingChange()
{
    for (const auto& [key, watch] : directories_) {
        // An unrelated completion can precede the source write in the next kernel batch.
        while (watch->pending && WaitForSingleObject(watch->request.hEvent,0) == WAIT_OBJECT_0)
            if (auto path = watch->takeChange()) return path;
        if (!watch->pending) return QString();
    }
    return std::nullopt;
}

bool MediaFileWatcher::setPaths(const QSet<QString>& paths)
{
    bool allParents = true;
    std::map<QString,QSet<QString>> wanted;
    for (const auto& path : paths) {
        QFileInfo file(path);
        QString parent = file.absolutePath(), name = file.fileName();
        // A missing directory is followed from its closest accessible ancestor until it appears.
        for (;;) {
            const auto key = parent.toCaseFolded();
            auto& watch = directories_[key];
            if (!watch || !watch->pending) {
                watch = std::make_unique<Directory>(*this);
                if (!watch->open(parent)) watch.reset();
            }
            if (watch) {
                wanted[key].insert(name.toCaseFolded());
                break;
            }
            allParents = false;
            const QFileInfo ancestor(parent);
            if (ancestor.absolutePath() == parent || ancestor.fileName().isEmpty()) break;
            name = ancestor.fileName();
            parent = ancestor.absolutePath();
        }
    }
    for (auto it = directories_.begin(); it != directories_.end();) {
        auto names = wanted.find(it->first);
        if (names == wanted.end()) it = directories_.erase(it);
        else {
            it->second->names = std::move(names->second);
            ++it;
        }
    }
    return allParents;
}
}
