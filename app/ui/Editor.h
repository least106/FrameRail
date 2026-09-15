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

namespace cut {
class VideoSurface final:public QWidget {
public:
    explicit VideoSurface(QWidget* parent=nullptr);
    void frame(const QImage& image){image_=image;update();}
protected:void paintEvent(QPaintEvent*)override;
private:QImage image_;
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
    bool importing()const{return probe_||!pendingImports_.isEmpty();}
    const Project& project()const{return history_.project;}
    void automatedCheck(const QString& directory,bool real=false);
protected:
    void closeEvent(QCloseEvent*)override;
    void dragEnterEvent(QDragEnterEvent*)override;
    void dropEvent(QDropEvent*)override;
private:
    void command(const std::function<void(Project&)>& fn);
    void refresh(bool rebuild=true);
    void rebuild();
    void tick();
    void seek(int frame);
    void nextImport();
    void cancelImports();
    void selectAsset();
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
    int position_=0;
    quint64 frameSerial_=0;
    AssetId currentAsset_;
    QHash<AssetId,int> selectedAudio_;
    QString projectFile_;
    AssetList* assets_=nullptr;
    Timeline* timeline_=nullptr;
    VideoSurface* monitor_=nullptr;
    QLabel *monitorTitle_=nullptr,*positionLabel_=nullptr,*rangeLabel_=nullptr,*details_=nullptr,*notice_=nullptr;
    QComboBox *audio_=nullptr,*target_=nullptr,*codec_=nullptr;
    QCheckBox *onlyClip_=nullptr,*mute_=nullptr,*solo_=nullptr,*lock_=nullptr,*rangeExport_=nullptr;
    QDoubleSpinBox *first_=nullptr,*last_=nullptr,*crop_=nullptr,*trackGain_=nullptr,*clipGain_=nullptr;
    QProgressBar* progress_=nullptr;
};
}
