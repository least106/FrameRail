#pragma once
#include "engine/Preview.h"
#include "engine/Export.h"
#include "engine/FrameCapture.h"
#include "media/Probe.h"
#include "Timeline.h"
#include "AssetList.h"
#include <QMainWindow>
#include "media/MediaFileWatcher.h"
#include <QSet>
#include <QPointer>
#include <QListWidget>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QLabel>
#include <QProgressBar>
#include <QTabWidget>
#include <QPushButton>
#include <QToolButton>
#include <QDialog>
#include <QStackedWidget>
#include <QLineEdit>

namespace cut {
class VideoSurface final:public QWidget {
    Q_OBJECT
public:
    enum class DisplayMode { Original, MatchPng, Split };
    explicit VideoSurface(QWidget* parent=nullptr);
    void setDisplayMode(DisplayMode mode);
    void frame(const QImage& image,int position=-1,quint64 version=0,quint64 serial=0){matched_={};image_=image;position_=position;version_=version;serial_=serial;targetAwaitingPaint_|=!pending_.isEmpty();pending_.clear();update();}
    void pending(const QString& text){pending_=text;update();}
    void clear(const QString& message){matched_={};image_={};version_=serial_=presentedSerial_=0;position_=presentedPosition_=-1;targetAwaitingPaint_=false;pending_.clear();emptyMessage_=message;update();}
    bool updating()const{return !pending_.isEmpty()||targetAwaitingPaint_;}
    bool awaitingPaint(quint64 version)const{return version_==version && serial_!=presentedSerial_;}
    int presentedPosition()const{return presentedPosition_;}
    QSize frameSize()const{return image_.size();}
    QImage frameImage()const{return image_;}
signals:
    void presented(int position,bool hasImage);
    void framePresented(int position,quint64 version,quint64 serial);
protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
private:
    QRect pictureRect() const;
    void moveDivider(qreal x);
    DisplayMode displayMode_ = DisplayMode::Original;
    qreal split_ = 0.5;
    bool draggingDivider_ = false;
    QImage matched_;
    QImage image_;quint64 version_=0,serial_=0,presentedSerial_=0;int position_=-1,presentedPosition_=-1;bool targetAwaitingPaint_=false;QString pending_;QString emptyMessage_="导入素材并拖到时间线\n\n节目监视器显示编辑后的结果";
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
    quint64 previewRequestVersion()const{return preview_.requestVersion();}
    void beginPublicationTrace(){preview_.beginPublicationTrace();}
    std::vector<FrameStamp> endPublicationTrace(){return preview_.endPublicationTrace();}
    QJsonObject previewTiming()const{return lastPreviewTiming_.json();}
    QJsonObject importTiming()const{return lastImportTiming_;}
    void automatedCheck(const QString& directory,bool real=false);
    void captureCurrentFrame(const QString& requestedFile = {});
    bool capturing()const{return capture_.running();}
signals:
    void frameTaken(int position,quint64 version,quint64 serial);
    void frameCaptured(QString path,QString error,QString label,int frame,double milliseconds);
protected:
    void closeEvent(QCloseEvent*)override;
    void dragEnterEvent(QDragEnterEvent*)override;
    void dropEvent(QDropEvent*)override;
private:
    bool applyEdit(const std::function<void(Project&)>& edit);
    void command(const std::function<void(Project&)>& fn);
    void changed(const Project& before);
    void monitorMode(bool source);
    void pickRange(Range span,bool persist=false);
    void clearRangeSelection();
    void connectDirectEditing();
    void showExport(std::optional<Range> span = {});
    void showRangeMenu(QUuid id,int start,int end,QPoint at);
    void showMarkerMenu(QUuid id,QPoint at);
    void showClipMenu(QUuid id,int frame,QPoint at);
    void showTrackMenu(int track,QPoint at);
    void splitAtMarker(QUuid id);
    void insertAsset(bool audioOnly);
    void placeAsset(AssetId id, Frame at, std::optional<Track> target);
    void refresh(bool rebuild=true);
    void rebuild();
    void watchPreviewMedia();
    void stopPreview(const QString& message);
    void tick();
    void takePreviewFrame();
    void seek(int frame);
    void nextImport();
    void recordImportFailure(const QString& path,const QString& reason);
    void cancelImports();
    void selectAsset(AssetList* list);
    void syncSelectionControls();
    void changeRangeTarget();
    void syncAssetDetails();
    bool sourceIsImage()const;
    void syncSourceTransport();
    void selectClip(QUuid id,int track);
    void syncTrack();
    void syncTrackList();
    QTimer noticeTimer_;
    void save(bool as=false);
    bool canDiscard();
    void report(const QString& message,bool persistent=false);
    void applyEffect(EffectKind kind);
    void activateSavedRange(const SavedRangeId& id);
    void syncSavedRanges();

    void syncCapture();
    void cancelProjectTasks();
    void replaceProject(Project project,const QString& file,bool legacy);
    History history_;
    Preview preview_{false, Preview::Delivery::Ordered};
    Export export_;
    FrameCapture capture_;
    QTimer timer_;
    MediaFileWatcher mediaWatcher_;
    QTimer mediaChangeTimer_;
    QPointer<Probe> probe_;
    QStringList pendingImports_;
    QStringList importErrors_;
    int importFailures_=0;
    bool arrange_=false,playing_=false,source_=false,closing_=false,dirty_=false,half_=true;
    bool previewAvailable_=false;
    int position_=0;
    int programPosition_=0;
    QHash<AssetId,int> sourcePositions_;
    quint64 frameSerial_=0;
    PreviewTiming lastPreviewTiming_;
    QJsonObject lastImportTiming_;
    AssetId currentAsset_;
    QHash<AssetId,int> selectedAudio_;
    QHash<AssetId,QPointer<Probe>> relocationJobs_;
    QString projectFile_;
    bool saveAsRequired_=false;
    AssetList *assets_=nullptr,*audioAssets_=nullptr,*imageAssets_=nullptr;
    QTabWidget* assetTabs_=nullptr;
    QAction *linkAction_=nullptr,*selectAction_=nullptr;
    RangeTarget rangeTarget_;
    std::vector<Track> effectTracks_{Track::Video};
    std::vector<QAction*> effectTrackActions_;
    std::vector<Track> liveTrackIds_;
    std::vector<bool> trackVideoTypes_; // Ordered types determine labels and available controls.
    SavedRangeId activeSavedRange_;
    QComboBox* effectChoice_=nullptr;
    QStackedWidget* effectPages_=nullptr;
    QDoubleSpinBox *rangeStart_=nullptr,*rangeEnd_=nullptr,*volumeFirst_=nullptr,*volumeLast_=nullptr;
    QToolButton *zoomAnimation_=nullptr,*volumeAnimation_=nullptr;
    QDialog* exportDialog_=nullptr;
    std::optional<Range> exportRange_;
    QLabel *exportSummary_=nullptr,*exportNotice_=nullptr;
    QLineEdit* exportPath_=nullptr;
    QComboBox *quality_=nullptr,*format_=nullptr;
    QHash<QString,H264Quality> exportQualities_;
    quint64 projectEpoch_=0,exportEpoch_=0;
    QPushButton* exportStart_=nullptr;
    QString captureDirectory_;
    QPushButton* captureButton_=nullptr;
    QPushButton *previousFrame_=nullptr,*playPause_=nullptr,*nextFrame_=nullptr;
    QLabel *imageDurationLabel_=nullptr;
    QDoubleSpinBox* imageDuration_=nullptr;
    QToolButton* effectTargets_=nullptr;
    Timeline* timeline_=nullptr;
    VideoSurface* monitor_=nullptr;
    QLabel *monitorTitle_=nullptr,*positionLabel_=nullptr,*rangeLabel_=nullptr,*details_=nullptr,*notice_=nullptr;
    QComboBox *audio_=nullptr,*target_=nullptr,*scope_=nullptr,*codec_=nullptr,*audioTarget_=nullptr,*placement_=nullptr;
    QCheckBox *rangeExport_=nullptr;
    QDoubleSpinBox *first_=nullptr,*last_=nullptr,*crop_=nullptr,*trackGain_=nullptr,*clipGain_=nullptr;
    QProgressBar* progress_=nullptr;
};
}
