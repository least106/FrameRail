#include "Editor.h"
#include "CheckBox.h"
#include "ComboBox.h"
#include "ToolIcons.h"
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
VideoSurface::VideoSurface(QWidget* parent):QWidget(parent){setMinimumSize(480,270);setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);}
void VideoSurface::paintEvent(QPaintEvent*)
{
    QPainter p(this);p.fillRect(rect(),QColor("#080b10"));
    if(image_.isNull()){p.setPen(QColor("#768397"));p.drawText(rect().adjusted(20,20,-20,-20),Qt::AlignCenter|Qt::TextWordWrap,emptyMessage_);p.end();emit presented(position_,false);return;}
    QSize size=image_.size();size.scale(this->size(),Qt::KeepAspectRatio);QRect area(QPoint((width()-size.width())/2,(height()-size.height())/2),size);
    p.setRenderHint(QPainter::SmoothPixmapTransform);p.drawImage(area,image_);
    if(!pending_.isEmpty()){p.fillRect(QRect(0,0,width(),32),QColor(20,27,38,220));p.setPen(QColor("#f1cf74"));p.drawText(QRect(12,0,width()-24,32),Qt::AlignVCenter,pending_);}
    p.end();presentedPosition_=position_;targetAwaitingPaint_=false;emit presented(position_,true);
}
Editor::Editor(QWidget* parent):QMainWindow(parent),export_(this)
{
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
    action(file,"新建工程",QKeySequence::New,[this]{if(canDiscard()){
        cancelCapture();cancelImports();history_.reset();projectFile_.clear();currentAsset_={};selectedAudio_.clear();sourcePositions_.clear();source_=false;playing_=false;position_=programPosition_=0;dirty_=false;
        QSignalBlocker scopeBlock(scope_),targetBlock(target_);scope_->setCurrentIndex(0);target_->setCurrentIndex(0);effectTracks_={Track::Video};activeSavedRange_={};
        timeline_->setSelected({});rangeTarget_={RangeScope::Clip,Track::Video,{}};timeline_->setRangeTarget(rangeTarget_);refresh();
    }});
    action(file,"打开工程…",QKeySequence::Open,[this]{if(canDiscard()){const auto path=QFileDialog::getOpenFileName(this,"打开工程",{},"LocalCut 工程 (*.json)");if(!path.isEmpty())openProject(path);}});
    action(file,"保存工程",QKeySequence::Save,[this]{save();});action(file,"工程另存为…",QKeySequence::SaveAs,[this]{save(true);});
    action(file,"导入素材…",QKeySequence("Ctrl+I"),[this]{importFiles(QFileDialog::getOpenFileNames(this,"导入本地音视频"));});
    action(file,"取消素材导入",{},[this]{cancelImports();report("已取消待导入素材。");});
    auto* edit=menuBar()->addMenu("编辑");
    // History stores model ranges, but the current UI target is not serialized.
    // Never restore a range from another target while undoing actual edits.
    auto restoreHistory=[this](bool redo){const auto before=history_.project;if(redo?history_.redo():history_.undo()){
        const bool active=before.range.has_value()||history_.project.range.has_value();history_.project.range.reset();changed(before);
        if(active)report("已恢复编辑，请重新选择活动区间。");
    }};
    action(edit,"撤销",QKeySequence::Undo,[restoreHistory]{restoreHistory(false);});action(edit,"重做",QKeySequence::Redo,[restoreHistory]{restoreHistory(true);});
    action(edit,"分割所选片段",QKeySequence("Ctrl+K"),[this]{
        if(source_){report("请切换到节目监视器并定位后，再分割时间线片段。");return;}
        command([&](auto& p){p.split(timeline_->selected(),{position_});});
    });
    action(edit,"普通删除（保留空隙）",QKeySequence::Delete,[this]{command([&](auto& p){p.remove(timeline_->selected());});});
    linkAction_=action(edit,"链接音视频",QKeySequence("Ctrl+L"),[this]{command([&](auto& p){p.toggleLink(timeline_->selected());});});linkAction_->setObjectName("toggleLink");
    auto* help=menuBar()->addMenu("帮助");
    action(help,"编辑操作…",QKeySequence("F1"),[this]{QMessageBox::information(this,"编辑操作","选择 V：单击片段/下方区间，拖动片段移动，边缘修剪；区间条可跨空隙拖选。\n剃刀 C：点击片段分割，遵循音视频链接和锁定。\n序列标记 B：点击标尺添加全局点，拖动菱形移动；M 在节目播放头添加。\nEscape 返回选择工具。点击播放头手柄可在任意工具中定位。\n保存当前范围可反复调用；重叠范围的同类效果在本次范围内替换。\n截图锁定当前源/节目帧，生成全尺寸 BT.709 PNG。\n目标边界或标记变化后须重新选择区间；保存范围和已应用效果保留。\n高级两点范围：Ctrl 选择两个标记后使用“更多”。\n素材右键可复制或查看完整路径。");});
    action(help,"工程信息…",{},[this]{QMessageBox::information(this,"工程信息","当前原型：1920×1080 / 30 fps / SDR BT.709 / 48 kHz 双声道。\n预览尺寸不改变导出；HDR/10-bit 输入尚不支持。\n固定 V1 / A1 / A2，当前仅 MKV 输出。同轨重叠会拒绝。\n范围效果限所选片段或目标轨道；范围导出包含该时间段的全部活动轨道。");});
    auto* bar=addToolBar("播放");bar->setMovable(false);
    auto button=[&](const QString& text,auto fn){auto* b=new QPushButton(text);bar->addWidget(b);connect(b,&QPushButton::clicked,this,fn);return b;};
    button("导入",[this]{importFiles(QFileDialog::getOpenFileNames(this,"导入本地音视频"));});
    auto toggle=[this]{if(!previewAvailable_)return;playing_=!playing_;preview_.transport(position_,playing_);};
    auto shortcut=[&](const QKeySequence& key,auto fn){auto* s=new QShortcut(key,this);connect(s,&QShortcut::activated,this,fn);};
    shortcut(QKeySequence(Qt::Key_Space),toggle);shortcut(QKeySequence(Qt::Key_Left),[this]{seek(std::max(0,position_-1));});shortcut(QKeySequence(Qt::Key_Right),[this]{seek(position_+1);});
    auto setIn=[this]{if(source_){report("入出点操作用于节目时间线，请切换到节目监视器。");return;}command([&](auto& p){const int end=p.range&&p.range->end.value>position_?p.range->end.value:p.length().value;p.selectRange({{position_},{end}},rangeTarget_);});};
    auto setOut=[this]{if(source_){report("请切换到节目监视器后设置序列出点。");return;}command([&](auto& p){const int start=p.range&&p.range->start.value<=position_?p.range->start.value:0;p.selectRange({{start},{position_+1}},rangeTarget_);});};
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
    auto* quality=new ComboBox;quality->setObjectName("previewQuality");quality->setMaximumWidth(170);quality->setToolTip("预览尺寸；不改变最终输出");quality->addItems({"预览 1/2","预览完整"});bar->addWidget(quality);
    connect(quality,&QComboBox::currentIndexChanged,this,[this](int i){half_=i==0;rebuild();});
    auto* central=new QWidget;auto* layout=new QVBoxLayout(central);layout->setContentsMargins(8,8,8,8);
    auto* monitorControls=new QHBoxLayout;monitorTitle_=new QLabel("节目监视器");monitorTitle_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);monitorTitle_->setStyleSheet("color:#7fcee5;font-weight:bold;padding:8px;");
    auto* sourceButton=new QPushButton("源素材");auto* programButton=new QPushButton("节目结果");
    sourceButton->setObjectName("sourceMonitor");programButton->setObjectName("programMonitor");
    monitorControls->addWidget(monitorTitle_,1);monitorControls->addWidget(sourceButton);monitorControls->addWidget(programButton);layout->addLayout(monitorControls);
    connect(sourceButton,&QPushButton::clicked,this,[this]{monitorMode(true);});
    connect(programButton,&QPushButton::clicked,this,[this]{monitorMode(false);});
    monitor_=new VideoSurface;layout->addWidget(monitor_,1);positionLabel_=new QLabel;rangeLabel_=new QLabel;
    auto* transport=new QHBoxLayout;transport->addStretch();
    auto transportButton=[&](const QString& text,auto fn){auto* b=new QPushButton(text);transport->addWidget(b);connect(b,&QPushButton::clicked,this,fn);return b;};
    transportButton("◀ 帧",[this]{seek(position_-1);});transportButton("播放 / 暂停",toggle)->setObjectName("playPause");transportButton("帧 ▶",[this]{seek(position_+1);});captureButton_=transportButton("截取节目帧",[this]{captureCurrentFrame();});captureButton_->setObjectName("captureFrame");captureButton_->setIcon(toolIcon(ToolIcon::Camera));captureButton_->setShortcut(QKeySequence("Ctrl+Shift+E"));transport->addStretch();layout->addLayout(transport);
    positionLabel_->setAlignment(Qt::AlignCenter);layout->addWidget(positionLabel_);
    positionLabel_->setObjectName("monitorPosition");
    auto* markerControls=new QHBoxLayout;
    auto* tools=new QActionGroup(this);tools->setExclusive(true);
    auto tool=[&](const QString& text,const QString& key,Timeline::Tool mode,ToolIcon icon,const QString& name){
        auto* a=new QAction(toolIcon(icon),text,this);a->setCheckable(true);a->setShortcut(QKeySequence(key));a->setToolTip(text+" ("+key+")");tools->addAction(a);addAction(a);
        auto* b=new QToolButton;b->setObjectName(name);b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);b->setIconSize({20,20});b->setDefaultAction(a);markerControls->addWidget(b);
        connect(a,&QAction::triggered,this,[this,mode]{timeline_->setTool(mode);});return a;
    };
    auto* select=tool("选择","V",Timeline::Tool::Select,ToolIcon::Select,"selectTool");select->setChecked(true);
    tool("剃刀","C",Timeline::Tool::Razor,ToolIcon::Razor,"razorTool");tool("序列标记","B",Timeline::Tool::Marker,ToolIcon::Marker,"markerTool");
    shortcut(QKeySequence(Qt::Key_Escape),[select]{select->trigger();});
    auto* link=new QToolButton;link->setObjectName("linkButton");link->setDefaultAction(linkAction_);link->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);markerControls->addWidget(link);
    auto* clear=new QToolButton;clear->setObjectName("clearRange");clear->setIcon(toolIcon(ToolIcon::Clear));clear->setToolTip("清除活动范围，保留标记");clear->setAccessibleName("清除活动范围");markerControls->addWidget(clear);connect(clear,&QToolButton::clicked,this,[this]{command([](auto& p){p.range.reset();});});
    auto* more=new QToolButton;more->setText("更多 ▾");more->setMenu(markersMenu);more->setPopupMode(QToolButton::InstantPopup);markerControls->addWidget(more);markerControls->addStretch();layout->addLayout(markerControls);
    rangeLabel_->setObjectName("rangeSummary");rangeLabel_->setToolTip("单击片段中的区间，或拖选下方连续区间。右侧设置范围目标；F1 查看帮助。");auto* rangeRow=new QHBoxLayout;savedRanges_=new ComboBox;savedRanges_->setObjectName("savedRanges");savedRanges_->setMaximumWidth(235);savedRanges_->setMinimumWidth(200);savedRanges_->setMinimumContentsLength(7);rangeRow->addWidget(savedRanges_);
    auto* storeRange=new QToolButton;storeRange->setObjectName("saveRange");storeRange->setText("保存范围");storeRange->setToolTip("保存当前范围及明确目标，可与其他范围重叠");rangeRow->addWidget(storeRange);rangeRow->addWidget(rangeLabel_,1);layout->addLayout(rangeRow);
    connect(storeRange,&QToolButton::clicked,this,[this]{saveCurrentRange();});connect(savedRanges_,&QComboBox::activated,this,[this](int row){if(row>0)activateSavedRange(savedRanges_->itemData(row).toUuid());else{activeSavedRange_={};command([](auto& p){p.range.reset();});}});
    action(markersMenu,"所选两点 → 保存范围",{},[this]{saveCurrentRange(true);});
    action(markersMenu,"更新所选保存范围为当前选择",{},[this]{command([&](auto& p){p.updateRange(activeSavedRange_,rangeTarget_);});});
    action(markersMenu,"重命名保存范围…",{},[this]{try{const auto value=history_.project.savedRange(activeSavedRange_);bool ok=false;const auto name=QInputDialog::getText(this,"范围名称","名称",QLineEdit::Normal,value.name,&ok);if(ok)command([&](auto& p){p.renameRange(value.id,name);});}catch(const std::exception& e){report(QString::fromUtf8(e.what()));}});
    action(markersMenu,"删除保存范围",{},[this]{command([&](auto& p){p.removeRange(activeSavedRange_);});});
    action(markersMenu,"按活动范围边界分割",{},[this]{monitorMode(false);command([&](auto& p){p.splitRange(rangeTarget_);});});
    timeline_=new Timeline;layout->addWidget(timeline_);setCentralWidget(central);
    auto* follow=button("跟随播放头",[this]{timeline_->resumeFollow();});follow->setToolTip("手动滚动会暂停跟随；点击返回播放头并恢复跟随。");
    connect(timeline_,&Timeline::followChanged,this,[follow](bool on){follow->setText(on?"跟随播放头":"回到播放头");});
    connect(timeline_,&Timeline::seek,this,[this](int f){if(source_){sourcePositions_[currentAsset_]=position_;source_=false;playing_=false;position_=programPosition_=f;rebuild();}else seek(f);});
    connect(timeline_,&Timeline::markerMoved,this,[this](QUuid id,int f){command([&](auto& p){p.moveMarker(id,{f});});});
    connect(timeline_,&Timeline::markerAdded,this,[this](int f){monitorMode(false);command([&](auto& p){require(p.length().value>0&&f<=p.length().value,"标记位置超出节目时间线。");p.markers.push_back({QUuid::createUuid(),{f},{}});});});
    connect(timeline_,&Timeline::splitRequested,this,[this](QUuid id,int f){monitorMode(false);command([&](auto& p){p.split(id,{f});});});
    connect(timeline_,&Timeline::rangePicked,this,[this](int start,int end){command([&](auto& p){p.selectRange({{start},{end}},rangeTarget_);});if(history_.project.range==Range{{start},{end}})report("就绪");});
    connect(timeline_,&Timeline::interactionRejected,this,&Editor::report);
    connect(timeline_,&Timeline::markersSelected,this,&Editor::syncSelectionControls);
    connect(timeline_,&Timeline::selectedClip,this,&Editor::selectClip);
    connect(timeline_,&Timeline::moved,this,[this](QUuid id,int start){command([&](auto& p){p.move(id,{start});});});
    connect(timeline_,&Timeline::trimmed,this,[this](QUuid id,int start,int end){command([&](auto& p){p.trim(id,{start},{end});});});
    connect(timeline_,&Timeline::assetDropped,this,[this](QUuid id,int at,int track){command([&](auto& p){p.insert(id,{at},Track(track),selectedAudio_.value(id,p.asset(id).audioIndex()));});});
    auto* binDock=new QDockWidget("素材区",this);auto* bin=new QWidget;auto* binLayout=new QVBoxLayout(bin);
    assetTabs_=new QTabWidget;assetTabs_->setObjectName("assetTabs");binLayout->addWidget(assetTabs_,1);
    assets_=new AssetList;assets_->setObjectName("videoAssets");assets_->setDragEnabled(true);assetTabs_->addTab(assets_,"视频 (0)");
    audioAssets_=new AssetList;audioAssets_->setObjectName("audioAssets");audioAssets_->setDragEnabled(true);assetTabs_->addTab(audioAssets_,"音频 (0)");
    details_=new QLabel;details_->setWordWrap(true);details_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);binLayout->addWidget(details_);
    audio_=new ComboBox;audio_->setObjectName("sourceAudio");audio_->setToolTip("源预览与新插入片段使用的音频流；流与左右声道不同。");binLayout->addWidget(new QLabel("原音频流"));binLayout->addWidget(audio_);
    connect(assets_,&QListWidget::currentItemChanged,this,[this]{selectAsset(assets_);});
    connect(audioAssets_,&QListWidget::currentItemChanged,this,[this]{selectAsset(audioAssets_);});
    connect(assetTabs_,&QTabWidget::currentChanged,this,[this](int index){selectAsset(index==0?assets_:audioAssets_);});
    connect(audio_,&QComboBox::currentIndexChanged,this,[this]{if(!currentAsset_.isNull()){selectedAudio_[currentAsset_]=audio_->currentData().toInt();if(source_)rebuild();}});
    placement_=new ComboBox;placement_->setObjectName("insertPlacement");placement_->addItems({"放在节目播放头","追加到序列末尾"});binLayout->addWidget(placement_);
    audioTarget_=new ComboBox;audioTarget_->setObjectName("audioTarget");audioTarget_->addItem("A1 原声",1);audioTarget_->addItem("A2 外部音频",2);audioTarget_->setCurrentIndex(1);binLayout->addWidget(audioTarget_);
    auto* insertVideo=new QPushButton("音视频放入 V1 / A1");insertVideo->setObjectName("insertVideo");binLayout->addWidget(insertVideo);connect(insertVideo,&QPushButton::clicked,this,[this]{insertAsset(false);});
    auto* insertAudio=new QPushButton("仅音频放入所选音轨");insertAudio->setObjectName("insertAudio");binLayout->addWidget(insertAudio);connect(insertAudio,&QPushButton::clicked,this,[this]{insertAsset(true);});
    insertAudio->setToolTip("从当前视频或纯音频素材提取选用音流，只插入所选音轨。拖到音轨也可完成此操作。");
    auto* relocate=new QPushButton("重定位所选素材…");binLayout->addWidget(relocate);
    connect(relocate,&QPushButton::clicked,this,[this]{if(currentAsset_.isNull())return;const auto file=QFileDialog::getOpenFileName(this,"重定位素材");if(!file.isEmpty())relocateAsset(currentAsset_,file);});
    binDock->setWidget(bin);addDockWidget(Qt::LeftDockWidgetArea,binDock);binDock->setMinimumWidth(240);
    auto* effectDock=new QDockWidget("范围效果与混音",this);auto* panel=new QWidget;auto* form=new QFormLayout(panel);
    scope_=new ComboBox;scope_->setObjectName("rangeScope");scope_->addItems({"所选片段","目标轨道","序列边界"});scope_->setToolTip("区间按显示轨道派生，可选择空隙；效果只写入明确勾选的目标。锁定轨道可选范围，写入时检查。");form->addRow("范围目标",scope_);
    target_=new ComboBox;target_->setObjectName("targetTrack");target_->addItems({"V1 视频","A1 原声","A2 外部音频"});form->addRow("显示 / 混音轨",target_);
    effectTargets_=new QToolButton;effectTargets_->setObjectName("effectTargets");effectTargets_->setPopupMode(QToolButton::InstantPopup);auto* targetMenu=new QMenu(effectTargets_);effectTargets_->setMenu(targetMenu);
    for(int t=0;t<3;++t){auto* a=targetMenu->addAction(t==0?"V1 视频":t==1?"A1 原声":"A2 外部音频");a->setCheckable(true);a->setChecked(t==0);effectTrackActions_[t]=a;
        connect(a,&QAction::triggered,this,[this,t](bool checked){if(!checked&&effectTracks_.size()==1){effectTrackActions_[t]->setChecked(true);report("至少保留一个效果目标。");return;}
            if(checked)effectTracks_.push_back(Track(t));else std::erase(effectTracks_,Track(t));std::sort(effectTracks_.begin(),effectTracks_.end());changeRangeTarget();});
    }form->addRow("效果 / 分割目标",effectTargets_);
    connect(target_,&QComboBox::currentIndexChanged,this,[this]{syncTrack();changeRangeTarget();});connect(scope_,&QComboBox::currentIndexChanged,this,&Editor::changeRangeTarget);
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
    codec_=new ComboBox;codec_->addItems({"H.264 · libx264","AV1 · NVENC"});form->addRow("对照导出",codec_);
    rangeExport_=new CheckBox("仅导出节目范围（全部活动轨道）");form->addRow(rangeExport_);
    auto* output=new QPushButton("导出为 MKV…");form->addRow(output);
    connect(output,&QPushButton::clicked,this,[this]{try{const auto& p=history_.project;require(p.length().value>0,"时间线为空。");if(rangeExport_->isChecked())require(p.range.has_value(),"请先选择时间线区间。");auto range=rangeExport_->isChecked()?*p.range:Range{{0},p.length()};const auto file=QFileDialog::getSaveFileName(this,"导出新文件",{},"Matroska (*.mkv)",nullptr,QFileDialog::DontConfirmOverwrite);if(file.isEmpty())return;export_.start(p,file.endsWith(".mkv",Qt::CaseInsensitive)?file:file+".mkv",range,codec_->currentIndex()==0?"libx264":"av1_nvenc");report("正在导出启动时的工程快照…");}catch(const std::exception& e){report(QString::fromUtf8(e.what()));}});
    progress_=new QProgressBar;form->addRow(progress_);auto* cancel=new QPushButton("取消导出");form->addRow(cancel);connect(cancel,&QPushButton::clicked,&export_,&Export::cancel);
    connect(&export_,&Export::progress,progress_,&QProgressBar::setValue);connect(&export_,&Export::done,this,[this](const QString& path,const QString& error){report(error.isEmpty()?"导出完成："+path:error);});
    effectDock->setWidget(panel);addDockWidget(Qt::RightDockWidgetArea,effectDock);effectDock->setMinimumWidth(290);
    notice_=new QLabel("就绪");notice_->setWordWrap(true);statusBar()->addWidget(notice_,1);
    action(file,"取消当前帧截图",{},[this]{capture_.cancel();});
    connect(&capture_,&FrameCapture::done,this,[this](QString path,QString error,QString label,int frame,double ms){if(captureEpoch_==projectEpoch_){report(error.isEmpty()?QString("%1 · 第 %2 帧截图已保存：%3").arg(label).arg(frame).arg(path):error);emit frameCaptured(path,error,label,frame,ms);}syncCapture();});
    connect(&timer_,&QTimer::timeout,this,&Editor::tick);timer_.start(16);refresh(false);
}
void Editor::report(const QString& text){notice_->setText(text);notice_->setToolTip(text);}
void Editor::command(const std::function<void(Project&)>& edit)
{
    try{const auto before=history_.project;if(history_.apply([&](auto& p){edit(p);if(before.regions(rangeTarget_)!=p.regions(rangeTarget_))p.range.reset();}))changed(before);}catch(const std::exception& e){report(QString::fromUtf8(e.what()));syncTrack();}
}
void Editor::changed(const Project& before)
{
    dirty_=true;const auto& after=history_.project;
    if(before.regions(rangeTarget_)!=after.regions(rangeTarget_)){
        const bool active=before.range.has_value()||after.range.has_value();history_.project.range.reset();
        if(active)report("区间边界已变化，请重新选择区间。");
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
    if(before.sameRender(after,true)){const auto p=after;const bool half=half_;preview_.updateAudio(p,[p,half]{return projectGraph(p,half);},position_,playing_);monitor_->pending("正在更新声音…");}
    else rebuild();
}
void Editor::monitorMode(bool source)
{
    if(source==source_||(source&&currentAsset_.isNull()))return;
    if(source_)sourcePositions_[currentAsset_]=position_;else programPosition_=position_;
    source_=source;position_=source?sourcePositions_.value(currentAsset_,0):programPosition_;playing_=false;rebuild();
}
void Editor::markerRange(int edge){command([&](auto& p){p.selectRange(p.markerSpan(timeline_->selectedMarkers(),edge,rangeTarget_),rangeTarget_);});}
void Editor::syncSelectionControls()
{
    const auto& p=history_.project;const auto selected=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id==timeline_->selected();});
    const bool linked=selected!=p.clips.end()&&!selected->link.isNull();
    linkAction_->setEnabled(selected!=p.clips.end());linkAction_->setText(linked?"解除链接":"链接音视频");linkAction_->setIcon(toolIcon(linked?ToolIcon::Unlink:ToolIcon::Link));linkAction_->setToolTip(linked?"解除音视频链接 (Ctrl+L)；不会分割片段":"链接同源对齐的音视频 (Ctrl+L)");
    QStringList names;for(auto track:rangeTarget_.targets())names<<(track==Track::Video?"V1":track==Track::Original?"A1":"A2");
    effectTargets_->setText(names.join(" + ")+" ▾");effectTargets_->setEnabled(scope_->currentIndex()!=0);effectTargets_->setToolTip("明确效果/分割目标；显示轨道切换不会替代这些目标。");
    for(int t=0;t<3;++t)effectTrackActions_[t]->setChecked(std::find(effectTracks_.begin(),effectTracks_.end(),Track(t))!=effectTracks_.end());
    const auto prefix=scope_->currentText()+" · "+names.join(" + ");
    rangeLabel_->setText(p.range?QString("%1 · [%2, %3) · %4 秒").arg(prefix).arg(p.range->start.value).arg(p.range->end.value).arg((p.range->end.value-p.range->start.value)/30.0,0,'f',2):prefix+(scope_->currentIndex()==0&&selected==p.clips.end()?" · 请选择片段":" · 未选区间"));
}
void Editor::changeRangeTarget()
{
    const RangeTarget target{RangeScope(scope_->currentIndex()),Track(target_->currentIndex()),scope_->currentIndex()==0?timeline_->selected():ClipId{},scope_->currentIndex()==0?std::vector<Track>{}:effectTracks_};
    if(target!=rangeTarget_){
        const bool active=history_.project.range.has_value();history_.project.range.reset();rangeTarget_=target;timeline_->setRangeTarget(target);
        if(active)report("范围目标已变化，请重新选择区间。");
    }
    syncSelectionControls();
}
void Editor::syncSavedRanges()
{
    QSignalBlocker block(savedRanges_);savedRanges_->clear();savedRanges_->addItem("临时选择 / 保存范围",QUuid{});
    int row=0;
    for(const auto& r:history_.project.savedRanges){const auto issue=history_.project.savedRangeIssue(r);const auto name=r.name.isEmpty()?"未命名范围":r.name;
        savedRanges_->addItem(QString("%1%2 [%3,%4)").arg(issue.isEmpty()?"":"失效 · ",name).arg(r.span.start.value).arg(r.span.end.value),r.id);
        const int i=savedRanges_->count()-1;savedRanges_->setItemData(i,issue.isEmpty()?"切换只激活本范围；保存范围可互相重叠。":issue,Qt::ToolTipRole);if(r.id==activeSavedRange_)row=i;
    }
    if(!row)activeSavedRange_={};savedRanges_->setCurrentIndex(row);
}
void Editor::saveCurrentRange(bool fromMarkers)
{
    SavedRangeId id;command([&](auto& p){if(fromMarkers)p.selectRange(p.markerSpan(timeline_->selectedMarkers(),0,rangeTarget_),rangeTarget_);id=p.saveRange(rangeTarget_,QString("范围 %1").arg(p.savedRanges.size()+1));});
    if(!id.isNull()&&std::any_of(history_.project.savedRanges.begin(),history_.project.savedRanges.end(),[&](const auto& r){return r.id==id;})){activeSavedRange_=id;syncSavedRanges();report("范围已保存；可从列表切换，重叠范围会同时保留。");}
}
void Editor::activateSavedRange(const SavedRangeId& id)
{
    try{const auto value=history_.project.savedRange(id);activeSavedRange_=id;const auto issue=history_.project.savedRangeIssue(value);
        if(!issue.isEmpty()){history_.project.range.reset();syncSelectionControls();timeline_->setProject(&history_.project);syncSavedRanges();report("保存范围失效："+issue);return;}
        QSignalBlocker a(scope_),b(target_);scope_->setCurrentIndex(int(value.target.scope));target_->setCurrentIndex(int(value.target.track));effectTracks_=value.target.targets();
        if(value.target.scope==RangeScope::Clip)timeline_->setSelected(value.target.clip);
        rangeTarget_=value.target;timeline_->setRangeTarget(rangeTarget_);command([&](auto& p){p.activateRange(id);});syncTrack();syncSelectionControls();report("已激活保存范围；效果仅作用于明确目标，导出仍为节目范围。");
    }catch(const std::exception& e){report(QString::fromUtf8(e.what()));}
}
void Editor::syncCapture()
{
    if(!captureButton_)return;QString reason;
    if(capture_.running())reason="正在生成已锁定的全尺寸帧；可在文件菜单取消。";
    else if(!previewAvailable_)reason="当前预览为空或发生错误，无法截图。";
    else if(source_&&(currentAsset_.isNull()||history_.project.asset(currentAsset_).videoIndex()<0))reason="纯音频源没有视频帧。";
    else if(!source_&&history_.project.length().value==0)reason="节目序列为空。";
    captureButton_->setEnabled(reason.isEmpty());captureButton_->setText(source_?"截取源帧":"截取节目帧");
    captureButton_->setToolTip(reason.isEmpty()?QString("%1；锁定当前帧并暂停，保存全尺寸 PNG (Ctrl+Shift+E)").arg(source_?"当前源视频帧":"当前节目合成帧"):reason);
}
void Editor::cancelCapture(){++projectEpoch_;capture_.cancel();}
void Editor::captureCurrentFrame(const QString& requestedFile)
{
    try{
        syncCapture();require(captureButton_->isEnabled(),captureButton_->toolTip());const auto requestEpoch=projectEpoch_;
        CaptureRequest request;request.project=history_.project;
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
        require(requestEpoch==projectEpoch_,"工程已关闭，截图已取消。");captureEpoch_=requestEpoch;capture_.start(std::move(request),path);syncCapture();report("等待目标帧 · 正在生成锁定快照的全尺寸 PNG…");
    }catch(const std::exception& e){report(QString::fromUtf8(e.what()));}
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
    const auto labels=assetLabels(history_.project.assets);
    for(const auto& a:history_.project.assets){auto* list=a.videoIndex()>=0?assets_:audioAssets_;const auto label=labels.value(a.id);auto* item=new QListWidgetItem(label.name,list);
        item->setData(Qt::UserRole,a.id.toString());item->setData(ContextRole,label.context);item->setData(PathRole,a.path);item->setData(InstanceRole,label.instance);item->setToolTip(a.path);item->setData(Qt::AccessibleTextRole,label.name+" "+label.context);
        if(a.id==currentAsset_)list->setCurrentItem(item);
    }
    assetTabs_->setTabText(0,QString("视频 (%1)").arg(assets_->count()));assetTabs_->setTabText(1,QString("音频 (%1)").arg(audioAssets_->count()));
    if(!currentAsset_.isNull()&&std::none_of(history_.project.assets.begin(),history_.project.assets.end(),[&](const auto& a){return a.id==currentAsset_;}))currentAsset_={};
    syncAssetDetails();timeline_->setProject(&history_.project);syncTrack();syncSelectionControls();syncSavedRanges();syncCapture();
    setWindowTitle(QString("%1LocalCut · %2").arg(dirty_?"* ":"").arg(projectFile_.isEmpty()?"未命名工程":QFileInfo(projectFile_).fileName()));
    if(build)rebuild();
}
void Editor::rebuild()
{
    syncSelectionControls();
    // This is called directly by Qt signals (stream, source, quality, history).
    // Model preparation errors must not escape into Qt's event loop or leave
    // the previous source playing under a new selection.
    try {
        const auto p=history_.project;const bool half=half_;
        if(source_){
            const auto a=p.asset(currentAsset_);const int audio=selectedAudio_.value(a.id,a.audioIndex());
            position_=std::clamp(position_,0,std::max(0,floorFrame(a.duration).value-1));sourcePositions_[a.id]=position_;
            monitorTitle_->setText("源 · "+monitorTitle_->fontMetrics().elidedText(QFileInfo(a.path).fileName(),Qt::ElideRight,std::max(80,monitorTitle_->width()-50)));monitorTitle_->setToolTip(a.path);
            if(a.videoIndex()<0&&audio==-1){
                stopPreview("纯音频素材未启用音频流。\n源预览已停止；重新选择音频流可继续预览。");return;
            }
            Project source;source.assets.push_back(a);
            source.insert(a.id,{0},a.videoIndex()>=0?Track::Video:Track::External,audio);source.validate();
            preview_.setGraph([source,half]{return projectGraph(source,half);},position_,playing_);
        }else{
            position_=std::clamp(position_,0,std::max(0,p.length().value-1));programPosition_=position_;
            monitorTitle_->setText("节目监视器");monitorTitle_->setToolTip("编辑后的时间线合成结果");
            if(p.length().value==0){stopPreview("节目时间线为空。\n导入素材并放入时间线后可预览。");return;}
            preview_.setGraph([p,half]{return projectGraph(p,half);},position_,playing_);
        }
        previewAvailable_=true;
        monitor_->pending(QString("更新中 · 第 %1 帧").arg(position_));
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
    syncCapture();const auto f=preview_.latest();if(!f.error.isEmpty()){stopPreview("预览失败："+f.error);report(f.error);return;}
    if(f.image.isNull()||f.serial==frameSerial_)return;frameSerial_=f.serial;position_=f.position;monitor_->frame(f.image,f.position);
    if(!source_){programPosition_=position_;timeline_->setPosition(position_,playing_);}else sourcePositions_[currentAsset_]=position_;
    positionLabel_->setText(QString("%1:%2:%3  ·  第 %4 / %5 帧").arg(position_/1800,2,10,QChar('0')).arg(position_/30%60,2,10,QChar('0')).arg(position_%30,2,10,QChar('0')).arg(position_).arg(f.length));
    if(position_>=f.length-1&&playing_){playing_=false;preview_.transport(position_,false);}
}
void Editor::seek(int frame){if(!previewAvailable_)return;const int length=source_&&!currentAsset_.isNull()?floorFrame(history_.project.asset(currentAsset_).duration).value:history_.project.length().value;position_=std::clamp(frame,0,std::max(0,length-1));playing_=false;if(!source_){programPosition_=position_;timeline_->setTarget(position_);}monitor_->pending(QString("定位中 · 第 %1 帧").arg(position_));preview_.transport(position_,false);}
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
    audio_->setEnabled(!currentAsset_.isNull());if(currentAsset_.isNull()){details_->clear();details_->setToolTip({});return;}
    const auto& a=history_.project.asset(currentAsset_);audio_->addItem("不使用原声",-1);
    QString description=QString("%1\n%2 秒\n").arg(QFileInfo(a.path).fileName()).arg(double(a.duration.ticks)/timebase,0,'f',2);
    for(const auto& s:a.streams){if(s.video)description+=QString("%1×%2 · %3 fps\n%4 · %5 · %6\n").arg(s.width).arg(s.height).arg(s.averageRate).arg(s.codec).arg(s.pixelFormat).arg(s.transfer.isEmpty()?"色彩未标记，按 SDR BT.709":s.transfer);
        else audio_->addItem(QString("流 %1 · %2 %3 · %4 · %5 Hz").arg(s.index).arg(s.language,s.name,s.layout).arg(s.sampleRate),s.index);}
    const int selected=selectedAudio_.value(a.id,a.audioIndex());const int row=audio_->findData(selected);
    if(row<0){selectedAudio_[a.id]=-1;report("原先选用的音频流已不存在，请重新选择音频流。");}
    audio_->setCurrentIndex(std::max(0,row));details_->setToolTip(description+"\n"+a.path);details_->setText(QString("%1 秒 · %2").arg(double(a.duration.ticks)/timebase,0,'f',2).arg(a.videoIndex()>=0?QString("%1×%2").arg(a.stream(a.videoIndex()).width).arg(a.stream(a.videoIndex()).height):"音频"));
}
void Editor::relocateAsset(const AssetId& id,const QString& path)
{
    auto* job=new Probe(path,this);
    connect(job,&Probe::ready,this,[this,job,id](Asset a){command([&](auto& p){a.id=id;auto it=std::find_if(p.assets.begin(),p.assets.end(),[&](const auto& old){return old.id==id;});require(it!=p.assets.end(),"素材已移除。");*it=a;});job->deleteLater();});
    connect(job,&Probe::failed,this,[this,job](const QString& error){report(error);job->deleteLater();});job->start();
}
void Editor::selectClip(QUuid id,int track){if(scope_->currentIndex()==0)effectTracks_={Track(track)};target_->setCurrentIndex(track);changeRangeTarget();syncTrack();const auto& c=history_.project.clip(id);QSignalBlocker block(clipGain_);clipGain_->setValue(c.gain);}
void Editor::syncTrack(){const int t=target_->currentIndex();const auto& s=history_.project.tracks[t];QSignalBlocker a(mute_),b(solo_),c(lock_),d(trackGain_),gain(clipGain_);mute_->setChecked(s.muted);solo_->setChecked(s.solo);lock_->setChecked(s.locked);trackGain_->setValue(s.gain);mute_->setEnabled(t>0);solo_->setEnabled(t>0);trackGain_->setEnabled(t>0);
    const auto& clips=history_.project.clips;const auto selected=std::find_if(clips.begin(),clips.end(),[&](const auto& clip){return clip.id==timeline_->selected();});clipGain_->setEnabled(selected!=clips.end()&&selected->track!=Track::Video);if(selected!=clips.end())clipGain_->setValue(selected->gain);
}
void Editor::applyEffect(EffectKind kind){command([&](auto& p){p.effect(rangeTarget_,kind,kind==EffectKind::Crop?crop_->value():first_->value(),kind==EffectKind::Crop?crop_->value():last_->value());});}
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
void Editor::openProject(const QString& path){try{
    auto p=Project::load(path);p.range.reset();cancelCapture();cancelImports();history_.reset(std::move(p));currentAsset_={};selectedAudio_.clear();sourcePositions_.clear();projectFile_=path;dirty_=false;source_=false;position_=programPosition_=0;playing_=false;
    QSignalBlocker scopeBlock(scope_),targetBlock(target_);scope_->setCurrentIndex(0);target_->setCurrentIndex(0);effectTracks_={Track::Video};activeSavedRange_={};
    const auto& clips=history_.project.clips;const auto first=std::find_if(clips.begin(),clips.end(),[](const auto& c){return c.track==Track::Video;});
    timeline_->setSelected(first==clips.end()?ClipId{}:first->id);rangeTarget_={RangeScope::Clip,Track::Video,timeline_->selected()};timeline_->setRangeTarget(rangeTarget_);refresh();
}catch(const std::exception& e){report(QString::fromUtf8(e.what()));}}
void Editor::save(bool as){try{QString path=projectFile_;if(path.isEmpty()||as)path=QFileDialog::getSaveFileName(this,"保存工程",path,"LocalCut 工程 (*.json)");if(path.isEmpty())return;history_.project.save(path);projectFile_=path;dirty_=false;refresh(false);report("工程已保存。");}catch(const std::exception& e){report(QString::fromUtf8(e.what()));}}
bool Editor::canDiscard(){if(!dirty_)return true;const auto answer=QMessageBox::question(this,"未保存的工程","是否保存当前工程？",QMessageBox::Save|QMessageBox::Discard|QMessageBox::Cancel);if(answer==QMessageBox::Save){save();return !dirty_;}return answer==QMessageBox::Discard;}
void Editor::closeEvent(QCloseEvent* event)
{
    if(closing_){
        const auto jobs=findChildren<Probe*>();
        const bool probing=std::any_of(jobs.begin(),jobs.end(),[](const auto* job){return job->running();});
        if(preview_.finished()&&!export_.running()&&!capture_.running()&&!probing){event->accept();return;}event->ignore();return;
    }
    if(!canDiscard()){event->ignore();return;}closing_=true;pendingImports_.clear();for(auto* job:findChildren<Probe*>())job->cancel();probe_.clear();cancelCapture();export_.cancel();preview_.shutdown();report("正在安全停止媒体任务…");event->ignore();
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
