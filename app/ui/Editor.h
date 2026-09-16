#pragma once
#include "engine/Preview.h"
#include "engine/Export.h"
#include "media/Probe.h"
#include "Timeline.h"
#include <QMainWindow>
#include <QPointer>
#include <QListWidget>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QLabel>
#include <QProgressBar>
#include <QTabWidget>
#include <QPushButton>

namespace cut {
class VideoSurface final:public QWidget {
    Q_OBJECT
public:
    explicit VideoSurface(QWidget* parent=nullptr);
    void frame(const QImage& image,int position=-1){image_=image;position_=position;pending_.clear();update();}
    void pending(const QString& text){pending_=text;update();}
    void clear(const QString& message){image_={};position_=-1;pending_.clear();emptyMessage_=message;update();}
    bool updating()const{return !pending_.isEmpty();}
signals:
    void presented(int position,bool hasImage);
protected:void paintEvent(QPaintEvent*)override;
private:QImage image_;int position_=-1;QString pending_;QString emptyMessage_="导入素材并拖到时间线\n\n节目监视器显示编辑后的结果";
};
class AssetList final:public QListWidget {
public:using QListWidget::QListWidget;
protected:void startDrag(Qt::DropActions)override;
};
class Editor final:public QMainWindow {
    Q_OBJECT
public:
    explicit Editor(QWidget* parent=nullptr);
    void importFiles(const QStringList& paths,bool arrange=false);
    void openProject(const QString& path);
    void relocateAsset(const AssetId& id,const QString& path);
    bool importing()const{return probe_||!pendingImports_.isEmpty();}
    const Project& project()const{return history_.project;}
    quint64 graphBuildCount()const{return preview_.graphBuildCount();}
    void automatedCheck(const QString& directory,bool real=false);
protected:
    void closeEvent(QCloseEvent*)override;
    void dragEnterEvent(QDragEnterEvent*)override;
    void dropEvent(QDropEvent*)override;
private:
    void command(const std::function<void(Project&)>& fn);
    void changed(const Project& before);
    void monitorMode(bool source);
    void markerRange(int edge);
    void insertAsset(bool audioOnly);
    void refresh(bool rebuild=true);
    void rebuild();
    void stopPreview(const QString& message);
    void tick();
    void seek(int frame);
    void nextImport();
    void cancelImports();
    void selectAsset(AssetList* list);
    void syncMarkerControls();
    void syncAssetDetails();
    void selectClip(QUuid id,int track);
    void syncTrack();
    void save(bool as=false);
    bool canDiscard();
    void report(const QString& message);
    void applyEffect(EffectKind kind);
    History history_;
    Preview preview_;
    Export export_;
    QTimer timer_;
    QPointer<Probe> probe_;
    QStringList pendingImports_;
    bool arrange_=false,playing_=false,source_=false,closing_=false,dirty_=false,half_=true;
    bool previewAvailable_=false;
    int position_=0;
    int programPosition_=0;
    QHash<AssetId,int> sourcePositions_;
    quint64 frameSerial_=0;
    AssetId currentAsset_;
    QHash<AssetId,int> selectedAudio_;
    QString projectFile_;
    AssetList *assets_=nullptr,*audioAssets_=nullptr;
    QTabWidget* assetTabs_=nullptr;
    QPushButton *addMarker_=nullptr,*rangeFromMarkers_=nullptr;
    QLabel* markerHelp_=nullptr;
    Timeline* timeline_=nullptr;
    VideoSurface* monitor_=nullptr;
    QLabel *monitorTitle_=nullptr,*positionLabel_=nullptr,*rangeLabel_=nullptr,*details_=nullptr,*notice_=nullptr;
    QComboBox *audio_=nullptr,*target_=nullptr,*codec_=nullptr,*audioTarget_=nullptr,*placement_=nullptr;
    QCheckBox *onlyClip_=nullptr,*mute_=nullptr,*solo_=nullptr,*lock_=nullptr,*rangeExport_=nullptr;
    QDoubleSpinBox *first_=nullptr,*last_=nullptr,*crop_=nullptr,*trackGain_=nullptr,*clipGain_=nullptr;
    QProgressBar* progress_=nullptr;
};
}
