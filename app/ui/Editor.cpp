#include "Editor.h"
#include "CheckBox.h"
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
#include <algorithm>

namespace cut {
VideoSurface::VideoSurface(QWidget* parent):QWidget(parent){setMinimumSize(480,270);setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);}
void VideoSurface::paintEvent(QPaintEvent*)
{
    QPainter p(this);p.fillRect(rect(),QColor("#080b10"));
    if(image_.isNull()){p.setPen(QColor("#768397"));p.drawText(rect().adjusted(20,20,-20,-20),Qt::AlignCenter|Qt::TextWordWrap,emptyMessage_);p.end();emit presented(position_,false);return;}
    QSize size=image_.size();size.scale(this->size(),Qt::KeepAspectRatio);QRect area(QPoint((width()-size.width())/2,(height()-size.height())/2),size);
    p.setRenderHint(QPainter::SmoothPixmapTransform);p.drawImage(area,image_);
    if(!pending_.isEmpty()){p.fillRect(QRect(0,0,width(),32),QColor(20,27,38,220));p.setPen(QColor("#f1cf74"));p.drawText(QRect(12,0,width()-24,32),Qt::AlignVCenter,pending_);}
    p.end();emit presented(position_,true);
}
void AssetList::startDrag(Qt::DropActions)
{
    if(!currentItem())return;auto* drag=new QDrag(this);auto* mime=new QMimeData;
    mime->setData("application/x-localcut-asset",currentItem()->data(Qt::UserRole).toString().toUtf8());drag->setMimeData(mime);drag->exec(Qt::CopyAction);drag->deleteLater();
}
Editor::Editor(QWidget* parent):QMainWindow(parent),export_(this)
{
    setWindowTitle("LocalCut · 一阶段原型");resize(1440,900);setAcceptDrops(true);
    setStyleSheet("QMainWindow,QWidget{background:#1b212b;color:#dce5ef;font-family:'Microsoft YaHei UI';font-size:9pt;}"
        "QToolBar,QMenuBar,QStatusBar{background:#252e3b;}QPushButton{background:#34445b;border:1px solid #455771;padding:6px 10px;border-radius:4px;}"
        "QPushButton:hover{background:#455d7a;}QPushButton:checked{background:#286b86;border-color:#70d5f2;}QPushButton:disabled{color:#8996a7;background:#293341;}"
        "QTabBar::tab{background:#252e3b;padding:8px 12px;border-bottom:2px solid #3b485e;}QTabBar::tab:selected{background:#34445b;border-bottom-color:#70d5f2;}"
        "QComboBox,QDoubleSpinBox,QListWidget{background:#161b24;border:1px solid #3b485e;padding:4px;}"
        "QDockWidget::title{background:#293344;padding:8px;}QListWidget::item{padding:9px;}QListWidget::item:selected{background:#345d85;}"
        "QProgressBar{border:1px solid #3b485e;text-align:center;}QProgressBar::chunk{background:#397d8e;}");
    auto* file=menuBar()->addMenu("文件");
    auto action=[&](QMenu* menu,const QString& text,const QKeySequence& key,auto fn){auto* a=menu->addAction(text);a->setShortcut(key);connect(a,&QAction::triggered,this,fn);return a;};
    action(file,"新建工程",QKeySequence::New,[this]{if(canDiscard()){cancelImports();history_.reset();projectFile_.clear();currentAsset_={};selectedAudio_.clear();source_=false;playing_=false;position_=0;dirty_=false;refresh();}});
    action(file,"打开工程…",QKeySequence::Open,[this]{if(canDiscard()){const auto path=QFileDialog::getOpenFileName(this,"打开工程",{},"LocalCut 工程 (*.json)");if(!path.isEmpty())openProject(path);}});
    action(file,"保存工程",QKeySequence::Save,[this]{save();});action(file,"工程另存为…",QKeySequence::SaveAs,[this]{save(true);});
    action(file,"导入素材…",QKeySequence("Ctrl+I"),[this]{importFiles(QFileDialog::getOpenFileNames(this,"导入本地音视频"));});
    action(file,"取消素材导入",{},[this]{cancelImports();report("已取消待导入素材。");});
    auto* edit=menuBar()->addMenu("编辑");
    action(edit,"撤销",QKeySequence::Undo,[this]{const auto before=history_.project;if(history_.undo())changed(before);});action(edit,"重做",QKeySequence::Redo,[this]{const auto before=history_.project;if(history_.redo())changed(before);});
    action(edit,"分割所选片段",QKeySequence("Ctrl+K"),[this]{
        if(source_){report("请切换到节目监视器并定位后，再分割时间线片段。");return;}
        command([&](auto& p){p.split(timeline_->selected(),{position_});});
    });
    action(edit,"普通删除（保留空隙）",QKeySequence::Delete,[this]{command([&](auto& p){p.remove(timeline_->selected());});});
    action(edit,"链接 / 解除链接",QKeySequence("Ctrl+L"),[this]{command([&](auto& p){p.toggleLink(timeline_->selected());});});
    auto* bar=addToolBar("播放");bar->setMovable(false);
    auto button=[&](const QString& text,auto fn){auto* b=new QPushButton(text);bar->addWidget(b);connect(b,&QPushButton::clicked,this,fn);return b;};
    button("导入",[this]{importFiles(QFileDialog::getOpenFileNames(this,"导入本地音视频"));});
    auto toggle=[this]{if(!previewAvailable_)return;playing_=!playing_;preview_.transport(position_,playing_);};
    auto shortcut=[&](const QKeySequence& key,auto fn){auto* s=new QShortcut(key,this);connect(s,&QShortcut::activated,this,fn);};
    shortcut(QKeySequence(Qt::Key_Space),toggle);shortcut(QKeySequence(Qt::Key_Left),[this]{seek(std::max(0,position_-1));});shortcut(QKeySequence(Qt::Key_Right),[this]{seek(position_+1);});
    auto setIn=[this]{if(source_){report("入出点操作用于节目时间线，请切换到节目监视器。");return;}command([&](auto& p){const int end=p.range&&p.range->end.value>position_?p.range->end.value:p.length().value;p.range=Range{{position_},{end}};});};
    auto setOut=[this]{if(source_){report("请切换到节目监视器后设置序列出点。");return;}command([&](auto& p){const int start=p.range&&p.range->start.value<=position_?p.range->start.value:0;p.range=Range{{start},{position_+1}};});};
    auto* markersMenu=menuBar()->addMenu("序列标记");
    auto addMarker=[this]{if(source_){report("M 添加序列标记：请先切换到节目监视器。");return;}command([&](auto& p){require(p.length().value>0,"时间线为空。");p.markers.push_back({QUuid::createUuid(),{position_},{}});});};
    action(markersMenu,"在节目播放头添加标记",QKeySequence("M"),addMarker);
    action(markersMenu,"两个所选标记 → 范围",{},[this]{markerRange(0);});
    action(markersMenu,"目标起点 → 所选标记",{},[this]{markerRange(-1);});
    action(markersMenu,"所选标记 → 目标终点",{},[this]{markerRange(1);});
    action(markersMenu,"在所选标记处分割所选片段",{},[this]{command([&](auto& p){const auto& ids=timeline_->selectedMarkers();require(ids.size()==1,"请选择一个序列标记。");p.split(timeline_->selected(),p.marker(ids.front()).position);});});
    action(markersMenu,"命名所选标记…",{},[this]{try{const auto& ids=timeline_->selectedMarkers();require(ids.size()==1,"请选择一个标记。");const auto m=history_.project.marker(ids.front());bool ok=false;const auto name=QInputDialog::getText(this,"标记名称","名称（可留空）",QLineEdit::Normal,m.name,&ok);if(ok)command([&](auto& p){const_cast<Marker&>(p.marker(m.id)).name=name;});}catch(const std::exception& e){report(QString::fromUtf8(e.what()));}});
    action(markersMenu,"删除所选标记",{},[this]{command([&](auto& p){const auto ids=timeline_->selectedMarkers();require(!ids.empty(),"请选择标记。");for(const auto& id:ids)p.removeMarker(id);});});
    markersMenu->addSeparator();auto* inOut=markersMenu->addMenu("辅助：入出点 I / O");
    action(inOut,"I 入点",QKeySequence("I"),setIn);action(inOut,"O 出点",QKeySequence("O"),setOut);
    button("− 时间线",[this]{timeline_->zoom(.8);});button("+ 时间线",[this]{timeline_->zoom(1.25);});
    auto* quality=new QComboBox;quality->addItems({"半尺寸预览 960×540","原尺寸预览 1920×1080"});bar->addWidget(quality);
    connect(quality,&QComboBox::currentIndexChanged,this,[this](int i){half_=i==0;rebuild();});
    auto* central=new QWidget;auto* layout=new QVBoxLayout(central);layout->setContentsMargins(8,8,8,8);
    auto* monitorControls=new QHBoxLayout;monitorTitle_=new QLabel("节目监视器 · 1080p30 / SDR BT.709");monitorTitle_->setStyleSheet("color:#7fcee5;font-weight:bold;padding:8px;");
    auto* sourceButton=new QPushButton("源素材");auto* programButton=new QPushButton("节目结果");
    sourceButton->setObjectName("sourceMonitor");programButton->setObjectName("programMonitor");
    monitorControls->addWidget(monitorTitle_,1);monitorControls->addWidget(sourceButton);monitorControls->addWidget(programButton);layout->addLayout(monitorControls);
    connect(sourceButton,&QPushButton::clicked,this,[this]{monitorMode(true);});
    connect(programButton,&QPushButton::clicked,this,[this]{monitorMode(false);});
    monitor_=new VideoSurface;layout->addWidget(monitor_,1);positionLabel_=new QLabel;rangeLabel_=new QLabel;
    auto* transport=new QHBoxLayout;transport->addStretch();
    auto transportButton=[&](const QString& text,auto fn){auto* b=new QPushButton(text);transport->addWidget(b);connect(b,&QPushButton::clicked,this,fn);return b;};
    transportButton("◀ 帧",[this]{seek(position_-1);});transportButton("播放 / 暂停",toggle)->setObjectName("playPause");transportButton("帧 ▶",[this]{seek(position_+1);});transport->addStretch();layout->addLayout(transport);
    positionLabel_->setAlignment(Qt::AlignCenter);layout->addWidget(positionLabel_);layout->addWidget(rangeLabel_);
    positionLabel_->setObjectName("monitorPosition");
    auto* markerControls=new QHBoxLayout;
    auto markerControl=[&](const QString& text,const QString& name,auto fn){auto* b=new QPushButton(text);b->setObjectName(name);markerControls->addWidget(b);connect(b,&QPushButton::clicked,this,fn);return b;};
    addMarker_=markerControl("＋ 添加标记","addMarker",addMarker);addMarker_->setToolTip("在节目播放头添加普通标记（M）；不分割片段。");
    auto* pair=markerControl("点选两点","selectMarkerPair",[this](bool on){timeline_->setPairSelection(on);});pair->setCheckable(true);pair->setToolTip("开启后依次点击两个菱形即可多选；再次点击取消选择。");
    rangeFromMarkers_=markerControl("用所选两点建立范围","rangeFromMarkers",[this]{markerRange(0);});
    markerControl("清除范围","clearRange",[this]{command([](auto& p){p.range.reset();});});
    auto* more=new QToolButton;more->setText("更多 ▾");more->setMenu(markersMenu);more->setPopupMode(QToolButton::InstantPopup);markerControls->addWidget(more);markerControls->addStretch();layout->addLayout(markerControls);
    markerHelp_=new QLabel;markerHelp_->setObjectName("markerHelp");markerHelp_->setWordWrap(true);layout->addWidget(markerHelp_);
    timeline_=new Timeline;layout->addWidget(timeline_);setCentralWidget(central);
    auto* follow=button("跟随：开 · 回到播放头",[this]{timeline_->resumeFollow();});
    connect(timeline_,&Timeline::followChanged,this,[follow](bool on){follow->setText(on?"跟随：开 · 回到播放头":"跟随已暂停 · 回到播放头");});
    connect(timeline_,&Timeline::seek,this,[this](int f){if(source_){sourcePositions_[currentAsset_]=position_;source_=false;playing_=false;position_=programPosition_=f;rebuild();}else seek(f);});
    connect(timeline_,&Timeline::markerMoved,this,[this](QUuid id,int f){command([&](auto& p){p.moveMarker(id,{f});});});
    connect(timeline_,&Timeline::markersSelected,this,&Editor::syncMarkerControls);
    connect(timeline_,&Timeline::selectedClip,this,&Editor::selectClip);
    connect(timeline_,&Timeline::moved,this,[this](QUuid id,int start){command([&](auto& p){p.move(id,{start});});});
    connect(timeline_,&Timeline::trimmed,this,[this](QUuid id,int start,int end){command([&](auto& p){p.trim(id,{start},{end});});});
    connect(timeline_,&Timeline::assetDropped,this,[this](QUuid id,int at,int track){command([&](auto& p){p.insert(id,{at},Track(track),selectedAudio_.value(id,p.asset(id).audioIndex()));});});
    auto* binDock=new QDockWidget("素材区",this);auto* bin=new QWidget;auto* binLayout=new QVBoxLayout(bin);
    assetTabs_=new QTabWidget;assetTabs_->setObjectName("assetTabs");binLayout->addWidget(assetTabs_,1);
    assets_=new AssetList;assets_->setObjectName("videoAssets");assets_->setDragEnabled(true);assetTabs_->addTab(assets_,"视频 (0)");
    audioAssets_=new AssetList;audioAssets_->setObjectName("audioAssets");audioAssets_->setDragEnabled(true);assetTabs_->addTab(audioAssets_,"音频 (0)");
    details_=new QLabel("拖入视频或音频。\n不会预转码或扫描整段素材。");details_->setWordWrap(true);binLayout->addWidget(details_);
    audio_=new QComboBox;audio_->setObjectName("sourceAudio");binLayout->addWidget(new QLabel("选用的原音频流（源预览 / 新插入片段）"));binLayout->addWidget(audio_);
    connect(assets_,&QListWidget::currentItemChanged,this,[this]{selectAsset(assets_);});
    connect(audioAssets_,&QListWidget::currentItemChanged,this,[this]{selectAsset(audioAssets_);});
    connect(assetTabs_,&QTabWidget::currentChanged,this,[this](int index){selectAsset(index==0?assets_:audioAssets_);});
    connect(audio_,&QComboBox::currentIndexChanged,this,[this]{if(!currentAsset_.isNull()){selectedAudio_[currentAsset_]=audio_->currentData().toInt();if(source_)rebuild();}});
    placement_=new QComboBox;placement_->setObjectName("insertPlacement");placement_->addItems({"放在节目播放头","追加到序列末尾"});binLayout->addWidget(placement_);
    audioTarget_=new QComboBox;audioTarget_->setObjectName("audioTarget");audioTarget_->addItem("A1 原声",1);audioTarget_->addItem("A2 外部音频",2);audioTarget_->setCurrentIndex(1);binLayout->addWidget(audioTarget_);
    auto* insertVideo=new QPushButton("音视频放入 V1 / A1");insertVideo->setObjectName("insertVideo");binLayout->addWidget(insertVideo);connect(insertVideo,&QPushButton::clicked,this,[this]{insertAsset(false);});
    auto* insertAudio=new QPushButton("仅音频放入所选音轨");insertAudio->setObjectName("insertAudio");binLayout->addWidget(insertAudio);connect(insertAudio,&QPushButton::clicked,this,[this]{insertAsset(true);});
    auto* trackLimit=new QLabel("当前只有 A1 / A2；重叠会拒绝插入。\n拖到音轨也只插入选用的音频流。");trackLimit->setWordWrap(true);binLayout->addWidget(trackLimit);
    auto* relocate=new QPushButton("重定位所选素材…");binLayout->addWidget(relocate);
    connect(relocate,&QPushButton::clicked,this,[this]{if(currentAsset_.isNull())return;const auto file=QFileDialog::getOpenFileName(this,"重定位素材");if(!file.isEmpty())relocateAsset(currentAsset_,file);});
    binDock->setWidget(bin);addDockWidget(Qt::LeftDockWidgetArea,binDock);binDock->setMinimumWidth(240);
    auto* effectDock=new QDockWidget("范围效果与混音",this);auto* panel=new QWidget;auto* form=new QFormLayout(panel);
    target_=new QComboBox;target_->addItems({"V1 视频","A1 原声","A2 外部音频"});form->addRow("目标轨道",target_);onlyClip_=new CheckBox("仅作用于所选片段");form->addRow(onlyClip_);
    connect(target_,&QComboBox::currentIndexChanged,this,[this]{syncTrack();syncMarkerControls();});connect(onlyClip_,&QCheckBox::toggled,this,&Editor::syncMarkerControls);
    auto spin=[](double min,double max,double value,double step){auto* s=new QDoubleSpinBox;s->setRange(min,max);s->setDecimals(3);s->setSingleStep(step);s->setValue(value);return s;};
    first_=spin(0,4,1,.1);last_=spin(0,4,1,.1);crop_=spin(0,.48,.1,.01);
    crop_->setObjectName("cropAmount");
    form->addRow("起点值（倍率）",first_);form->addRow("终点值（线性）",last_);
    auto* zoom=new QPushButton("应用范围缩放 / 更新");form->addRow(zoom);connect(zoom,&QPushButton::clicked,this,[this]{applyEffect(EffectKind::Zoom);});
    form->addRow("四边裁剪比例",crop_);auto* cropButton=new QPushButton("应用范围裁剪 / 更新");form->addRow(cropButton);connect(cropButton,&QPushButton::clicked,this,[this]{applyEffect(EffectKind::Crop);});
    auto* volume=new QPushButton("应用范围音量 / 淡入淡出");form->addRow(volume);connect(volume,&QPushButton::clicked,this,[this]{applyEffect(EffectKind::Volume);});
    mute_=new CheckBox("静音 M");solo_=new CheckBox("独奏 S");lock_=new CheckBox("锁定编辑");form->addRow(mute_);form->addRow(solo_);form->addRow(lock_);
    trackGain_=spin(0,8,1,.1);clipGain_=spin(0,8,1,.1);form->addRow("轨道增益",trackGain_);form->addRow("所选片段增益",clipGain_);
    auto updateTrack=[this]{const int t=target_->currentIndex();command([&](auto& p){p.tracks[t]={mute_->isChecked(),solo_->isChecked(),lock_->isChecked(),trackGain_->value()};});};
    connect(mute_,&QCheckBox::clicked,this,updateTrack);connect(solo_,&QCheckBox::clicked,this,updateTrack);connect(lock_,&QCheckBox::clicked,this,updateTrack);connect(trackGain_,&QDoubleSpinBox::editingFinished,this,updateTrack);
    connect(clipGain_,&QDoubleSpinBox::editingFinished,this,[this]{command([&](auto& p){auto& c=p.clip(timeline_->selected());require(c.track!=Track::Video,"请选择音频片段。");require(!p.tracks[int(c.track)].locked,"轨道已锁定。");c.gain=clipGain_->value();});});
    codec_=new QComboBox;codec_->addItems({"H.264 · libx264","AV1 · NVENC"});form->addRow("对照导出",codec_);
    rangeExport_=new CheckBox("仅导出当前范围（全部活动轨道）");form->addRow(rangeExport_);
    auto* output=new QPushButton("导出为 MKV…");form->addRow(output);
    connect(output,&QPushButton::clicked,this,[this]{try{const auto& p=history_.project;require(p.length().value>0,"时间线为空。");if(rangeExport_->isChecked())require(p.range.has_value(),"请先用标记或入出点建立范围。");auto range=rangeExport_->isChecked()?*p.range:Range{{0},p.length()};const auto file=QFileDialog::getSaveFileName(this,"导出新文件",{},"Matroska (*.mkv)",nullptr,QFileDialog::DontConfirmOverwrite);if(file.isEmpty())return;export_.start(p,file.endsWith(".mkv",Qt::CaseInsensitive)?file:file+".mkv",range,codec_->currentIndex()==0?"libx264":"av1_nvenc");report("正在导出启动时的工程快照…");}catch(const std::exception& e){report(QString::fromUtf8(e.what()));}});
    progress_=new QProgressBar;form->addRow(progress_);auto* cancel=new QPushButton("取消导出");form->addRow(cancel);connect(cancel,&QPushButton::clicked,&export_,&Export::cancel);
    connect(&export_,&Export::progress,progress_,&QProgressBar::setValue);connect(&export_,&Export::done,this,[this](const QString& path,const QString& error){report(error.isEmpty()?"导出完成："+path:error);});
    effectDock->setWidget(panel);addDockWidget(Qt::RightDockWidgetArea,effectDock);effectDock->setMinimumWidth(290);
    notice_=new QLabel("就绪 · 工程固定为 1080p30 SDR，降低预览尺寸不改变导出。");notice_->setWordWrap(true);statusBar()->addWidget(notice_,1);
    connect(&timer_,&QTimer::timeout,this,&Editor::tick);timer_.start(16);refresh(false);
}
void Editor::report(const QString& text){notice_->setText(text);notice_->setToolTip(text);}
void Editor::command(const std::function<void(Project&)>& edit)
{
    try{const auto before=history_.project;if(history_.apply(edit))changed(before);}catch(const std::exception& e){report(QString::fromUtf8(e.what()));syncTrack();}
}
void Editor::changed(const Project& before)
{
    dirty_=true;const auto& after=history_.project;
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
    if(before.sameRender(after,true)){const auto p=after;const bool half=half_;preview_.updateAudio(p,[p,half]{return projectGraph(p,half);},position_,playing_);monitor_->pending("正在更新声音 · 保留上一张有效画面");}
    else rebuild();
}
void Editor::monitorMode(bool source)
{
    if(source==source_||(source&&currentAsset_.isNull()))return;
    if(source_)sourcePositions_[currentAsset_]=position_;else programPosition_=position_;
    source_=source;position_=source?sourcePositions_.value(currentAsset_,0):programPosition_;playing_=false;rebuild();
}
void Editor::markerRange(int edge){command([&](auto& p){p.markerRange(timeline_->selectedMarkers(),edge,Track(target_->currentIndex()),onlyClip_->isChecked()?std::optional<ClipId>(timeline_->selected()):std::nullopt);});}
void Editor::syncMarkerControls()
{
    const auto& ids=timeline_->selectedMarkers();QStringList points;
    for(const auto& id:ids)points<<QString::number(history_.project.marker(id).position.value);
    addMarker_->setEnabled(!source_&&history_.project.length().value>0);
    rangeFromMarkers_->setEnabled(ids.size()==2);
    markerHelp_->setText(QString("%1开启「点选两点」→ 点击两个菱形 → 建立范围。已选 %2/2%3\n范围操作目标：%4 · %5（右侧可更改）；清除范围保留标记。")
        .arg(source_?"先切回节目添加标记；":"定位后添加标记；").arg(ids.size()).arg(points.isEmpty()?QString():"（第 "+points.join("、")+" 帧）")
        .arg(target_->currentText(),onlyClip_->isChecked()?"仅所选片段":"整条轨道"));
}
void Editor::insertAsset(bool audioOnly)
{
    if(currentAsset_.isNull()){report("请先选择素材。");return;}
    const int at=placement_->currentIndex()==1?history_.project.length().value:(source_?programPosition_:position_);
    const auto before=history_.project.clips.size();const auto target=audioOnly?Track(audioTarget_->currentData().toInt()):Track::Video;
    command([&](auto& p){const auto& a=p.asset(currentAsset_);p.insert(a.id,{at},target,selectedAudio_.value(a.id,a.audioIndex()));});
    if(history_.project.clips.size()>before)report(QString("已%1放入 %2，第 %3 帧。").arg(audioOnly?"仅音频":"音视频",target==Track::Video?"V1 / A1":target==Track::Original?"A1":"A2").arg(at));
}
void Editor::refresh(bool build)
{
    QSignalBlocker block(assets_),audioBlock(audioAssets_);assets_->clear();audioAssets_->clear();
    for(const auto& a:history_.project.assets){const bool video=a.videoIndex()>=0;auto* list=video?assets_:audioAssets_;const auto count=std::count_if(a.streams.begin(),a.streams.end(),[](const auto& s){return !s.video;});auto* item=new QListWidgetItem(QString("%1 %2%3").arg(video?"▣":"♫",QFileInfo(a.path).fileName(),video?QString(" · %1 音频流").arg(count):QString()),list);item->setData(Qt::UserRole,a.id.toString());item->setToolTip(a.path);if(a.id==currentAsset_)list->setCurrentItem(item);}
    assetTabs_->setTabText(0,QString("视频 (%1)").arg(assets_->count()));assetTabs_->setTabText(1,QString("音频 (%1)").arg(audioAssets_->count()));
    if(!currentAsset_.isNull()&&std::none_of(history_.project.assets.begin(),history_.project.assets.end(),[&](const auto& a){return a.id==currentAsset_;}))currentAsset_={};
    syncAssetDetails();timeline_->setProject(&history_.project);syncTrack();syncMarkerControls();
    auto r=history_.project.range;
    rangeLabel_->setText(r?QString("序列范围 [%1, %2) · 最后包含帧 %3 · %4 帧").arg(r->start.value).arg(r->end.value).arg(r->end.value-1).arg(r->end.value-r->start.value):"尚无范围 · 在下方添加标记，再选两个点建立范围。");
    setWindowTitle(QString("%1LocalCut · %2").arg(dirty_?"* ":"").arg(projectFile_.isEmpty()?"未命名工程":QFileInfo(projectFile_).fileName()));
    if(build)rebuild();
}
void Editor::rebuild()
{
    syncMarkerControls();
    // This is called directly by Qt signals (stream, source, quality, history).
    // Model preparation errors must not escape into Qt's event loop or leave
    // the previous source playing under a new selection.
    try {
        const auto p=history_.project;const bool half=half_;
        if(source_){
            const auto a=p.asset(currentAsset_);const int audio=selectedAudio_.value(a.id,a.audioIndex());
            position_=std::clamp(position_,0,std::max(0,floorFrame(a.duration).value-1));sourcePositions_[a.id]=position_;
            monitorTitle_->setText("源监视器 · "+QFileInfo(a.path).fileName());
            if(a.videoIndex()<0&&audio==-1){
                stopPreview("纯音频素材未启用音频流。\n源预览已停止；重新选择音频流可继续预览。");return;
            }
            Project source;source.assets.push_back(a);
            source.insert(a.id,{0},a.videoIndex()>=0?Track::Video:Track::External,audio);source.validate();
            preview_.setGraph([source,half]{return projectGraph(source,half);},position_,playing_);
        }else{
            position_=std::clamp(position_,0,std::max(0,p.length().value-1));programPosition_=position_;
            monitorTitle_->setText("节目监视器 · 1080p30 / SDR BT.709");
            if(p.length().value==0){stopPreview("节目时间线为空。\n导入素材并放入时间线后可预览。");return;}
            preview_.setGraph([p,half]{return projectGraph(p,half);},position_,playing_);
        }
        previewAvailable_=true;
        monitor_->pending(QString("正在更新 %1 · 目标第 %2 帧，仍显示上一张有效画面").arg(source_?"源素材":"节目",QString::number(position_)));
        if(!source_){programPosition_=position_;timeline_->setTarget(position_);}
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
}
void Editor::tick()
{
    if(closing_){if(preview_.finished()&&!export_.running()){bool pending=false;for(auto* job:findChildren<Probe*>())pending|=job->running();if(!pending)close();}return;}
    const auto f=preview_.latest();if(!f.error.isEmpty()){stopPreview("预览失败："+f.error);report(f.error);return;}
    if(f.image.isNull()||f.serial==frameSerial_)return;frameSerial_=f.serial;position_=f.position;monitor_->frame(f.image,f.position);
    if(!source_){programPosition_=position_;timeline_->setPosition(position_,playing_);}else sourcePositions_[currentAsset_]=position_;
    positionLabel_->setText(QString("%1:%2:%3  ·  第 %4 / %5 帧  ·  %6×%7").arg(position_/1800,2,10,QChar('0')).arg(position_/30%60,2,10,QChar('0')).arg(position_%30,2,10,QChar('0')).arg(position_).arg(f.length).arg(f.image.width()).arg(f.image.height()));
    if(position_>=f.length-1&&playing_){playing_=false;preview_.transport(position_,false);}
}
void Editor::seek(int frame){if(!previewAvailable_)return;const int length=source_&&!currentAsset_.isNull()?floorFrame(history_.project.asset(currentAsset_).duration).value:history_.project.length().value;position_=std::clamp(frame,0,std::max(0,length-1));playing_=false;if(!source_){programPosition_=position_;timeline_->setTarget(position_);}monitor_->pending(QString("定位中 · 目标第 %1 帧，仍显示上一张有效画面").arg(position_));preview_.transport(position_,false);}
void Editor::selectAsset(AssetList* list)
{
    auto* item=list->currentItem();if(!item)return;const auto id=QUuid(item->data(Qt::UserRole).toString());if(id==currentAsset_)return;
    if(source_)sourcePositions_[currentAsset_]=position_;currentAsset_=id;
    {QSignalBlocker block(list==assets_?audioAssets_:assets_);(list==assets_?audioAssets_:assets_)->setCurrentItem(nullptr);}
    syncAssetDetails();
    if(source_){position_=sourcePositions_.value(currentAsset_,0);playing_=false;rebuild();}
}
void Editor::syncAssetDetails()
{
    QSignalBlocker block(audio_);audio_->clear();
    if(currentAsset_.isNull()){details_->setText("请选择素材查看信息。");return;}
    const auto& a=history_.project.asset(currentAsset_);audio_->addItem("不使用原声",-1);
    QString description=QString("当前素材：%1\n%2 秒\n").arg(QFileInfo(a.path).fileName()).arg(double(a.duration.ticks)/timebase,0,'f',2);
    for(const auto& s:a.streams){if(s.video)description+=QString("%1×%2 · %3 fps\n%4 · %5 · %6\n").arg(s.width).arg(s.height).arg(s.averageRate).arg(s.codec).arg(s.pixelFormat).arg(s.transfer.isEmpty()?"色彩未标记，按 SDR BT.709":s.transfer);
        else audio_->addItem(QString("流 %1 · %2 %3 · %4 · %5 Hz").arg(s.index).arg(s.language,s.name,s.layout).arg(s.sampleRate),s.index);}
    const int selected=selectedAudio_.value(a.id,a.audioIndex());const int row=audio_->findData(selected);
    if(row<0){selectedAudio_[a.id]=-1;report("原先选用的音频流已不存在，请重新选择音频流。");}
    audio_->setCurrentIndex(std::max(0,row));details_->setText(description);
}
void Editor::relocateAsset(const AssetId& id,const QString& path)
{
    auto* job=new Probe(path,this);
    connect(job,&Probe::ready,this,[this,job,id](Asset a){command([&](auto& p){a.id=id;auto it=std::find_if(p.assets.begin(),p.assets.end(),[&](const auto& old){return old.id==id;});require(it!=p.assets.end(),"素材已移除。");*it=a;});job->deleteLater();});
    connect(job,&Probe::failed,this,[this,job](const QString& error){report(error);job->deleteLater();});job->start();
}
void Editor::selectClip(QUuid id,int track){target_->setCurrentIndex(track);syncTrack();const auto& c=history_.project.clip(id);QSignalBlocker block(clipGain_);clipGain_->setValue(c.gain);}
void Editor::syncTrack(){const int t=target_->currentIndex();const auto& s=history_.project.tracks[t];QSignalBlocker a(mute_),b(solo_),c(lock_),d(trackGain_),gain(clipGain_);mute_->setChecked(s.muted);solo_->setChecked(s.solo);lock_->setChecked(s.locked);trackGain_->setValue(s.gain);mute_->setEnabled(t>0);solo_->setEnabled(t>0);trackGain_->setEnabled(t>0);
    const auto& clips=history_.project.clips;const auto selected=std::find_if(clips.begin(),clips.end(),[&](const auto& clip){return clip.id==timeline_->selected();});clipGain_->setEnabled(selected!=clips.end()&&selected->track!=Track::Video);if(selected!=clips.end())clipGain_->setValue(selected->gain);
}
void Editor::applyEffect(EffectKind kind){command([&](auto& p){const auto selected=onlyClip_->isChecked()?std::optional<ClipId>(timeline_->selected()):std::nullopt;p.effect(Track(target_->currentIndex()),selected,kind,kind==EffectKind::Crop?crop_->value():first_->value(),kind==EffectKind::Crop?crop_->value():last_->value());});}
void Editor::importFiles(const QStringList& paths,bool arrange){pendingImports_+=paths;arrange_|=arrange;if(!probe_)nextImport();}
void Editor::cancelImports(){pendingImports_.clear();arrange_=false;probe_.clear();for(auto* job:findChildren<Probe*>())job->cancel();}
void Editor::nextImport()
{
    if(pendingImports_.isEmpty()){
        if(arrange_){arrange_=false;command([](auto& p){int at=0;for(const auto& a:p.assets){if(a.videoIndex()>=0){p.insert(a.id,{at},Track::Video,a.audioIndex());at=p.length().value;}else p.insert(a.id,{60},Track::External,a.audioIndex());}});}return;
    }
    const auto path=pendingImports_.takeFirst();auto* job=new Probe(path,this);probe_=job;report("读取素材信息："+QFileInfo(path).fileName());
    connect(job,&Probe::ready,this,[this,job](Asset a){if(probe_!=job){job->deleteLater();return;}command([&](auto& p){p.assets.push_back(a);});currentAsset_=a.id;selectedAudio_[a.id]=a.audioIndex();refresh(false);assetTabs_->setCurrentIndex(a.videoIndex()>=0?0:1);
        if(!arrange_){source_=true;playing_=false;position_=0;rebuild();}probe_.clear();job->deleteLater();nextImport();});
    connect(job,&Probe::failed,this,[this,job](const QString& error){if(probe_!=job){job->deleteLater();return;}report(error);probe_.clear();job->deleteLater();nextImport();});job->start();
}
void Editor::openProject(const QString& path){try{auto p=Project::load(path);cancelImports();history_.reset(std::move(p));currentAsset_={};selectedAudio_.clear();projectFile_=path;dirty_=false;source_=false;position_=0;playing_=false;refresh();}catch(const std::exception& e){report(QString::fromUtf8(e.what()));}}
void Editor::save(bool as){try{QString path=projectFile_;if(path.isEmpty()||as)path=QFileDialog::getSaveFileName(this,"保存工程",path,"LocalCut 工程 (*.json)");if(path.isEmpty())return;history_.project.save(path);projectFile_=path;dirty_=false;refresh(false);report("工程已保存。");}catch(const std::exception& e){report(QString::fromUtf8(e.what()));}}
bool Editor::canDiscard(){if(!dirty_)return true;const auto answer=QMessageBox::question(this,"未保存的工程","是否保存当前工程？",QMessageBox::Save|QMessageBox::Discard|QMessageBox::Cancel);if(answer==QMessageBox::Save){save();return !dirty_;}return answer==QMessageBox::Discard;}
void Editor::closeEvent(QCloseEvent* event)
{
    if(closing_){
        const auto jobs=findChildren<Probe*>();
        const bool probing=std::any_of(jobs.begin(),jobs.end(),[](const auto* job){return job->running();});
        if(preview_.finished()&&!export_.running()&&!probing){event->accept();return;}event->ignore();return;
    }
    if(!canDiscard()){event->ignore();return;}closing_=true;pendingImports_.clear();for(auto* job:findChildren<Probe*>())job->cancel();probe_.clear();export_.cancel();preview_.shutdown();report("正在安全停止媒体任务…");event->ignore();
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
        require(++*attempts<600,"GUI 自动检查超时。");if(importing())return;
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
