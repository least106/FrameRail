#pragma once
#include <QListWidget>
namespace cut {
enum AssetRole { ContextRole=Qt::UserRole+1, PathRole, InstanceRole };
class AssetList final:public QListWidget {
public:explicit AssetList(QWidget* parent=nullptr);
protected:void startDrag(Qt::DropActions)override;
};
}
