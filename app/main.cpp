#include "ui/Editor.h"
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QDebug>
#include <cstdio>

int main(int argc,char** argv)
{
    qInstallMessageHandler([](QtMsgType,const QMessageLogContext&,const QString& message){std::fprintf(stderr,"%s\n",message.toUtf8().constData());});
    QApplication app(argc,argv);app.setApplicationName("LocalCut");app.setOrganizationName("LocalCut");
    try {
        cut::Runtime runtime;
        const auto args=app.arguments();
        if(args.contains("--render"))return cut::renderProject(args);
        cut::Editor editor;editor.show();
        if(args.contains("--ui-test")||args.contains("--ui-real")){
            const bool real=args.contains("--ui-real");const int at=args.indexOf(real?"--ui-real":"--ui-test");cut::require(args.size()>at+1,"缺少 GUI 检查目录。");
            const auto dir=QFileInfo(args[at+1]).absoluteFilePath();const QDir root(dir);
            if(real)editor.openProject(root.filePath("real-project.json"));
            else editor.importFiles({root.filePath("s1.mkv"),root.filePath("s2.mkv"),root.filePath("s3.wav")},true);
            editor.automatedCheck(dir,real);
        }else if(args.contains("--demo")){
            const int at=args.indexOf("--demo");editor.importFiles(args.mid(at+1),true);
        }else if(args.size()>1){if(args[1].endsWith(".json",Qt::CaseInsensitive))editor.openProject(args[1]);else editor.importFiles(args.mid(1));}
        return app.exec();
    }catch(const std::exception& error){qCritical().noquote()<<error.what();return 1;}
}
