#include "Editor.h"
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
#include <algorithm>

namespace cut {
VideoSurface::VideoSurface(QWidget* parent):QWidget(parent){setMinimumSize(480,270);setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);}
void VideoSurface::paintEvent(QPaintEvent*)
{
    QPainter p(this);p.fillRect(rect(),QColor("#080b10"));
    if(image_.isNull()){p.setPen(QColor("#768397"));p.drawText(rect(),Qt::AlignCenter,"导入素材并拖到时间线\n\n节目监视器显示编辑后的结果");return;}
    QSize size=image_.size();size.scale(this->size(),Qt::KeepAspectRatio);QRect area(QPoint((width()-size.width())/2,(height()-size.height())/2),size);
    p.setRenderHint(QPainter::SmoothPixmapTransform);p.drawImage(area,image_);
}
void AssetList::startDrag(Qt::DropActions)
{
    if(!currentItem())return;auto* drag=new QDrag(this);auto* mime=new QMimeData;
    mime->setData("application/x-localcut-asset",currentItem()->data(Qt::UserRole).toString().toUtf8());drag->setMimeData(mime);drag->exec(Qt::CopyAction);drag->deleteLater();
}
Editor::Editor(QWidget* parent):QMainWindow(parent),export_(this)
{
    setWindowTitle("LocalCut · 一阶段原型");resize(1440,900);setAcceptDrops(true);
    setStyleSheet("QMainWindow,QWidget{background:#1b212b;color:#dce5ef;font-family:'Microsoft YaHei UI';font-size:12px;}"
        "QToolBar,QMenuBar,QStatusBar{background:#252e3b;}QPushButton{background:#34445b;border:1px solid #455771;padding:6px 10px;border-radius:4px;}"
        "QPushButton:hover{background:#455d7a;}QComboBox,QDoubleSpinBox,QListWidget{background:#161b24;border:1px solid #3b485e;padding:4px;}"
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
    action(edit,"撤销",QKeySequence::Undo,[this]{if(history_.undo()){dirty_=true;refresh();}});action(edit,"重做",QKeySequence::Redo,[this]{if(history_.redo()){dirty_=true;refresh();}});
    action(edit,"分割所选片段",QKeySequence("Ctrl+K"),[this]{
        if(source_){report("请切换到节目监视器并定位后，再分割时间线片段。");return;}
        command([&](auto& p){p.split(timeline_->selected(),{position_});});
    });
    action(edit,"普通删除（保留空隙）",QKeySequence::Delete,[this]{command([&](auto& p){p.remove(timeline_->selected());});});
    action(edit,"链接 / 解除链接",QKeySequence("Ctrl+L"),[this]{command([&](auto& p){p.toggleLink(timeline_->selected());});});
    auto* bar=addToolBar("播放");bar->setMovable(false);
    auto button=[&](const QString& text,auto fn){auto* b=new QPushButton(text);bar->addWidget(b);connect(b,&QPushButton::clicked,this,fn);return b;};
    button("导入",[this]{importFiles(QFileDialog::getOpenFileNames(this,"导入本地音视频"));});
    button("◀ 帧",[this]{seek(std::max(0,position_-1));});
    auto toggle=[this]{playing_=!playing_;preview_.transport(position_,playing_);};
    button("播放 / 暂停",toggle);button("帧 ▶",[this]{seek(position_+1);});
    auto shortcut=[&](const QKeySequence& key,auto fn){auto* s=new QShortcut(key,this);connect(s,&QShortcut::activated,this,fn);};
    shortcut(QKeySequence(Qt::Key_Space),toggle);shortcut(QKeySequence(Qt::Key_Left),[this]{seek(std::max(0,position_-1));});shortcut(QKeySequence(Qt::Key_Right),[this]{seek(position_+1);});
    auto setIn=[this]{if(source_){report("入出点操作用于节目时间线，请切换到节目监视器。");return;}command([&](auto& p){const int end=p.range&&p.range->end.value>position_?p.range->end.value:p.length().value;p.range=Range{{position_},{end}};});};
    auto setOut=[this]{if(source_){report("请切换到节目监视器后设置序列出点。");return;}command([&](auto& p){const int start=p.range&&p.range->start.value<=position_?p.range->start.value:0;p.range=Range{{start},{position_+1}};});};
    button("I 入点",setIn);button("O 出点",setOut);shortcut(QKeySequence("I"),setIn);shortcut(QKeySequence("O"),setOut);
    button("清除范围",[this]{command([](auto& p){p.range.reset();});});
    button("− 时间线",[this]{timeline_->zoom(.8);});button("+ 时间线",[this]{timeline_->zoom(1.25);});
    auto* quality=new QComboBox;quality->addItems({"半尺寸预览 960×540","原尺寸预览 1920×1080"});bar->addWidget(quality);
    connect(quality,&QComboBox::currentIndexChanged,this,[this](int i){half_=i==0;rebuild();});
    auto* central=new QWidget;auto* layout=new QVBoxLayout(central);layout->setContentsMargins(8,8,8,8);
    auto* monitorControls=new QHBoxLayout;monitorTitle_=new QLabel("节目监视器 · 1080p30 / SDR BT.709");monitorTitle_->setStyleSheet("color:#7fcee5;font-weight:bold;padding:8px;");
    auto* sourceButton=new QPushButton("源素材");auto* programButton=new QPushButton("节目结果");
    sourceButton->setObjectName("sourceMonitor");programButton->setObjectName("programMonitor");
    monitorControls->addWidget(monitorTitle_,1);monitorControls->addWidget(sourceButton);monitorControls->addWidget(programButton);layout->addLayout(monitorControls);
    connect(sourceButton,&QPushButton::clicked,this,[this]{if(currentAsset_.isNull())return;source_=true;playing_=false;position_=0;rebuild();});
    connect(programButton,&QPushButton::clicked,this,[this]{source_=false;playing_=false;position_=0;rebuild();});
    monitor_=new VideoSurface;layout->addWidget(monitor_,1);positionLabel_=new QLabel;rangeLabel_=new QLabel;layout->addWidget(positionLabel_);layout->addWidget(rangeLabel_);
    positionLabel_->setObjectName("monitorPosition");
    timeline_=new Timeline;layout->addWidget(timeline_);setCentralWidget(central);
    connect(timeline_,&Timeline::seek,this,[this](int f){if(source_){source_=false;playing_=false;position_=f;rebuild();}else seek(f);});
    connect(timeline_,&Timeline::selectedClip,this,&Editor::selectClip);
    connect(timeline_,&Timeline::moved,this,[this](QUuid id,int start){command([&](auto& p){p.move(id,{start});});});
    connect(timeline_,&Timeline::trimmed,this,[this](QUuid id,int start,int end){command([&](auto& p){p.trim(id,{start},{end});});});
    connect(timeline_,&Timeline::assetDropped,this,[this](QUuid id,int at,int track){command([&](auto& p){p.insert(id,{at},Track(track),selectedAudio_.value(id,p.asset(id).audioIndex()));});});
    auto* binDock=new QDockWidget("素材区",this);auto* bin=new QWidget;auto* binLayout=new QVBoxLayout(bin);
    assets_=new AssetList;assets_->setDragEnabled(true);binLayout->addWidget(assets_,1);
    details_=new QLabel("拖入视频或音频。\n不会预转码或扫描整段素材。");details_->setWordWrap(true);binLayout->addWidget(details_);
    audio_=new QComboBox;binLayout->addWidget(new QLabel("选用的原音频流（新插入片段）"));binLayout->addWidget(audio_);
    connect(assets_,&QListWidget::currentItemChanged,this,[this]{selectAsset();});
    connect(audio_,&QComboBox::currentIndexChanged,this,[this]{if(!currentAsset_.isNull())selectedAudio_[currentAsset_]=audio_->currentData().toInt();});
    auto* append=new QPushButton("追加到时间线");binLayout->addWidget(append);
    connect(append,&QPushButton::clicked,this,[this]{if(currentAsset_.isNull())return;command([&](auto& p){const auto& a=p.asset(currentAsset_);const Track t=a.videoIndex()>=0?Track::Video:Track::External;int end=0;for(const auto& c:p.clips)if(c.track==t)end=std::max(end,c.end().value);p.insert(a.id,{end},t,selectedAudio_.value(a.id,a.audioIndex()));});});
    auto* relocate=new QPushButton("重定位所选素材…");binLayout->addWidget(relocate);
    connect(relocate,&QPushButton::clicked,this,[this]{if(currentAsset_.isNull())return;const auto file=QFileDialog::getOpenFileName(this,"重定位素材");if(file.isEmpty())return;
        auto* job=new Probe(file,this);const auto id=currentAsset_;connect(job,&Probe::ready,this,[this,job,id](Asset a){command([&](auto& p){a.id=id;auto it=std::find_if(p.assets.begin(),p.assets.end(),[&](const auto& old){return old.id==id;});require(it!=p.assets.end(),"素材已移除。");*it=a;});job->deleteLater();});connect(job,&Probe::failed,this,[this,job](const QString& error){report(error);job->deleteLater();});job->start();});
    binDock->setWidget(bin);addDockWidget(Qt::LeftDockWidgetArea,binDock);binDock->setMinimumWidth(240);
    auto* effectDock=new QDockWidget("范围效果与混音",this);auto* panel=new QWidget;auto* form=new QFormLayout(panel);
    target_=new QComboBox;target_->addItems({"V1 视频","A1 原声","A2 外部音频"});form->addRow("目标轨道",target_);onlyClip_=new QCheckBox("仅作用于所选片段");form->addRow(onlyClip_);
    connect(target_,&QComboBox::currentIndexChanged,this,[this]{syncTrack();});
    auto spin=[](double min,double max,double value,double step){auto* s=new QDoubleSpinBox;s->setRange(min,max);s->setDecimals(3);s->setSingleStep(step);s->setValue(value);return s;};
    first_=spin(0,4,1,.1);last_=spin(0,4,1,.1);crop_=spin(0,.48,.1,.01);
    form->addRow("起点值（倍率）",first_);form->addRow("终点值（线性）",last_);
    auto* zoom=new QPushButton("应用范围缩放 / 更新");form->addRow(zoom);connect(zoom,&QPushButton::clicked,this,[this]{applyEffect(EffectKind::Zoom);});
    form->addRow("四边裁剪比例",crop_);auto* cropButton=new QPushButton("应用范围裁剪 / 更新");form->addRow(cropButton);connect(cropButton,&QPushButton::clicked,this,[this]{applyEffect(EffectKind::Crop);});
    auto* volume=new QPushButton("应用范围音量 / 淡入淡出");form->addRow(volume);connect(volume,&QPushButton::clicked,this,[this]{applyEffect(EffectKind::Volume);});
    mute_=new QCheckBox("静音 M");solo_=new QCheckBox("独奏 S");lock_=new QCheckBox("锁定编辑");form->addRow(mute_);form->addRow(solo_);form->addRow(lock_);
    trackGain_=spin(0,8,1,.1);clipGain_=spin(0,8,1,.1);form->addRow("轨道增益",trackGain_);form->addRow("所选片段增益",clipGain_);
    auto updateTrack=[this]{const int t=target_->currentIndex();command([&](auto& p){p.tracks[t]={mute_->isChecked(),solo_->isChecked(),lock_->isChecked(),trackGain_->value()};});};
    connect(mute_,&QCheckBox::clicked,this,updateTrack);connect(solo_,&QCheckBox::clicked,this,updateTrack);connect(lock_,&QCheckBox::clicked,this,updateTrack);connect(trackGain_,&QDoubleSpinBox::editingFinished,this,updateTrack);
    connect(clipGain_,&QDoubleSpinBox::editingFinished,this,[this]{command([&](auto& p){auto& c=p.clip(timeline_->selected());require(c.track!=Track::Video,"请选择音频片段。");require(!p.tracks[int(c.track)].locked,"轨道已锁定。");c.gain=clipGain_->value();});});
    codec_=new QComboBox;codec_->addItems({"H.264 · libx264","AV1 · NVENC"});form->addRow("对照导出",codec_);
    rangeExport_=new QCheckBox("仅导出序列入出点（全部活动轨道）");form->addRow(rangeExport_);
    auto* output=new QPushButton("导出为 MKV…");form->addRow(output);
    connect(output,&QPushButton::clicked,this,[this]{try{const auto& p=history_.project;require(p.length().value>0,"时间线为空。");if(rangeExport_->isChecked())require(p.range.has_value(),"请先设置入出点。");auto range=rangeExport_->isChecked()?*p.range:Range{{0},p.length()};const auto file=QFileDialog::getSaveFileName(this,"导出新文件",{},"Matroska (*.mkv)",nullptr,QFileDialog::DontConfirmOverwrite);if(file.isEmpty())return;export_.start(p,file.endsWith(".mkv",Qt::CaseInsensitive)?file:file+".mkv",range,codec_->currentIndex()==0?"libx264":"av1_nvenc");report("正在导出启动时的工程快照…");}catch(const std::exception& e){report(QString::fromUtf8(e.what()));}});
    progress_=new QProgressBar;form->addRow(progress_);auto* cancel=new QPushButton("取消导出");form->addRow(cancel);connect(cancel,&QPushButton::clicked,&export_,&Export::cancel);
    connect(&export_,&Export::progress,progress_,&QProgressBar::setValue);connect(&export_,&Export::done,this,[this](const QString& path,const QString& error){report(error.isEmpty()?"导出完成："+path:error);});
    effectDock->setWidget(panel);addDockWidget(Qt::RightDockWidgetArea,effectDock);effectDock->setMinimumWidth(290);
    notice_=new QLabel("就绪 · 工程固定为 1080p30 SDR，降低预览尺寸不改变导出。");notice_->setWordWrap(true);statusBar()->addWidget(notice_,1);
    connect(&timer_,&QTimer::timeout,this,&Editor::tick);timer_.start(16);refresh(false);
}
void Editor::report(const QString& text){notice_->setText(text);notice_->setToolTip(text);}
void Editor::command(const std::function<void(Project&)>& edit)
{
    try{history_.apply(edit);dirty_=true;source_=false;refresh();}catch(const std::exception& e){report(QString::fromUtf8(e.what()));syncTrack();}
}
void Editor::refresh(bool build)
{
    QSignalBlocker block(assets_);assets_->clear();
    for(const auto& a:history_.project.assets){auto* item=new QListWidgetItem(QFileInfo(a.path).fileName(),assets_);item->setData(Qt::UserRole,a.id.toString());item->setToolTip(a.path);if(a.id==currentAsset_)assets_->setCurrentItem(item);}
    if(!currentAsset_.isNull()&&std::none_of(history_.project.assets.begin(),history_.project.assets.end(),[&](const auto& a){return a.id==currentAsset_;}))currentAsset_={};
    timeline_->setProject(&history_.project);syncTrack();
    auto r=history_.project.range;
    rangeLabel_->setText(r?QString("序列范围 [%1, %2) · 最后包含帧 %3 · %4 帧").arg(r->start.value).arg(r->end.value).arg(r->end.value-1).arg(r->end.value-r->start.value):"未设置序列范围 · I / O 设置入出点，范围操作需指定轨道或片段");
    setWindowTitle(QString("%1LocalCut · %2").arg(dirty_?"* ":"").arg(projectFile_.isEmpty()?"未命名工程":QFileInfo(projectFile_).fileName()));
    if(build)rebuild();
}
void Editor::rebuild()
{
    const auto p=history_.project;const bool half=half_;
    if(source_&&!currentAsset_.isNull()){
        const auto a=p.asset(currentAsset_);Project source;source.assets.push_back(a);source.insert(a.id,{0},a.videoIndex()>=0?Track::Video:Track::External,selectedAudio_.value(a.id,a.audioIndex()));
        preview_.setGraph([source,half]{return projectGraph(source,half);},position_,playing_);monitorTitle_->setText("源监视器 · "+QFileInfo(a.path).fileName());
    }else{position_=std::clamp(position_,0,std::max(0,p.length().value-1));preview_.setGraph([p,half]{return projectGraph(p,half);},position_,playing_);monitorTitle_->setText("节目监视器 · 1080p30 / SDR BT.709");}
    monitor_->frame({});
}
void Editor::tick()
{
    if(closing_){if(preview_.finished()&&!export_.running()){bool pending=false;for(auto* job:findChildren<Probe*>())pending|=job->running();if(!pending)close();}return;}
    const auto f=preview_.latest();if(!f.error.isEmpty()){report(f.error);playing_=false;return;}
    if(f.image.isNull()||f.serial==frameSerial_)return;frameSerial_=f.serial;position_=f.position;monitor_->frame(f.image);
    if(!source_)timeline_->setPosition(position_);
    positionLabel_->setText(QString("%1:%2:%3  ·  第 %4 / %5 帧  ·  %6×%7").arg(position_/1800,2,10,QChar('0')).arg(position_/30%60,2,10,QChar('0')).arg(position_%30,2,10,QChar('0')).arg(position_).arg(f.length).arg(f.image.width()).arg(f.image.height()));
    if(position_>=f.length-1&&playing_){playing_=false;preview_.transport(position_,false);}
}
void Editor::seek(int frame){position_=std::max(0,frame);playing_=false;preview_.transport(position_,false);}
void Editor::selectAsset()
{
    auto* item=assets_->currentItem();if(!item)return;currentAsset_=QUuid(item->data(Qt::UserRole).toString());
    const auto& a=history_.project.asset(currentAsset_);QSignalBlocker block(audio_);audio_->clear();audio_->addItem("不使用原声",-1);
    QString description=QString("%1 秒\n").arg(double(a.duration.ticks)/timebase,0,'f',2);
    for(const auto& s:a.streams){if(s.video)description+=QString("%1×%2 · %3 fps\n%4 · %5 · %6\n").arg(s.width).arg(s.height).arg(s.averageRate).arg(s.codec).arg(s.pixelFormat).arg(s.transfer.isEmpty()?"色彩未标记，按 SDR BT.709":s.transfer);
        else audio_->addItem(QString("流 %1 · %2 %3 · %4 · %5 Hz").arg(s.index).arg(s.language,s.name,s.layout).arg(s.sampleRate),s.index);}
    audio_->setCurrentIndex(std::max(0,audio_->findData(selectedAudio_.value(a.id,a.audioIndex()))));details_->setText(description);
}
void Editor::selectClip(QUuid id,int track){target_->setCurrentIndex(track);syncTrack();const auto& c=history_.project.clip(id);QSignalBlocker block(clipGain_);clipGain_->setValue(c.gain);}
void Editor::syncTrack(){const int t=target_->currentIndex();const auto& s=history_.project.tracks[t];QSignalBlocker a(mute_),b(solo_),c(lock_),d(trackGain_);mute_->setChecked(s.muted);solo_->setChecked(s.solo);lock_->setChecked(s.locked);trackGain_->setValue(s.gain);mute_->setEnabled(t>0);solo_->setEnabled(t>0);trackGain_->setEnabled(t>0);}
void Editor::applyEffect(EffectKind kind){command([&](auto& p){const auto selected=onlyClip_->isChecked()?std::optional<ClipId>(timeline_->selected()):std::nullopt;p.effect(Track(target_->currentIndex()),selected,kind,kind==EffectKind::Crop?crop_->value():first_->value(),kind==EffectKind::Crop?crop_->value():last_->value());});}
void Editor::importFiles(const QStringList& paths,bool arrange){pendingImports_+=paths;arrange_|=arrange;if(!probe_)nextImport();}
void Editor::cancelImports(){pendingImports_.clear();arrange_=false;probe_.clear();for(auto* job:findChildren<Probe*>())job->cancel();}
void Editor::nextImport()
{
    if(pendingImports_.isEmpty()){
        if(arrange_){arrange_=false;command([](auto& p){int at=0;for(const auto& a:p.assets){if(a.videoIndex()>=0){p.insert(a.id,{at},Track::Video,a.audioIndex());at=p.length().value;}else p.insert(a.id,{60},Track::External,a.audioIndex());}});}return;
    }
    const auto path=pendingImports_.takeFirst();auto* job=new Probe(path,this);probe_=job;report("读取素材信息："+QFileInfo(path).fileName());
    connect(job,&Probe::ready,this,[this,job](Asset a){if(probe_!=job){job->deleteLater();return;}command([&](auto& p){p.assets.push_back(a);});currentAsset_=a.id;selectedAudio_[a.id]=a.audioIndex();refresh(false);selectAsset();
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
