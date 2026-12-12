#pragma once

#include <QObject>
#include <QSet>
#include <QString>
#include <map>
#include <memory>
#include <optional>

namespace cut {
// Observe writes and renames by filename even when a replacement retains its timestamps.
class MediaFileWatcher final : public QObject {
    Q_OBJECT
public:
    explicit MediaFileWatcher(QObject* parent = nullptr);
    ~MediaFileWatcher() override;
    // False if an immediate parent could not be watched; preview can still follow an ancestor.
    bool setPaths(const QSet<QString>& paths);
    // Inspect queued Windows changes without waiting for the GUI event loop.
    // An engaged empty path means the directory overflowed or its watch was lost.
    std::optional<QString> pendingChange();
signals:
    void changed(QString path);
private:
    struct Directory;
    std::map<QString,std::unique_ptr<Directory>> directories_;
};
}
