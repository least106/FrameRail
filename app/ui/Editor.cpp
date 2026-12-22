#include "Editor.h"
#include "media/StillImage.h"
#include <QColorSpace>
#include <QColorTransform>
#include <QMouseEvent>
#include "ThemeUpdates.h"
#include "CheckBox.h"
#include "NumberBox.h"
#include <QScrollArea>
#include "ComboBox.h"
#include "ToolIcons.h"
#include "HoverTip.h"
#include "model/AssetLabels.h"
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QDockWidget>
#include <QDrag>
#include <QFileDialog>
#include <QFormLayout>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QSplitter>
#include <QStatusBar>
#include <QToolBar>
#include <QVBoxLayout>
#include <QFileInfo>
#include <QDir>
#include <QJsonDocument>
#include <QFile>
#include <QInputDialog>
#include <QToolButton>
#include <QSettings>
#include <QRegularExpression>
#include <algorithm>

namespace cut {
VideoSurface::VideoSurface(QWidget* parent):QWidget(parent){setMinimumSize(240,135);setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);}
void VideoSurface::setDisplayMode(DisplayMode mode)
{
    if (displayMode_ == mode) return;
    draggingDivider_ = false;
    displayMode_ = mode;
    if (mode == DisplayMode::Original) matched_ = {};
    if (mode == DisplayMode::Split) setCursor(Qt::SplitHCursor);
    else unsetCursor();
    update();
}

QRect VideoSurface::pictureRect() const
{
    if (image_.isNull()) return {};
    const QSize fit = image_.size().scaled(size(),Qt::KeepAspectRatio);
    return {(width()-fit.width())/2,(height()-fit.height())/2,fit.width(),fit.height()};
}

void VideoSurface::moveDivider(qreal x)
{
    const QRect area = pictureRect();
    if (area.width() < 2) return;
    split_ = std::clamp((x-area.x())/area.width(),0.0,1.0);
    update();
}

void VideoSurface::mousePressEvent(QMouseEvent* event)
{
    draggingDivider_ = displayMode_ == DisplayMode::Split && event->button() == Qt::LeftButton
        && pictureRect().contains(event->pos());
    if (draggingDivider_) {
        moveDivider(event->position().x());
        return;
    }
    QWidget::mousePressEvent(event);
}

void VideoSurface::mouseMoveEvent(QMouseEvent* event)
{
    if (draggingDivider_ && event->buttons().testFlag(Qt::LeftButton)) {
        moveDivider(event->position().x());
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void VideoSurface::mouseReleaseEvent(QMouseEvent* event)
{
    if (draggingDivider_ && event->button() == Qt::LeftButton) {
        draggingDivider_ = false;
        moveDivider(event->position().x());
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void VideoSurface::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (displayMode_ == DisplayMode::Split && event->button() == Qt::LeftButton
        && pictureRect().contains(event->pos())) {
        draggingDivider_ = false;
        split_ = 0.5;
        update();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void VideoSurface::paintEvent(QPaintEvent*)
{
    QPainter p(this);p.fillRect(rect(),QColor("#080b10"));
    if(image_.isNull()){p.setPen(QColor("#768397"));p.drawText(rect().adjusted(20,20,-20,-20),Qt::AlignCenter|Qt::TextWordWrap,emptyMessage_);p.end();emit presented(position_,false);return;}
    const auto area = pictureRect();
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    if (displayMode_ != DisplayMode::Original && matched_.isNull()) {
        // Preview frames contain full-range BT.709 RGB without an embedded
        // profile. Use the capture's exact ICC curve, only for the raster.
        static const auto toSrgb = bt709ImageColorSpace().transformationToColorSpace(QColorSpace::SRgb);
        matched_ = image_.colorTransformed(toSrgb,QImage::Format_RGB32);
    }
    if (displayMode_ == DisplayMode::Original || matched_.isNull()) {
        p.drawImage(area,image_);
        if (displayMode_ != DisplayMode::Original) {
            p.setPen(Qt::white);
            p.drawText(area,Qt::AlignCenter,"颜色转换失败，正在显示原图");
        }
    } else if (displayMode_ == DisplayMode::MatchPng) {
        p.drawImage(area,matched_);
    } else {
        const int x = area.x()+qRound(area.width()*split_);
        // Qt starts its fixed-point interpolation at the clip's left edge.
        // Draw B first and clip only the right edge of opaque A so moving
        // the divider never changes the sampling phase of either image.
        p.drawImage(area,matched_);
        if (x > area.left()) {
            p.save();
            p.setClipRect(QRect(area.x(),area.y(),x-area.x(),area.height()));
            p.drawImage(area,image_);
            p.restore();
        }
        if (x>area.left() && x<=area.right()) {
            p.fillRect(x-1,area.y(),3,area.height(),QColor(0,0,0,160));
            p.fillRect(x,area.y(),1,area.height(),Qt::white);
        }
    }
    if(!pending_.isEmpty()){p.fillRect(QRect(0,0,width(),32),QColor(20,27,38,220));p.setPen(QColor("#f1cf74"));p.drawText(QRect(12,0,width()-24,32),Qt::AlignVCenter,pending_);}
    p.end();presentedPosition_=position_;presentedSerial_=serial_;targetAwaitingPaint_=false;const int paintedPosition=position_;const auto paintedVersion=version_,paintedSerial=serial_;emit presented(paintedPosition,true);emit framePresented(paintedPosition,paintedVersion,paintedSerial);
}
Editor::Editor(QWidget* parent):QMainWindow(parent),export_(this)
{
    installThemeUpdates();
    new HoverTip(this);
    mediaChangeTimer_.setSingleShot(true);
    mediaChangeTimer_.setInterval(150);
    connect(&mediaWatcher_, &MediaFileWatcher::changed, this, [this]{ mediaChangeTimer_.start(); });
    connect(&mediaChangeTimer_, &QTimer::timeout, this, [this] {
        if (!closing_) rebuild();
    });
    noticeTimer_.setSingleShot(true);connect(&noticeTimer_,&QTimer::timeout,this,[this]{notice_->clear();notice_->setToolTip({});});
    setWindowTitle("LocalCut · 一阶段原型");resize(1440,900);setAcceptDrops(true);
    setStyleSheet("QMainWindow,QWidget{background:#1b212b;color:#dce5ef;font-family:'Microsoft YaHei UI';font-size:9pt;}"
        "QToolBar,QMenuBar,QStatusBar{background:#252e3b;}QPushButton{background:#34445b;border:1px solid #455771;padding:6px 10px;border-radius:4px;}"
        "QPushButton:hover{background:#455d7a;}QPushButton:checked{background:#286b86;border-color:#70d5f2;}QPushButton:disabled{color:#8996a7;background:#293341;}"
        "QToolButton{background:#293747;border:1px solid #61758e;border-radius:3px;padding:4px;}QToolButton:hover{background:#435c77;}QToolButton:checked{background:#286b86;border:2px solid #70d5f2;}QToolButton:focus{border-color:#b9eafa;}QToolButton:disabled{color:#94a4b7;}"
        "QTabBar::tab{background:#252e3b;padding:8px 12px;border-bottom:2px solid #3b485e;}QTabBar::tab:selected{background:#34445b;border-bottom-color:#70d5f2;}"
        "QComboBox,QDoubleSpinBox,QListWidget{background:#161b24;border:1px solid #3b485e;padding:4px;}"
        "QDockWidget::title{background:#293344;padding:8px;}QListWidget::item{padding:9px;}QListWidget::item:selected{background:#345d85;}"
        "QProgressBar{border:1px solid #3b485e;text-align:center;}QProgressBar::chunk{background:#397d8e;}"
        "QScrollBar:horizontal{height:14px;background:#202b39;margin:0px;}QScrollBar:vertical{width:14px;background:#202b39;margin:0px;}"
        "QScrollBar::handle{background:#7890a8;border:1px solid #a3b9ca;border-radius:3px;}QScrollBar::handle:hover{background:#9ac5da;}QScrollBar::handle:horizontal{min-width:28px;}QScrollBar::handle:vertical{min-height:28px;}"
        "QScrollBar::add-line:horizontal,QScrollBar::sub-line:horizontal{width:0px;}QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical{height:0px;}QScrollBar::add-page,QScrollBar::sub-page{background:none;}");
    auto* file=menuBar()->addMenu("文件");
    auto action=[&](QMenu* menu,const QString& text,const QKeySequence& key,auto fn){auto* a=menu->addAction(text);a->setShortcut(key);connect(a,&QAction::triggered,this,fn);return a;};
    action(file,"新建工程",QKeySequence::New,[this]{if(canDiscard())replaceProject({}, {},false);});
    action(file,"打开工程…",QKeySequence::Open,[this]{if(canDiscard()){const auto path=QFileDialog::getOpenFileName(this,"打开工程",{},"LocalCut 工程 (*.json)");if(!path.isEmpty())openProject(path);}});
    action(file,"保存工程",QKeySequence::Save,[this]{save();});action(file,"工程另存为…",QKeySequence::SaveAs,[this]{save(true);});
    action(file,"导入素材…",QKeySequence("Ctrl+I"),[this]{importFiles(QFileDialog::getOpenFileNames(this,"导入本地音视频与图片"));});
    action(file,"取消素材导入",{},[this]{cancelImports();report("已取消待导入素材。");});
    auto* edit=menuBar()->addMenu("编辑");
    // History stores model ranges, but the current UI target is not serialized.
    // Never restore a range from another target while undoing actual edits.
    auto restoreHistory=[this](bool redo){const auto before=history_.project;if(redo?history_.redo():history_.undo()){
        history_.project.range.reset();activeSavedRange_={};timeline_->setRangeLine({});changed(before);

    }};
    action(edit,"撤销",QKeySequence::Undo,[restoreHistory]{restoreHistory(false);});action(edit,"重做",QKeySequence::Redo,[restoreHistory]{restoreHistory(true);});
    action(edit,"分割所选片段",QKeySequence("Ctrl+K"),[this]{
        if(source_){report("请切换到节目监视器并定位后，再分割时间线片段。");return;}
        command([&](auto& p){p.split(timeline_->selected(),{position_});});
    });
    action(edit,"普通删除（保留空隙）",QKeySequence::Delete,[this]{command([&](auto& p){p.remove(timeline_->selected());});});
    linkAction_=action(edit,"链接音视频",QKeySequence("Ctrl+L"),[this]{command([&](auto& p){p.toggleLink(timeline_->selected());});});linkAction_->setObjectName("toggleLink");
    auto* help=menuBar()->addMenu("帮助");
    action(help,"编辑操作…",QKeySequence("F1"),[this]{QMessageBox::information(this,"编辑操作","V 选择，C 剃刀，B 序列标记，M 在节目播放头添加标记。\n拖动片段移动，拖动边缘修剪；剃刀点击片段或标记分割，遵循链接和锁定。\n点击基础区间选择；普通拖动只选择；右键“新建范围”后拖选创建范围线，拖动端点调整。\n右键范围导出此段、分割或设置效果；右键标记组成范围。\nEscape 或空白点击清除选择；属性输入和菜单保持选择。\n轨道头部控制静音、独奏、锁定和音量；0 dB 不增不减。\n范围淡入淡出沿用线性振幅插值；-60 dB 表示静音。\nCtrl+M 打开导出，Ctrl+Shift+E 截取当前全尺寸帧。");});
    action(help,"工程信息…",{},[this]{QMessageBox::information(this,"工程信息","当前原型：1920×1080 / 30 fps / SDR BT.709 / 48 kHz 双声道。\n预览尺寸不改变导出；HDR/10-bit 输入尚不支持。\n重叠放置自动增轨，画面上层覆盖下层，音轨混音。当前仅 MKV 输出。\n范围效果限所选片段或目标轨道；范围导出包含该时间段的全部活动轨道。");});
    auto* bar=addToolBar("播放");bar->setMovable(false);
    auto button=[&](const QString& text,auto fn){auto* b=new QPushButton(text);bar->addWidget(b);connect(b,&QPushButton::clicked,this,fn);return b;};
    button("导入",[this]{importFiles(QFileDialog::getOpenFileNames(this,"导入本地音视频与图片"));});
    auto toggle=[this]{if(!previewAvailable_||sourceIsImage())return;playing_=!playing_;preview_.transport(position_,playing_);};
    auto shortcut=[&](const QKeySequence& key,auto fn){auto* s=new QShortcut(key,this);connect(s,&QShortcut::activated,this,fn);};
    shortcut(QKeySequence(Qt::Key_Space),toggle);shortcut(QKeySequence(Qt::Key_Left),[this]{seek(std::max(0,position_-1));});shortcut(QKeySequence(Qt::Key_Right),[this]{seek(position_+1);});
    action(edit,"在节目播放头添加标记",QKeySequence("M"),[this]{if(source_){report("请先切换到节目监视器。");return;}command([&](auto& p){require(p.length().value>0,"时间线为空。");require(timeline_->currentTrack()>=0,"请选择标记所属轨道。");p.addMarker({position_},Track(timeline_->currentTrack()));});});
    button("− 时间线",[this]{timeline_->zoom(.8);});button("+ 时间线",[this]{timeline_->zoom(1.25);});
    auto* quality=new ComboBox;quality->setObjectName("previewQuality");quality->setMaximumWidth(170);quality->setToolTip("预览尺寸；不改变最终输出");quality->addItems({"预览 1/2","预览完整"});bar->addWidget(quality);
    connect(quality,&QComboBox::currentIndexChanged,this,[this](int i){half_=i==0;rebuild();});
    auto* central=new QWidget;auto* layout=new QVBoxLayout(central);layout->setContentsMargins(8,8,8,8);
    auto* monitorControls=new QHBoxLayout;monitorTitle_=new QLabel("节目监视器");monitorTitle_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);monitorTitle_->setStyleSheet("color:#7fcee5;font-weight:bold;padding:8px;");
    auto* sourceButton=new QPushButton("源素材");auto* programButton=new QPushButton("节目结果");
    sourceButton->setObjectName("sourceMonitor");programButton->setObjectName("programMonitor");
    auto* display = new ComboBox;
    display->setObjectName("monitorColorMode");
    display->setAccessibleName("预览色彩");
    display->addItem("A 原始显示",int(VideoSurface::DisplayMode::Original));
    display->addItem("B 匹配 PNG",int(VideoSurface::DisplayMode::MatchPng));
    display->addItem("A/B 左右对照",int(VideoSurface::DisplayMode::Split));
    display->setFixedWidth(display->fontMetrics().horizontalAdvance("A/B 左右对照")+58);
    display->setToolTip("Ctrl+Shift+P 切换原始显示与 PNG 的 sRGB 观感。左右对照时左 A 右 B，拖动分界线，双击居中。仅影响预览。");
    monitorControls->addWidget(monitorTitle_,1);monitorControls->addWidget(display);monitorControls->addWidget(sourceButton);monitorControls->addWidget(programButton);layout->addLayout(monitorControls);
    connect(sourceButton,&QPushButton::clicked,this,[this]{monitorMode(true);});
    connect(programButton,&QPushButton::clicked,this,[this]{monitorMode(false);});
    monitor_=new VideoSurface;layout->addWidget(monitor_,1);positionLabel_=new QLabel;rangeLabel_=new QLabel;
    connect(display,&QComboBox::currentIndexChanged,monitor_,[this,display]{
        monitor_->setDisplayMode(VideoSurface::DisplayMode(display->currentData().toInt()));
    });
    shortcut(QKeySequence("Ctrl+Shift+P"),[display]{
        const auto next = display->currentData().toInt()==int(VideoSurface::DisplayMode::MatchPng)
            ? VideoSurface::DisplayMode::Original : VideoSurface::DisplayMode::MatchPng;
        display->setCurrentIndex(display->findData(int(next)));
    });
    auto* transport=new QHBoxLayout;transport->addStretch();
    auto transportButton=[&](const QString& text,auto fn){auto* b=new QPushButton(text);transport->addWidget(b);connect(b,&QPushButton::clicked,this,fn);return b;};
    previousFrame_=transportButton("◀ 帧",[this]{seek(position_-1);});previousFrame_->setObjectName("previousFrame");playPause_=transportButton("播放 / 暂停",toggle);playPause_->setObjectName("playPause");nextFrame_=transportButton("帧 ▶",[this]{seek(position_+1);});nextFrame_->setObjectName("nextFrame");captureButton_=transportButton("截取节目帧",[this]{captureCurrentFrame();});captureButton_->setObjectName("captureFrame");captureButton_->setIcon(toolIcon(ToolIcon::Camera));captureButton_->setShortcut(QKeySequence("Ctrl+Shift+E"));transport->addStretch();layout->addLayout(transport);
    positionLabel_->setAlignment(Qt::AlignCenter);layout->addWidget(positionLabel_);
    positionLabel_->setObjectName("monitorPosition");
    auto* markerControls=new QHBoxLayout;
    auto* tools=new QActionGroup(this);tools->setExclusive(true);
    auto tool=[&](const QString& text,const QString& key,Timeline::Tool mode,ToolIcon icon,const QString& name){
        auto* a=new QAction(toolIcon(icon),text,this);a->setCheckable(true);a->setShortcut(QKeySequence(key));a->setToolTip(text+" ("+key+")");tools->addAction(a);addAction(a);
        auto* b=new QToolButton;b->setObjectName(name);b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);b->setIconSize({20,20});b->setDefaultAction(a);markerControls->addWidget(b);
        connect(a,&QAction::triggered,this,[this,mode]{timeline_->setTool(mode);});return a;
    };
    selectAction_=tool("选择","V",Timeline::Tool::Select,ToolIcon::Select,"selectTool");selectAction_->setChecked(true);
    tool("剃刀","C",Timeline::Tool::Razor,ToolIcon::Razor,"razorTool");tool("标记","B",Timeline::Tool::Marker,ToolIcon::Marker,"markerTool")->setToolTip("点击轨道添加标记；Shift + 点击时间尺添加序列标记 (B)");
    shortcut(QKeySequence(Qt::Key_Escape),[this]{timeline_->clearSelection();selectAction_->trigger();});
    auto* link=new QToolButton;link->setObjectName("linkButton");link->setDefaultAction(linkAction_);link->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);markerControls->addWidget(link);
    markerControls->addStretch();layout->addLayout(markerControls);
    rangeLabel_->setObjectName("rangeSummary");rangeLabel_->setToolTip("单击区间选择；双击范围区或右键“新建范围”后拖选。端点吸附标记。右键对象执行操作。Escape 清除选择。");layout->addWidget(rangeLabel_);
    timeline_=new Timeline;layout->addWidget(timeline_);
    auto* workScroll=new QScrollArea;workScroll->setObjectName("workspaceScroll");workScroll->setWidgetResizable(true);workScroll->setWidget(central);workScroll->setMinimumSize(260,240);setCentralWidget(workScroll);
    auto* follow=button("跟随播放头",[this]{timeline_->resumeFollow();});follow->setToolTip("手动滚动会暂停跟随；点击返回播放头并恢复跟随。");
    connect(timeline_,&Timeline::followChanged,this,[follow](bool on){follow->setText(on?"跟随播放头":"回到播放头");});
    connect(timeline_,&Timeline::seek,this,[this](int f){if(source_){sourcePositions_[currentAsset_]=position_;source_=false;playing_=false;position_=programPosition_=f;rebuild();}else seek(f);});
    connect(timeline_,&Timeline::markerMoved,this,[this](QUuid id,int f){command([&](auto& p){p.moveMarker(id,{f});});});
    connect(timeline_,&Timeline::markerAdded,this,[this](int f,int track){monitorMode(false);command([&](auto& p){p.addMarker({f},track<0?std::nullopt:std::optional<Track>{Track(track)});});});
    connect(timeline_,&Timeline::splitRequested,this,[this](QUuid id,int f){monitorMode(false);command([&](auto& p){p.split(id,{f});});});
    connect(timeline_,&Timeline::rangePicked,this,[this](int start,int end){pickRange({{start},{end}});});
    connect(timeline_,&Timeline::interactionRejected,this,[this](const QString& message){report(message);});
    connect(timeline_,&Timeline::markersSelected,this,[this]{if(!timeline_->selectedMarkers().empty())clearRangeSelection();syncSelectionControls();});
    connect(timeline_,&Timeline::selectedClip,this,&Editor::selectClip);
    connect(timeline_,&Timeline::moved,this,[this](QUuid id,int start,int track){command([&](auto& p){p.move(id,{start},Track(track));});});
    connect(timeline_,&Timeline::trimmed,this,[this](QUuid id,int start,int end){command([&](auto& p){p.trim(id,{start},{end});});});
    connect(timeline_,&Timeline::assetDropped,this,[this](QUuid id,int at,int track){placeAsset(id,{at},track<0?std::nullopt:std::optional<Track>{Track(track)});});
    auto* binDock=new QDockWidget("素材区",this);auto* bin=new QWidget;auto* binLayout=new QVBoxLayout(bin);
    assetTabs_=new QTabWidget;assetTabs_->setObjectName("assetTabs");binLayout->addWidget(assetTabs_,1);
    assets_=new AssetList;assets_->setObjectName("videoAssets");assets_->setDragEnabled(true);assetTabs_->addTab(assets_,"视频 (0)");
    audioAssets_=new AssetList;audioAssets_->setObjectName("audioAssets");audioAssets_->setDragEnabled(true);assetTabs_->addTab(audioAssets_,"音频 (0)");
    imageAssets_=new AssetList;imageAssets_->setObjectName("imageAssets");imageAssets_->setDragEnabled(true);assetTabs_->addTab(imageAssets_,"图片 (0)");
    details_=new QLabel;details_->setObjectName("assetDetails");details_->setWordWrap(true);details_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);binLayout->addWidget(details_);
    audio_=new ComboBox;audio_->setObjectName("sourceAudio");audio_->setToolTip("源预览与新插入片段使用的音频流；流与左右声道不同。");auto* sourceAudioLabel=new QLabel("原音频流");sourceAudioLabel->setObjectName("sourceAudioLabel");binLayout->addWidget(sourceAudioLabel);binLayout->addWidget(audio_);
    connect(assets_,&QListWidget::currentItemChanged,this,[this]{selectAsset(assets_);});
    connect(audioAssets_,&QListWidget::currentItemChanged,this,[this]{selectAsset(audioAssets_);});
    connect(imageAssets_,&QListWidget::currentItemChanged,this,[this]{selectAsset(imageAssets_);});
    connect(assetTabs_,&QTabWidget::currentChanged,this,[this](int index){selectAsset(index==0?assets_:index==1?audioAssets_:imageAssets_);});
    connect(audio_,&QComboBox::currentIndexChanged,this,[this]{if(!currentAsset_.isNull()){selectedAudio_[currentAsset_]=audio_->currentData().toInt();timeline_->setAudioSelection(selectedAudio_);if(source_)rebuild();}});
    placement_=new ComboBox;placement_->setObjectName("insertPlacement");placement_->addItems({"放在节目播放头","追加到序列末尾"});binLayout->addWidget(placement_);
    audioTarget_=new ComboBox;audioTarget_->setObjectName("audioTarget");audioTarget_->addItem("新建音轨",-1);binLayout->addWidget(audioTarget_);
    auto* insertVideo=new QPushButton("音视频放入 V1 / A1");insertVideo->setObjectName("insertVideo");binLayout->addWidget(insertVideo);connect(insertVideo,&QPushButton::clicked,this,[this]{insertAsset(false);});
    auto* insertAudio=new QPushButton("仅音频放入所选音轨");insertAudio->setObjectName("insertAudio");binLayout->addWidget(insertAudio);connect(insertAudio,&QPushButton::clicked,this,[this]{insertAsset(true);});
    insertAudio->setToolTip("提取选用音流，放入所选音轨或新建音轨；拖到音轨可直接放置，拖到轨道下方空白处可新建音轨。");
    auto* relocate=new QPushButton("重定位所选素材…");binLayout->addWidget(relocate);
    connect(relocate,&QPushButton::clicked,this,[this]{if(currentAsset_.isNull())return;const auto file=QFileDialog::getOpenFileName(this,"重定位素材");if(!file.isEmpty())relocateAsset(currentAsset_,file);});
    auto* binScroll=new QScrollArea;binScroll->setWidgetResizable(true);binScroll->setWidget(bin);binDock->setWidget(binScroll);addDockWidget(Qt::LeftDockWidgetArea,binDock);binDock->setMinimumWidth(180);
    auto* effectDock=new QDockWidget("属性 / 效果",this);effectDock->setObjectName("propertiesDock");auto* panel=new QWidget;auto* form=new QFormLayout(panel);
    scope_=new ComboBox;scope_->setObjectName("rangeScope");scope_->addItems({"所选片段","目标轨道","序列边界"});scope_->setToolTip("区间按显示轨道派生，可选择空隙；效果只写入明确勾选的目标。锁定轨道可选范围，写入时检查。");form->addRow("范围目标",scope_);
    target_=new ComboBox;target_->setObjectName("targetTrack");target_->addItems({"V1 视频","A1 原声","A2 外部音频"});form->addRow("显示轨道",target_);
    effectTargets_=new QToolButton;effectTargets_->setObjectName("effectTargets");effectTargets_->setPopupMode(QToolButton::InstantPopup);auto* targetMenu=new QMenu(effectTargets_);effectTargets_->setMenu(targetMenu);
    form->addRow("效果 / 分割目标",effectTargets_);
    connect(target_,&QComboBox::currentIndexChanged,this,[this]{timeline_->setCurrentTrack(target_->currentData().toInt());syncTrack();changeRangeTarget();});connect(scope_,&QComboBox::currentIndexChanged,this,&Editor::changeRangeTarget);
    auto spin=[](const QString& name,double min,double max,double value,double step,const QString& suffix){auto* s=new NumberBox;s->setObjectName(name);s->setRange(min,max);s->setDecimals(3);s->setSingleStep(step);s->setValue(value);s->setSuffix(suffix);return s;};
    imageDuration_=spin("imageDuration",1,2592000,150,1," 帧");imageDuration_->setDecimals(0);imageDuration_->setToolTip("图片片段时长：30 帧 = 1 秒，最少 1 帧。只调整当前片段末尾，不推移其他片段。");
    imageDurationLabel_=new QLabel("图片时长");form->addRow(imageDurationLabel_,imageDuration_);
    connect(imageDuration_,&QDoubleSpinBox::editingFinished,this,[this]{
        command([&](auto& p){const auto c=p.clip(timeline_->selected());require(p.asset(c.asset).isImage(),"请选择图片片段。");p.trim(c.id,c.start,{c.start.value+int(imageDuration_->value())});});
        syncSelectionControls();
    });
    rangeStart_=spin("rangeStart",0,2592000,0,1," 帧");rangeEnd_=spin("rangeEnd",1,2592000,1,1," 帧");rangeStart_->setDecimals(0);rangeEnd_->setDecimals(0);form->addRow("范围起点",rangeStart_);form->addRow("终点（不含）",rangeEnd_);
    auto resizeRange=[this]{const Range span{{int(rangeStart_->value())},{int(rangeEnd_->value())}};if(activeSavedRange_.isNull())pickRange(span);else{const auto id=activeSavedRange_;command([&](auto& p){p.selectRange(span,rangeTarget_);p.updateRange(id,rangeTarget_);});}syncSelectionControls();};
    connect(rangeStart_,&QDoubleSpinBox::editingFinished,this,resizeRange);connect(rangeEnd_,&QDoubleSpinBox::editingFinished,this,resizeRange);
    effectChoice_=new ComboBox;effectChoice_->setObjectName("effectChoice");effectChoice_->addItems({"缩放","四边裁剪","音频"});form->addRow("属性",effectChoice_);
    effectPages_=new QStackedWidget;form->addRow(effectPages_);connect(effectChoice_,&QComboBox::currentIndexChanged,effectPages_,&QStackedWidget::setCurrentIndex);
    auto page=[&]{auto* w=new QWidget;auto* f=new QFormLayout(w);f->setContentsMargins(0,0,0,0);effectPages_->addWidget(w);return f;};
    auto* zoomForm=page();first_=spin("zoomFirst",.1,4,1,.1," ×");last_=spin("zoomLast",.1,4,1,.1," ×");zoomForm->addRow("缩放倍率",first_);
    zoomAnimation_=new QToolButton;zoomAnimation_->setText("随时间变化");zoomAnimation_->setCheckable(true);zoomAnimation_->setToolTip("展开终点倍率，在所选范围内线性变化");zoomForm->addRow(zoomAnimation_);zoomForm->addRow("终点倍率",last_);zoomForm->setRowVisible(last_,false);connect(zoomAnimation_,&QToolButton::toggled,this,[zoomForm,this](bool on){zoomForm->setRowVisible(last_,on);});
    auto* zoom=new QPushButton("应用范围缩放 / 更新");zoomForm->addRow(zoom);connect(zoom,&QPushButton::clicked,this,[this]{applyEffect(EffectKind::Zoom);});
    auto* cropForm=page();crop_=spin("cropAmount",0,48,10,1," %");crop_->setToolTip("分别从上、下、左、右边缘裁去相同比例");cropForm->addRow("每边裁去",crop_);auto* cropButton=new QPushButton("应用范围裁剪 / 更新");cropForm->addRow(cropButton);connect(cropButton,&QPushButton::clicked,this,[this]{applyEffect(EffectKind::Crop);});
    auto* audioForm=page();trackGain_=spin("trackGain",-60,18.061,0,1," dB");clipGain_=spin("clipGain",-60,18.061,0,1," dB");audioForm->addRow("整轨音量",trackGain_);audioForm->addRow("片段音量",clipGain_);
    volumeFirst_=spin("volumeFirst",-60,18.061,0,1," dB");volumeLast_=spin("volumeLast",-60,18.061,0,1," dB");audioForm->addRow("范围音量",volumeFirst_);
    volumeAnimation_=new QToolButton;volumeAnimation_->setText("淡入 / 淡出");volumeAnimation_->setCheckable(true);volumeAnimation_->setToolTip("起止 dB 转换为线性振幅后插值；-60 dB 表示静音");audioForm->addRow(volumeAnimation_);audioForm->addRow("终点音量",volumeLast_);audioForm->setRowVisible(volumeLast_,false);connect(volumeAnimation_,&QToolButton::toggled,this,[audioForm,this](bool on){audioForm->setRowVisible(volumeLast_,on);});
    for(auto* box:{trackGain_,clipGain_,volumeFirst_,volumeLast_})box->setToolTip("0 dB 不增不减；-60 dB 表示静音。范围淡变沿用线性振幅插值。");
    auto* volume=new QPushButton("应用范围音量 / 淡入淡出");audioForm->addRow(volume);connect(volume,&QPushButton::clicked,this,[this]{applyEffect(EffectKind::Volume);});
    connect(trackGain_,&QDoubleSpinBox::editingFinished,this,[this]{const int t=target_->currentData().toInt();command([&](auto& p){require(!p.isVideo(Track(t)),"请选择音轨。");if(gainChanged(trackGain_,p.tracks[t].gain))p.tracks[t].gain=amplitude(trackGain_->value());});});
    connect(clipGain_,&QDoubleSpinBox::editingFinished,this,[this]{command([&](auto& p){auto& c=p.clip(timeline_->selected());require(!p.isVideo(c.track),"请选择音频片段。");require(!p.tracks[int(c.track)].locked,"轨道已锁定。");if(gainChanged(clipGain_,c.gain))c.gain=amplitude(clipGain_->value());});});
    auto* scroll=new QScrollArea;scroll->setObjectName("propertiesScroll");scroll->setWidgetResizable(true);scroll->setWidget(panel);effectDock->setWidget(scroll);addDockWidget(Qt::RightDockWidgetArea,effectDock);effectDock->setMinimumWidth(260);
    exportDialog_=new QDialog(this);exportDialog_->setObjectName("exportDialog");exportDialog_->setWindowTitle("导出节目");exportDialog_->setWindowModality(Qt::WindowModal);exportDialog_->resize(540,380);connect(exportDialog_,&QDialog::finished,this,[this]{timeline_->setFocus();});auto* exportForm=new QFormLayout(exportDialog_);
    exportSummary_=new QLabel;exportSummary_->setObjectName("exportSummary");exportForm->addRow(exportSummary_);
    rangeExport_=new CheckBox("此段（全部活动轨道）");rangeExport_->setObjectName("exportRange");exportForm->addRow(rangeExport_);connect(rangeExport_,&QCheckBox::toggled,this,[this](bool selected){exportSummary_->setText(selected&&exportRange_?QString("节目范围 [%1, %2) 帧").arg(exportRange_->start.value).arg(exportRange_->end.value):"全序列 · 全部活动轨道");});
    format_=new ComboBox;format_->setObjectName("exportFormat");format_->addItem("MKV","mkv");format_->addItem("MP4","mp4");exportForm->addRow("格式",format_);
    codec_=new ComboBox;codec_->setObjectName("exportCodec");codec_->addItem("H.264 · 软件编码","libx264");codec_->addItem("H.264 · NVIDIA 硬件编码","h264_nvenc");codec_->addItem("AV1 · NVIDIA 硬件编码","av1_nvenc");exportForm->addRow("编码",codec_);
    quality_=new ComboBox;quality_->setObjectName("exportQuality");
    quality_->addItem("高画质（当前）",int(H264Quality::Current));
    quality_->addItem("均衡",int(H264Quality::Balanced));
    quality_->addItem("较小体积",int(H264Quality::Smaller));
    quality_->setToolTip("体积随画面内容变化，不保证小于源文件；同名档位不代表两种编码器画质相同。");
    exportForm->addRow("质量",quality_);exportForm->labelForField(quality_)->setObjectName("exportQualityLabel");
    connect(quality_,&QComboBox::currentIndexChanged,this,[this](int row){
        const auto codec=codec_->currentData().toString();
        if(row>=0&&(codec=="libx264"||codec=="h264_nvenc"))
            exportQualities_.insert(codec,H264Quality(quality_->currentData().toInt()));
    });
    connect(codec_,&QComboBox::currentIndexChanged,this,[this,exportForm]{
        const auto codec=codec_->currentData().toString();const bool h264=codec=="libx264"||codec=="h264_nvenc";
        const QSignalBlocker block(quality_);
        quality_->setCurrentIndex(quality_->findData(int(exportQualities_.value(codec,H264Quality::Current))));
        quality_->setEnabled(h264);exportForm->setRowVisible(quality_,h264);
        auto* model=qobject_cast<QStandardItemModel*>(format_->model());
        model->item(format_->findData("mp4"))->setEnabled(h264);
        model->item(format_->findData("mp4"))->setToolTip(h264?QString():QString("MP4 暂仅支持 H.264"));
        format_->setToolTip(h264?QString():QString("MP4 暂仅支持 H.264"));
    });
    exportPath_=new QLineEdit;exportPath_->setObjectName("exportPath");exportForm->addRow("输出文件",exportPath_);
    auto* browse=new QPushButton("选择保存位置…");browse->setObjectName("exportBrowse");exportForm->addRow(browse);
    exportStart_=new QPushButton("开始导出");exportStart_->setObjectName("startExport");exportForm->addRow(exportStart_);
    exportNotice_=new QLabel;exportNotice_->setObjectName("exportNotice");exportNotice_->setWordWrap(true);exportNotice_->setMaximumHeight(120);exportForm->addRow(exportNotice_);
    const auto normalizePath=[this]{
        try {
            const auto path=normalizeExportPath(exportPath_->text().trimmed(),exportContainerFromName(format_->currentData().toString()));
            exportPath_->setText(path);exportPath_->setToolTip({});return true;
        }catch(const std::exception& e){
            const auto error=QString::fromUtf8(e.what());exportPath_->setToolTip(error);
            if(!export_.running())exportNotice_->setText(error);return false;
        }
    };
    connect(format_,&QComboBox::currentIndexChanged,this,[this,normalizePath]{
        const bool mkv=format_->currentData().toString()=="mkv";
        auto* model=qobject_cast<QStandardItemModel*>(codec_->model());
        model->item(codec_->findData("av1_nvenc"))->setEnabled(mkv);
        model->item(codec_->findData("av1_nvenc"))->setToolTip(mkv?QString():QString("MP4 暂仅支持 H.264"));
        codec_->setToolTip(mkv?QString():QString("MP4 暂仅支持 H.264"));normalizePath();
    });
    connect(exportPath_,&QLineEdit::editingFinished,this,[normalizePath]{normalizePath();});
    connect(browse,&QPushButton::clicked,this,[this,normalizePath]{
        const auto filter=format_->currentData().toString()=="mp4"?QString("MP4 (*.mp4)"):QString("Matroska (*.mkv)");
        const auto path=QFileDialog::getSaveFileName(exportDialog_,"导出新文件",exportPath_->text(),filter,nullptr,QFileDialog::DontConfirmOverwrite);
        if(!path.isEmpty()){exportPath_->setText(path);normalizePath();}
    });
    connect(exportStart_,&QPushButton::clicked,this,[this,normalizePath]{try{
        require(!exportPath_->text().trimmed().isEmpty(),"请选择输出文件。");if(!normalizePath())return;
        const auto snapshot=history_.project;const auto span=rangeExport_->isChecked()?exportRange_.value():Range{{0},snapshot.length()};
        const auto path=exportPath_->text();const auto codec=codec_->currentData().toString();
        const auto container=exportContainerFromName(format_->currentData().toString());
        std::optional<H264Quality> quality;
        if(codec=="libx264"||codec=="h264_nvenc"){require(quality_->currentIndex()>=0,"请选择导出质量。");quality=H264Quality(quality_->currentData().toInt());}
        if(closing_||export_.running())return;
        exportEpoch_=projectEpoch_;
        export_.start(snapshot,path,span,codec,std::nullopt,std::nullopt,quality,container);
        exportStart_->setEnabled(!export_.running());
    }catch(const std::exception& e){exportNotice_->setText(QString::fromUtf8(e.what()));}});
    progress_=new QProgressBar;progress_->setObjectName("exportProgress");connect(&export_,&Export::stageChanged,exportNotice_,&QLabel::setText);exportForm->addRow(progress_);auto* cancel=new QPushButton("取消导出");cancel->setObjectName("cancelExport");exportForm->addRow(cancel);connect(cancel,&QPushButton::clicked,&export_,&Export::cancel);connect(&export_,&Export::progress,progress_,&QProgressBar::setValue);connect(&export_,&Export::done,this,[this](const QString& path,const QString& error){exportStart_->setEnabled(!closing_&&projectEpoch_==exportEpoch_);const auto message=error.isEmpty()?"导出完成："+path:error;exportNotice_->setText(message+(export_.diagnosticWarning().isEmpty()?QString():"\n诊断写入失败："+export_.diagnosticWarning()));exportNotice_->setToolTip("诊断记录："+export_.diagnosticPath());});
    button("导出…",[this]{showExport();})->setObjectName("openExport");action(file,"导出节目…",QKeySequence("Ctrl+M"),[this]{showExport();});
    notice_=new QLabel;notice_->setObjectName("operationNotice");notice_->setWordWrap(true);statusBar()->addWidget(notice_,1);
    action(file,"取消当前帧截图",{},[this]{capture_.cancel();});
    connect(&capture_,&FrameCapture::done,this,[this](QString path,QString error,QString label,int frame,double ms,quint64 epoch){if(!closing_&&epoch==projectEpoch_){report(error.isEmpty()?QString("%1 · 第 %2 帧截图已保存：%3").arg(label).arg(frame).arg(path):error);emit frameCaptured(path,error,label,frame,ms);}syncCapture();});
    // A delayed timer must not delay fresh video. After each actual paint,
    // drain the next queued image outside paintEvent, one at a time.
    connect(&preview_, &Preview::displayReady, this, &Editor::takePreviewFrame, Qt::QueuedConnection);
    connect(monitor_, &VideoSurface::framePresented, this, &Editor::takePreviewFrame, Qt::QueuedConnection);
    timer_.setObjectName("previewPoll");
    connectDirectEditing();connect(&timer_,&QTimer::timeout,this,&Editor::tick);timer_.start(16);refresh(false);
}
void Editor::report(const QString& text,bool persistent){qInfo().noquote()<<text;noticeTimer_.stop();notice_->setText(text);notice_->setToolTip(text);if(!persistent)noticeTimer_.start(1800);}
bool Editor::applyEdit(const std::function<void(Project&)>& edit)
{
    const auto before=history_.project;
    const bool applied=history_.apply([&](auto& candidate){
        edit(candidate);
        if(before.regions(rangeTarget_)!=candidate.regions(rangeTarget_))candidate.range.reset();
    });
    if(applied)changed(before);
    return applied;
}
void Editor::command(const std::function<void(Project&)>& edit)
{
    try{applyEdit(edit);}catch(const std::exception& e){report(QString::fromUtf8(e.what()));syncTrack();}
}
void Editor::changed(const Project& before)
{
    dirty_=true;const auto& after=history_.project;
    if(before.regions(rangeTarget_)!=after.regions(rangeTarget_)){
        history_.project.range.reset();

    }
    // The program graph depends on timeline references. The source graph also
    // depends on the selected asset when it has never been placed on a track.
    const auto oldSource=std::find_if(before.assets.begin(),before.assets.end(),[&](const auto& a){return a.id==currentAsset_;});
    const auto newSource=std::find_if(after.assets.begin(),after.assets.end(),[&](const auto& a){return a.id==currentAsset_;});
    if(source_&&newSource==after.assets.end()){
        sourcePositions_.remove(currentAsset_);selectedAudio_.remove(currentAsset_);
        currentAsset_={};source_=false;position_=programPosition_;playing_=false;
        stopPreview("源素材已移除，返回节目监视器。");refresh();report("源素材已移除，已停止源预览并返回节目监视器。");return;
    }
    if(source_&&(oldSource==before.assets.end()||*oldSource!=*newSource)){
        refresh(false);rebuild();return;
    }
    const bool media=!before.sameRender(after);
    if(media&&source_){sourcePositions_[currentAsset_]=position_;source_=false;position_=programPosition_;playing_=false;refresh();return;}
    refresh(false);
    if(!media)return;
    if(before.sameRender(after,true)){const auto p=after;const bool half=half_;preview_.updateAudio(p,[p,half]{return projectPreviewGraph(p,half);},position_,playing_);monitor_->pending("正在更新声音…");}
    else rebuild();
}
void Editor::monitorMode(bool source)
{
    if(source==source_||(source&&currentAsset_.isNull()))return;
    if(source_)sourcePositions_[currentAsset_]=position_;else programPosition_=position_;
    source_=source;position_=source?sourcePositions_.value(currentAsset_,0):programPosition_;playing_=false;rebuild();
}
void Editor::syncSelectionControls()
{
    const auto& p=history_.project;const auto selected=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id==timeline_->selected();});
    const bool image=selected!=p.clips.end()&&p.asset(selected->asset).isImage();
    if(imageDuration_){const QSignalBlocker block(imageDuration_);imageDuration_->setVisible(image);imageDurationLabel_->setVisible(image);imageDuration_->setEnabled(image&&!p.tracks[int(selected->track)].locked);if(image){imageDuration_->setValue(selected->duration.value);imageDurationLabel_->setText(QString("图片时长 · %1 秒").arg(selected->duration.value/30.0,0,'f',3));}}
    const bool linked=selected!=p.clips.end()&&!selected->link.isNull();
    linkAction_->setEnabled(selected!=p.clips.end()&&!image);linkAction_->setText(linked?"解除链接":"链接音视频");linkAction_->setIcon(toolIcon(linked?ToolIcon::Unlink:ToolIcon::Link));linkAction_->setToolTip(linked?"解除音视频链接 (Ctrl+L)；不会分割片段":"链接同源对齐的音视频 (Ctrl+L)");
    QStringList names;for(auto track:rangeTarget_.targets())names<<history_.project.trackName(track);
    effectTargets_->setText(names.join(" + ")+" ▾");effectTargets_->setEnabled(scope_->currentIndex()!=0);effectTargets_->setToolTip("明确效果/分割目标；显示轨道切换不会替代这些目标。");
    for(int t=0;t<int(effectTrackActions_.size());++t)if(effectTrackActions_[t])effectTrackActions_[t]->setChecked(std::find(effectTracks_.begin(),effectTracks_.end(),Track(t))!=effectTracks_.end());
    if(rangeStart_){QSignalBlocker a(rangeStart_),b(rangeEnd_);rangeStart_->setEnabled(p.range.has_value());rangeEnd_->setEnabled(p.range.has_value());if(p.range){rangeStart_->setValue(p.range->start.value);rangeEnd_->setValue(p.range->end.value);}}
    const bool audioTarget=!history_.project.isVideo(rangeTarget_.track);
    if(effectChoice_&&audioTarget!= (effectChoice_->currentIndex()==2))effectChoice_->setCurrentIndex(audioTarget?2:0);
    const auto prefix=scope_->currentText()+" · "+names.join(" + ");
    rangeLabel_->setText(p.range?QString("%1 · [%2, %3) · %4 秒").arg(prefix).arg(p.range->start.value).arg(p.range->end.value).arg((p.range->end.value-p.range->start.value)/30.0,0,'f',2):prefix+(scope_->currentIndex()==0&&selected==p.clips.end()?" · 请选择片段":" · 未选区间"));
}
void Editor::changeRangeTarget()
{
    const RangeTarget target{RangeScope(scope_->currentIndex()),Track(target_->currentData().toInt()),scope_->currentIndex()==0?timeline_->selected():ClipId{},scope_->currentIndex()==0?std::vector<Track>{}:effectTracks_};
    if(target!=rangeTarget_){
        history_.project.range.reset();activeSavedRange_={};timeline_->setRangeLine({});rangeTarget_=target;timeline_->setRangeTarget(target);

    }
    syncSelectionControls();
}
void Editor::syncSavedRanges(){if(!activeSavedRange_.isNull()&&std::none_of(history_.project.savedRanges.begin(),history_.project.savedRanges.end(),[&](const auto& r){return r.id==activeSavedRange_;}))activeSavedRange_={};timeline_->setRangeLine(activeSavedRange_);}
void Editor::activateSavedRange(const SavedRangeId& id){
    try{const auto value=history_.project.savedRange(id);const auto issue=history_.project.savedRangeIssue(value);require(issue.isEmpty(),"范围线失效："+issue);
        QSignalBlocker a(scope_),b(target_);scope_->setCurrentIndex(int(value.target.scope));effectTracks_=value.target.targets();
        const auto display=Track(timeline_->currentTrack());const auto current=std::find(effectTracks_.begin(),effectTracks_.end(),display)!=effectTracks_.end()?display:value.target.track;target_->setCurrentIndex(target_->findData(int(current)));
        timeline_->setSelected(value.target.scope==RangeScope::Clip?value.target.clip:ClipId{});
        rangeTarget_=value.target;rangeTarget_.track=current;timeline_->setCurrentTrack(int(current));timeline_->setRangeTarget(rangeTarget_);history_.project.activateRange(id);activeSavedRange_=id;timeline_->setRangeLine(id);syncTrack();syncSelectionControls();
    }catch(const std::exception& e){clearRangeSelection();report(QString::fromUtf8(e.what()));}
}
void Editor::syncCapture()
{
    if(!captureButton_)return;QString reason;
    if(capture_.running())reason="正在生成已锁定的全尺寸帧；可在文件菜单取消。";
    else if(!previewAvailable_)reason="当前预览为空或发生错误，无法截图。";
    else if(source_&&(currentAsset_.isNull()||!history_.project.asset(currentAsset_).hasVideo()))reason="纯音频源没有视频帧。";
    else if(!source_&&history_.project.length().value==0)reason="节目序列为空。";
    captureButton_->setEnabled(reason.isEmpty());captureButton_->setText(source_?"截取源帧":"截取节目帧");
    captureButton_->setToolTip(reason.isEmpty()?QString("%1；锁定当前帧并暂停，保存全尺寸 PNG (Ctrl+Shift+E)").arg(source_?(sourceIsImage()?"当前源图片":"当前源视频帧"):"当前节目合成帧"):reason);
}
void Editor::captureCurrentFrame(const QString& requestedFile)
{
    try{
        if(closing_)return;
        syncCapture();require(captureButton_->isEnabled(),captureButton_->toolTip());
        CaptureRequest request;request.project=history_.project;request.projectEpoch=projectEpoch_;
        request.frame={playing_&&!monitor_->updating()?monitor_->presentedPosition():position_};require(request.frame.value>=0,"当前尚未呈现有效帧。");
        QString stem;
        if(source_){request.source=history_.project.asset(currentAsset_);stem=QFileInfo(request.source->path).completeBaseName();request.label="源 · "+QFileInfo(request.source->path).fileName();}
        else {stem=projectFile_.isEmpty()?"未命名工程":QFileInfo(projectFile_).completeBaseName();request.label="节目 · "+stem;}
        // Freeze before a modal save dialog can process later playback ticks.
        seek(request.frame.value);QString path=requestedFile;
        if(path.isEmpty()){
            QSettings settings("LocalCut","LocalCut");if(captureDirectory_.isEmpty())captureDirectory_=settings.value("captureDirectory",QDir::current().filePath("exports/screenshots")).toString();
            stem.replace(QRegularExpression("[<>:\"/\\\\|?*]"),"_");const auto name=QString("%1-%2-frame-%3.png").arg(stem,source_?"source":"program").arg(request.frame.value,6,10,QChar('0'));
            path=QFileDialog::getSaveFileName(this,"保存当前帧（重名自动递增）",QDir(captureDirectory_).filePath(name),"PNG 图像 (*.png)",nullptr,QFileDialog::DontConfirmOverwrite);
            if(path.isEmpty())return;captureDirectory_=QFileInfo(path).absolutePath();settings.setValue("captureDirectory",captureDirectory_);
        }
        require(request.projectEpoch==projectEpoch_,"工程已关闭，截图已取消。");capture_.start(std::move(request),path);syncCapture();report("正在生成截图…",true);
    }catch(const std::exception& e){report(QString::fromUtf8(e.what()));}
}
void Editor::insertAsset(bool audioOnly)
{
    if(currentAsset_.isNull()){report("请先选择素材。");return;}
    const int at=placement_->currentIndex()==1?history_.project.length().value:(source_?programPosition_:position_);
    const int selected=audioOnly?audioTarget_->currentData().toInt():int(history_.project.firstTrack(true));
    placeAsset(currentAsset_,{at},selected<0?std::nullopt:std::optional<Track>{Track(selected)});
}
void Editor::placeAsset(AssetId id,Frame at,std::optional<Track> target){
    ClipId inserted;
    command([&](auto& p){inserted=p.insert(id,at,target,selectedAudio_.value(id,p.asset(id).audioIndex()));});
    const auto& clips=history_.project.clips;
    const auto found=std::find_if(clips.begin(),clips.end(),[&](const auto& c){return c.id==inserted;});
    if(found==clips.end())return;
    timeline_->setSelected(inserted);selectClip(inserted,int(found->track));
    if(!target)audioTarget_->setCurrentIndex(audioTarget_->findData(int(found->track)));
}
void Editor::refresh(bool build)
{
    QSignalBlocker block(assets_),audioBlock(audioAssets_),imageBlock(imageAssets_);assets_->clear();audioAssets_->clear();imageAssets_->clear();
    const auto labels=assetLabels(history_.project.assets);
    for(const auto& a:history_.project.assets){auto* list=a.isImage()?imageAssets_:a.videoIndex()>=0?assets_:audioAssets_;const auto label=labels.value(a.id);auto* item=new QListWidgetItem(label.name,list);
        item->setData(Qt::UserRole,a.id.toString());item->setData(ContextRole,label.context);item->setData(PathRole,a.path);item->setData(InstanceRole,label.instance);item->setToolTip(a.path);item->setData(Qt::AccessibleTextRole,label.name+" "+label.context);
        if(a.id==currentAsset_)list->setCurrentItem(item);
    }
    assetTabs_->setTabText(0,QString("视频 (%1)").arg(assets_->count()));assetTabs_->setTabText(1,QString("音频 (%1)").arg(audioAssets_->count()));assetTabs_->setTabText(2,QString("图片 (%1)").arg(imageAssets_->count()));
    if(!currentAsset_.isNull()&&std::none_of(history_.project.assets.begin(),history_.project.assets.end(),[&](const auto& a){return a.id==currentAsset_;}))currentAsset_={};
    const bool hadDisplayedTrack=timeline_->currentTrack()>=0;
    syncAssetDetails();timeline_->setAudioSelection(selectedAudio_);timeline_->setProject(&history_.project);syncTrackList();
    const auto selected=std::find_if(history_.project.clips.begin(),history_.project.clips.end(),[&](const auto& c){return c.id==timeline_->selected();});
    if(scope_->currentIndex()==0&&selected!=history_.project.clips.end()){
        const bool targetChanged=selected->track!=rangeTarget_.track;
        if(targetChanged){QSignalBlocker b(target_);target_->setCurrentIndex(target_->findData(int(selected->track)));effectTracks_={selected->track};changeRangeTarget();}
        // Cleanup can clear the display while syncTrackList already repairs the target.
        // Restore it independently, without reopening an intentionally hidden strip.
        if(hadDisplayedTrack||targetChanged)timeline_->setCurrentTrack(int(selected->track));
    }
    syncTrack();syncSelectionControls();syncSavedRanges();syncCapture();
    setWindowTitle(QString("%1LocalCut · %2").arg(dirty_?"* ":"").arg(projectFile_.isEmpty()?"未命名工程":QFileInfo(projectFile_).fileName()));
    if(build)rebuild();
}
void Editor::watchPreviewMedia()
{
    const auto& project = history_.project;
    QSet<AssetId> assetIds;
    if (source_) {
        assetIds.insert(currentAsset_);
    } else {
        for (const auto& clip : project.clips)
            if (project.isVideo(clip.track)) assetIds.insert(clip.asset);
    }
    QSet<QString> paths;
    for (const auto& asset : project.assets)
        if (assetIds.contains(asset.id) && asset.videoIndex() >= 0) paths.insert(asset.path);
    mediaWatcher_.setPaths(paths);
}

void Editor::rebuild()
{
    mediaChangeTimer_.stop();
    syncSelectionControls();syncSourceTransport();
    // This is called directly by Qt signals (stream, source, quality, history).
    // Model preparation errors must not escape into Qt's event loop or leave
    // the previous source playing under a new selection.
    try {
        watchPreviewMedia();
        const auto p=history_.project;const bool half=half_;
        if(source_){
            const auto a=p.asset(currentAsset_);const int audio=selectedAudio_.value(a.id,a.audioIndex());
            position_=std::clamp(position_,0,std::max(0,floorFrame(a.duration).value-1));sourcePositions_[a.id]=position_;
            monitorTitle_->setText("源 · "+monitorTitle_->fontMetrics().elidedText(QFileInfo(a.path).fileName(),Qt::ElideRight,std::max(80,monitorTitle_->width()-50)));monitorTitle_->setToolTip(a.path);
            if(!a.hasVideo()&&audio==-1){
                stopPreview("纯音频素材未启用音频流。\n源预览已停止；重新选择音频流可继续预览。");return;
            }
            if(a.isImage()){
                position_=0;playing_=false;preview_.setGraph([a,half]{return stillSourceGraph(a,half);},0,false);
            }else{
                Project source;source.assets.push_back(a);
                source.insert(a.id,{0},a.videoIndex()>=0?Track::Video:Track::Original,audio);source.validate();
                if(singleSourcePreviewEnabled())
                    preview_.setGraph([a,audio,half]{return sourcePreviewGraph(a,audio,half);},position_,playing_);
                else preview_.setGraph([source,half]{return sourceTimelinePreviewGraph(source,half);},position_,playing_);
            }
        }else{
            position_=std::clamp(position_,0,std::max(0,p.length().value-1));programPosition_=position_;
            monitorTitle_->setText("节目监视器");monitorTitle_->setToolTip("编辑后的时间线合成结果");
            if(p.length().value==0){stopPreview("节目时间线为空。\n导入素材并放入时间线后可预览。");return;}
            preview_.setGraph([p,half]{return projectPreviewGraph(p,half);},position_,playing_);
        }
        previewAvailable_=true;
        monitor_->pending(sourceIsImage()?QString("正在显示图片…"):QString("更新中 · 第 %1 帧").arg(position_));
        if(!source_){programPosition_=position_;timeline_->setTarget(position_);}
        syncCapture();
    }catch(const std::exception& error){
        const auto message="预览准备失败："+QString::fromUtf8(error.what());stopPreview(message);report(message);
    }
}
void Editor::stopPreview(const QString& message)
{
    playing_=false;previewAvailable_=false;
    // A null factory invalidates queued frames and releases the old consumer
    // and graph on the preview worker after its callbacks have joined.
    preview_.setGraph({},0,false);monitor_->clear(message);
    positionLabel_->setText(QString("%1预览已停止 · 保留位置 %2 帧").arg(source_?"源":"节目").arg(position_));
    if(!source_)timeline_->setPosition(position_);
    syncCapture();
}
void Editor::tick()
{
    if(closing_){if(preview_.finished()&&!export_.running()&&!capture_.running()){bool pending=false;for(auto* job:findChildren<Probe*>())pending|=job->running();if(!pending)close();}return;}
    syncCapture();
    takePreviewFrame();
}
void Editor::takePreviewFrame()
{
    if (closing_) return;
    // QWidget::update() can coalesce consecutive requests. Leave the image
    // in place until painted, but never hold up a new seek or hidden window.
    const bool visible = monitor_->isVisible() && !isMinimized() && monitor_->updatesEnabled();
    const bool awaiting = visible && monitor_->awaitingPaint(preview_.requestVersion());
    const auto f = visible && !awaiting ? preview_.nextForDisplay(frameSerial_) : preview_.latest();
    if(!f.error.isEmpty()){stopPreview("预览失败："+f.error);report(f.error);return;}
    if (awaiting || f.image.isNull() || f.serial == frameSerial_) return;
    frameSerial_ = f.serial;
    position_ = f.position;
    lastPreviewTiming_ = f.timing;
    if (lastPreviewTiming_.request) lastPreviewTiming_.uiTaken = previewClockNs();
    emit frameTaken(f.position,f.version,f.serial);
    monitor_->frame(f.image,f.position,f.version,f.serial);
    if(!source_){programPosition_=position_;timeline_->setPosition(position_,playing_);}else sourcePositions_[currentAsset_]=position_;
    if(sourceIsImage()){const auto& info=*history_.project.asset(currentAsset_).image;positionLabel_->setText(QString("静态图片 · %1×%2").arg(info.width).arg(info.height));return;}
    positionLabel_->setText(QString("%1:%2:%3  ·  第 %4 / %5 帧").arg(position_/1800,2,10,QChar('0')).arg(position_/30%60,2,10,QChar('0')).arg(position_%30,2,10,QChar('0')).arg(position_).arg(f.length));
    if(position_>=f.length-1&&playing_){playing_=false;preview_.transport(position_,false);}
}
void Editor::seek(int frame){if(!previewAvailable_||sourceIsImage())return;const int length=source_&&!currentAsset_.isNull()?floorFrame(history_.project.asset(currentAsset_).duration).value:history_.project.length().value;position_=std::clamp(frame,0,std::max(0,length-1));playing_=false;if(!source_){programPosition_=position_;timeline_->setTarget(position_);}monitor_->pending(QString("定位中 · 第 %1 帧").arg(position_));preview_.transport(position_,false);}
void Editor::selectAsset(AssetList* list)
{
    auto* item=list->currentItem();if(!item)return;const auto id=QUuid(item->data(Qt::UserRole).toString());if(id==currentAsset_)return;
    timeline_->clearTimeSelection();timeline_->setCurrentTrack(-1);
    if(source_)sourcePositions_[currentAsset_]=position_;currentAsset_=id;
    for(auto* other:{assets_,audioAssets_,imageAssets_})if(other!=list){QSignalBlocker block(other);other->setCurrentItem(nullptr);}
    syncAssetDetails();
    if(source_){position_=sourcePositions_.value(currentAsset_,0);playing_=false;rebuild();}
}
bool Editor::sourceIsImage()const
{
    if(!source_||currentAsset_.isNull())return false;
    const auto& assets=history_.project.assets;
    const auto found=std::find_if(assets.begin(),assets.end(),[&](const auto& a){return a.id==currentAsset_;});
    return found!=assets.end()&&found->isImage();
}
void Editor::syncSourceTransport()
{
    const bool enabled=!sourceIsImage();
    for(auto* button:{previousFrame_,playPause_,nextFrame_})if(button){button->setEnabled(enabled);button->setToolTip(enabled?QString():QString("源图片没有播放时长；放入时间线后调整片段时长。"));}
}
void Editor::syncAssetDetails()
{
    QSignalBlocker block(audio_);audio_->clear();
    const bool selected=!currentAsset_.isNull();
    const Asset* a=selected?&history_.project.asset(currentAsset_):nullptr;
    const bool image=a&&a->isImage();
    audio_->setVisible(!image);findChild<QLabel*>("sourceAudioLabel")->setVisible(!image);audio_->setEnabled(selected&&!image);
    audioTarget_->setEnabled(selected&&!image);findChild<QPushButton*>("insertAudio")->setEnabled(selected&&!image);
    const auto& p=history_.project;const auto video=p.firstTrack(true);const auto paired=p.tracks[int(video)].pairedAudio;
    auto* insert=findChild<QPushButton*>("insertVideo");insert->setEnabled(a&&a->hasVideo());
    insert->setText(image?"图片放入 "+p.trackName(video):"音视频放入 "+p.trackName(video)+(paired<0?" / 新音轨":" / "+p.trackName(Track(paired))));
    syncSourceTransport();
    if(!a){details_->clear();details_->setToolTip({});return;}
    if(image){
        const auto& info=*a->image;
        const auto color=info.assumedSrgb?QString("未标记颜色，按 sRGB 处理"):info.colorSpace;
        const auto description=QString("静态图片 · %1×%2\n%3 · %4%5").arg(info.width).arg(info.height).arg(info.format.toUpper(),color,info.hasAlpha?" · 透明度":"");
        details_->setText(description);details_->setToolTip(QFileInfo(a->path).fileName()+"\n"+description+"\n"+a->path);return;
    }
    audio_->addItem("不使用原声",-1);
    QString description=QString("%1\n%2 秒\n").arg(QFileInfo(a->path).fileName()).arg(double(a->duration.ticks)/timebase,0,'f',2);
    for(const auto& stream:a->streams){if(stream.video){
            const auto tag=[](const QString& value){return value.isEmpty()?QStringLiteral("未标记"):value;};
            const QString color=stream.colorSpace.isEmpty()&&stream.primaries.isEmpty()&&stream.transfer.isEmpty()
                ? QStringLiteral("色彩未标记，按 SDR BT.709")
                : QString("矩阵 %1 · 原色 %2 · 传递 %3").arg(tag(stream.colorSpace),tag(stream.primaries),tag(stream.transfer));
            const auto range = stream.colorRange == QStringLiteral("pc") ? QStringLiteral("全范围")
                : stream.colorRange == QStringLiteral("tv") ? QStringLiteral("有限范围")
                : stream.colorRange ? QStringLiteral("范围未标记") : QStringLiteral("旧工程未记录范围");
            description+=QString("%1×%2 · %3 fps\n%4 · %5 · %6 · %7\n").arg(stream.width).arg(stream.height).arg(stream.averageRate).arg(stream.codec).arg(stream.pixelFormat).arg(color,range);
        }
        else audio_->addItem(QString("流 %1 · %2 %3 · %4 · %5 Hz").arg(stream.index).arg(stream.language,stream.name,stream.layout).arg(stream.sampleRate),stream.index);}
    const int choice=selectedAudio_.value(a->id,a->audioIndex());const int row=audio_->findData(choice);
    if(row<0){selectedAudio_[a->id]=-1;report("原先选用的音频流已不存在，请重新选择音频流。");}
    audio_->setCurrentIndex(std::max(0,row));details_->setToolTip(description+"\n"+a->path);details_->setText(QString("%1 秒 · %2").arg(double(a->duration.ticks)/timebase,0,'f',2).arg(a->videoIndex()>=0?QString("%1×%2").arg(a->stream(a->videoIndex()).width).arg(a->stream(a->videoIndex()).height):"音频"));
}
void Editor::relocateAsset(const AssetId& id,const QString& path)
{
    if(closing_)return;
    if(auto previous=relocationJobs_.take(id))previous->cancel();
    auto* job=new Probe(path,this);relocationJobs_[id]=job;const auto epoch=projectEpoch_;
    const QString name=QFileInfo(path).fileName();
    const auto failed=[this,name](const QString& reason){
        report(QString("“%1”重定位失败。%2").arg(name,reason),true);
    };
    connect(job,&Probe::ready,this,[this,job,id,epoch,name,failed](Asset replacement){
        job->deleteLater();
        if(closing_||epoch!=projectEpoch_||relocationJobs_.value(id)!=job)return;
        relocationJobs_.remove(id);
        try{
            replacement.id=id;
            const bool applied=applyEdit([&](Project& candidate){
                auto asset=std::find_if(candidate.assets.begin(),candidate.assets.end(),[&](const auto& old){return old.id==id;});
                require(asset!=candidate.assets.end(),"素材已移除。");
                require(asset->kind==replacement.kind,"重定位素材类型必须保持一致。");
                *asset=replacement;
            });
            // Same-path recovery may change only the bytes. Reopen the displayed
            // dependency even when its metadata did not create an undo entry.
            const bool displayed=source_?currentAsset_==id:std::any_of(history_.project.clips.begin(),history_.project.clips.end(),[&](const auto& clip){return clip.asset==id;});
            if(!applied&&displayed)rebuild();
            report(QString("已重新定位“%1”。").arg(name));
        }catch(const std::exception& error){failed(QString::fromUtf8(error.what()));}
    });
    connect(job,&Probe::failed,this,[this,job,id,epoch,failed](const QString& error){
        job->deleteLater();
        if(closing_||epoch!=projectEpoch_||relocationJobs_.value(id)!=job)return;
        relocationJobs_.remove(id);
        failed(error);
    });
    job->start(Probe::Purpose::Relocate);
}
void Editor::selectClip(QUuid id,int track){timeline_->setCurrentTrack(track);QSignalBlocker scopeBlock(scope_);scope_->setCurrentIndex(0);effectTracks_={Track(track)};target_->setCurrentIndex(target_->findData(track));changeRangeTarget();syncTrack();const auto& c=history_.project.clip(id);QSignalBlocker block(clipGain_);clipGain_->setValue(decibels(c.gain));}
void Editor::syncTrackList(){
    const auto& p=history_.project;const auto count=p.tracks.size();
    std::vector<bool> videoTypes;for(const auto& track:p.tracks)videoTypes.push_back(track.video);
    auto live=p.trackOrder;std::sort(live.begin(),live.end());
    if(trackVideoTypes_==videoTypes&&liveTrackIds_==live)return;
    liveTrackIds_=std::move(live);trackVideoTypes_=std::move(videoTypes);
    QSignalBlocker targetBlock(target_),audioBlock(audioTarget_);
    const int oldTarget=target_->currentData().toInt(),selected=p.hasTrack(Track(oldTarget))?oldTarget:int(p.firstTrack(true)),sound=audioTarget_->currentData().toInt();
    if(!p.hasTrack(Track(oldTarget))||std::any_of(effectTracks_.begin(),effectTracks_.end(),[&](auto t){return !p.hasTrack(t);})){history_.project.range.reset();activeSavedRange_={};timeline_->setRangeLine({});}
    target_->clear();audioTarget_->clear();audioTarget_->addItem("新建音轨",-1);effectTargets_->menu()->clear();effectTrackActions_.assign(count,nullptr);
    std::erase_if(effectTracks_,[&](auto t){return !p.hasTrack(t);});if(effectTracks_.empty())effectTracks_={Track(selected)};
    for(auto id:liveTrackIds_){const int t=int(id);const auto name=p.trackName(id);target_->addItem(name,t);if(!p.isVideo(id))audioTarget_->addItem(name,t);
        auto* a=effectTargets_->menu()->addAction(name);a->setCheckable(true);effectTrackActions_[t]=a;
        connect(a,&QAction::triggered,this,[this,t](bool checked){if(!checked&&effectTracks_.size()==1){effectTrackActions_[t]->setChecked(true);report("至少保留一个效果目标。");return;}if(checked)effectTracks_.push_back(Track(t));else std::erase(effectTracks_,Track(t));std::sort(effectTracks_.begin(),effectTracks_.end());changeRangeTarget();});
    }
    const auto video=p.firstTrack(true);const auto soundTrack=p.tracks[int(video)].pairedAudio;
    findChild<QPushButton*>("insertVideo")->setText(!currentAsset_.isNull()&&p.asset(currentAsset_).isImage()?"图片放入 "+p.trackName(video):"音视频放入 "+p.trackName(video)+(soundTrack<0?" / 新音轨":" / "+p.trackName(Track(soundTrack))));
    target_->setCurrentIndex(target_->findData(selected));audioTarget_->setCurrentIndex(std::max(0,audioTarget_->findData(sound)));
    rangeTarget_.track=Track(selected);rangeTarget_.tracks=rangeTarget_.scope==RangeScope::Clip?std::vector<Track>{}:effectTracks_;timeline_->setRangeTarget(rangeTarget_);
}
void Editor::syncTrack(){syncTrackList();const int t=target_->currentData().toInt();QSignalBlocker a(trackGain_),b(clipGain_);trackGain_->setValue(decibels(history_.project.tracks[t].gain));trackGain_->setEnabled(!history_.project.isVideo(Track(t)));const auto it=std::find_if(history_.project.clips.begin(),history_.project.clips.end(),[&](const auto& c){return c.id==timeline_->selected();});clipGain_->setEnabled(it!=history_.project.clips.end()&&!history_.project.isVideo(it->track));if(it!=history_.project.clips.end())clipGain_->setValue(decibels(it->gain));timeline_->refreshTrackControls();}
void Editor::applyEffect(EffectKind kind){command([&](auto& p){if(!p.range){const auto& c=p.clip(timeline_->selected());p.selectRange({c.start,c.end()},rangeTarget_);}const double first=kind==EffectKind::Crop?crop_->value()/100.:kind==EffectKind::Volume?amplitude(volumeFirst_->value()):first_->value();const double last=kind==EffectKind::Crop?first:kind==EffectKind::Volume?(volumeAnimation_->isChecked()?amplitude(volumeLast_->value()):first):(zoomAnimation_->isChecked()?last_->value():first);p.effect(rangeTarget_,kind,first,last);});}
void Editor::importFiles(const QStringList& paths,bool arrange){if(closing_)return;pendingImports_+=paths;arrange_|=arrange;if(!probe_)nextImport();}
void Editor::cancelImports()
{
    pendingImports_.clear();
    importErrors_.clear();
    importFailures_=0;
    arrange_=false;
    auto active=probe_;
    probe_.clear();
    if(active)active->cancel();
}
void Editor::cancelProjectTasks()
{
    ++projectEpoch_;
    mediaChangeTimer_.stop();
    capture_.cancel();
    cancelImports();
    const auto previous=relocationJobs_;
    relocationJobs_.clear();
    for(const auto& job:previous)if(job)job->cancel();
}
void Editor::recordImportFailure(const QString& path,const QString& reason)
{
    const auto message=QString("“%1”导入失败。%2").arg(QFileInfo(path).fileName(),reason);
    qInfo().noquote()<<message;
    ++importFailures_;
    if(importErrors_.size()<10)importErrors_.append(message);
}
void Editor::nextImport()
{
    if(pendingImports_.isEmpty()){
        if(importFailures_){
            const auto summary=importFailures_==1?importErrors_.first():
                QString("%1 项导入失败。%2").arg(importFailures_).arg(importErrors_.first());
            report(summary,importFailures_>1);
            if(importFailures_>importErrors_.size())importErrors_.append(QString("另有 %1 项失败。").arg(importFailures_-importErrors_.size()));
            notice_->setToolTip(importErrors_.join('\n'));
            importFailures_=0;
            importErrors_.clear();
        }
        if(arrange_){arrange_=false;command([](auto& p){int at=0;for(const auto& a:p.assets){if(a.hasVideo()){p.insert(a.id,{at},p.firstTrack(true),a.audioIndex());at=p.length().value;}else p.insert(a.id,{60},std::nullopt,a.audioIndex());}});}return;
    }
    const auto path=pendingImports_.takeFirst();auto* job=new Probe(path,this);probe_=job;report("读取素材信息："+QFileInfo(path).fileName(),true);
    connect(job,&Probe::ready,this,[this,job](Asset a){
        job->deleteLater();
        if(probe_!=job)return;
        lastImportTiming_=job->timing();
        try {
            applyEdit([&](Project& p){p.assets.push_back(a);});
            // Update selection and transport only after the edit has committed.
            if(source_)sourcePositions_[currentAsset_]=position_;
            currentAsset_=a.id;
            selectedAudio_[a.id]=a.audioIndex();
            refresh(false);
            assetTabs_->setCurrentIndex(a.isImage()?2:a.videoIndex()>=0?0:1);
            noticeTimer_.stop();notice_->clear();notice_->setToolTip({});
            if(!arrange_){source_=true;playing_=false;position_=0;rebuild();}
        } catch(const std::exception& e) {
            recordImportFailure(a.path,QString::fromUtf8(e.what()));
        }
        probe_.clear();
        nextImport();
    });
    // Unsupported extensions and missing tools can fail synchronously. Returning
    // to the event loop between failures keeps large batches cancellable.
    connect(job,&Probe::failed,job,[this,job,path](const QString& error){
        job->deleteLater();
        if(probe_!=job)return;
        recordImportFailure(path,error);
        probe_.clear();
        nextImport();
    },Qt::QueuedConnection);
    job->start();
}
void Editor::replaceProject(Project project,const QString& file,bool legacy)
{
    if(closing_)return;
    cancelProjectTasks();
    {
        const QSignalBlocker block(timeline_);
        timeline_->clearSelection();
        selectAction_->trigger();
        timeline_->setPosition(0);
    }
    project.range.reset();
    history_.reset(std::move(project));
    projectFile_=file;
    saveAsRequired_=legacy;
    dirty_=playing_=source_=false;
    position_=programPosition_=0;
    currentAsset_={};
    selectedAudio_.clear();
    sourcePositions_.clear();
    lastPreviewTiming_={};
    lastImportTiming_={};
    noticeTimer_.stop();notice_->clear();notice_->setToolTip({});
    // Exports own their original snapshot and may still be cancelled from the new window state.
    exportStart_->setEnabled(false);
    if(export_.running())exportDialog_->setWindowTitle("导出节目 · 上一工程");
    else {
        exportDialog_->hide();
        exportRange_.reset();
        rangeExport_->setChecked(false);
    }
    const auto& p=history_.project;
    const auto video=p.firstTrack(true);
    const auto first=std::find_if(p.clips.begin(),p.clips.end(),[video](const auto& c){return c.track==video;});
    const QSignalBlocker scopeBlock(scope_),targetBlock(target_),audioBlock(audioTarget_);
    scope_->setCurrentIndex(0);
    effectTracks_={video};
    activeSavedRange_={};
    timeline_->setSelected(first==p.clips.end()?ClipId{}:first->id);
    rangeTarget_={RangeScope::Clip,video,timeline_->selected()};
    syncTrackList();
    target_->setCurrentIndex(target_->findData(int(video)));
    audioTarget_->setCurrentIndex(audioTarget_->findData(-1));
    rangeTarget_.track=video;
    timeline_->setRangeTarget(rangeTarget_);
    refresh();
}
void Editor::openProject(const QString& path)
{
    try {
        int version=0;
        auto project=Project::load(path,&version);
        replaceProject(std::move(project),path,version==5);
    }catch(const std::exception& e){report(QString::fromUtf8(e.what()));}
}
void Editor::save(bool as){try{QString path=projectFile_;if(path.isEmpty()||as||saveAsRequired_){if(saveAsRequired_&&!path.isEmpty())path=QDir(QFileInfo(path).absolutePath()).filePath(QFileInfo(path).completeBaseName()+"-v6.json");path=QFileDialog::getSaveFileName(this,saveAsRequired_?"另存为 v6 工程（保留原 v5 文件）":"保存工程",path,"LocalCut 工程 (*.json)");}if(path.isEmpty())return;history_.project.save(path);projectFile_=path;saveAsRequired_=false;dirty_=false;refresh(false);report("工程已保存。");}catch(const std::exception& e){report(QString::fromUtf8(e.what()));}}
bool Editor::canDiscard(){if(!dirty_)return true;const auto answer=QMessageBox::question(this,"未保存的工程","是否保存当前工程？",QMessageBox::Save|QMessageBox::Discard|QMessageBox::Cancel);if(answer==QMessageBox::Save){save();return !dirty_;}return answer==QMessageBox::Discard;}
void Editor::closeEvent(QCloseEvent* event)
{
    if(closing_){
        const auto jobs=findChildren<Probe*>();
        const bool probing=std::any_of(jobs.begin(),jobs.end(),[](const auto* job){return job->running();});
        if(preview_.finished()&&!export_.running()&&!capture_.running()&&!probing){event->accept();return;}event->ignore();return;
    }
    if(!canDiscard()){event->ignore();return;}closing_=true;setEnabled(false);cancelProjectTasks();export_.cancel();preview_.shutdown();report("正在安全停止媒体任务…");event->ignore();
}
void Editor::dragEnterEvent(QDragEnterEvent* e){if(e->mimeData()->hasUrls())e->acceptProposedAction();}
void Editor::dropEvent(QDropEvent* e){QStringList paths;for(const auto& url:e->mimeData()->urls())if(url.isLocalFile())paths<<url.toLocalFile();importFiles(paths);e->acceptProposedAction();}
void Editor::automatedCheck(const QString& directory,bool real)
{
    auto* test=new QTimer(this);test->setInterval(100);auto stage=std::make_shared<int>(0);auto attempts=std::make_shared<int>(0);
    auto rendering=std::make_shared<bool>(false);
    connect(&export_,&Export::progress,test,[rendering](int){*rendering=true;});
    const auto prefix=real?QString("real-"):QString();
    const auto cancelledTarget=QDir(directory).filePath("ui-cancel-"+QUuid::createUuid().toString(QUuid::Id128)+".mkv");
    connect(test,&QTimer::timeout,this,[this,test,stage,attempts,rendering,directory,prefix,cancelledTarget]{try{
        require(++*attempts<600,QString("GUI 自动检查超时：阶段 %1，帧 %2，时长 %3。").arg(*stage).arg(preview_.latest().position).arg(history_.project.length().value));if(importing())return;require(!history_.project.clips.empty(),"GUI 自动导入未生成片段。");
        const auto f=preview_.latest();require(f.error.isEmpty(),f.error);if(f.image.isNull())return;
        const auto firstVideo=std::find_if(history_.project.clips.begin(),history_.project.clips.end(),[](const auto& c){return c.track==Track::Video;});
        require(firstVideo!=history_.project.clips.end(),"GUI 样本缺少视频。");const int cut=firstVideo->end().value;
        if(*stage==0){require(history_.project.clips.size()>=5,"GUI 样本未完成导入。");command([&](auto& p){p.range=Range{{cut-30},{cut+30}};p.effect(Track::Video,std::nullopt,EffectKind::Zoom,1,1.25);p.effect(Track::External,std::nullopt,EffectKind::Volume,0,1);});position_=cut-1;rebuild();++*stage;}
        else if(*stage==1&&f.position==cut-1){require(grab().save(QDir(directory).filePath(prefix+"editor-window.png")),"截图失败。");preview_.transport(cut-10,true);++*stage;}
        else if(*stage==2&&f.position>=cut+5){playing_=true;const auto id=history_.project.clips.front().id;command([&](auto& p){p.remove(id);});if(history_.undo())refresh();preview_.transport(cut+30,false);++*stage;}
        else if(*stage==3&&f.position==cut+30){for(int i=0;i<60;++i)preview_.transport(i,false);preview_.transport(30,false);++*stage;}
        else if(*stage==4&&f.position==30){
            history_.project.save(QDir(directory).filePath(prefix+"demo.json"));
            export_.start(history_.project,cancelledTarget,{{0},history_.project.length()},"libx264");
            preview_.transport(0,true);++*stage;
        }
        else if(*stage==5&&*rendering){
            require(export_.running(),"关闭窗口前导出意外提前完成。");
            QFile result(QDir(directory).filePath(prefix+"ui-result.json"));require(result.open(QIODevice::WriteOnly),"无法保存 GUI 检查结果。");
            result.write(QJsonDocument(QJsonObject{{"passed",true},{"cutFrame",cut},{"position",f.position},{"requestMs",f.requestMs},{"width",f.image.width()},{"height",f.image.height()},{"cancelledOutput",QFileInfo(cancelledTarget).fileName()},{"closeDuringExport",true}}).toJson());
            test->stop();dirty_=false;close();
        }
    }catch(const std::exception& e){test->stop();QFile file(QDir(directory).filePath("ui-error.txt"));if(file.open(QIODevice::WriteOnly))file.write(e.what());dirty_=false;preview_.shutdown();QApplication::exit(1);}});test->start();
}
}
