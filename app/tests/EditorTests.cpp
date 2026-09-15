#include "ui/Editor.h"
#include <QtTest>
#include <QAction>
#include <QPushButton>

using namespace cut;

class EditorTests final : public QObject {
    Q_OBJECT
private slots:
    void sourceMonitorCannotSplitTimeline() {
        Editor editor;
        editor.openProject(QDir::current().filePath(".deps/prototype/test-project.json"));
        editor.show(); editor.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&editor));
        auto* timeline = editor.findChild<Timeline*>();
        auto* bin = editor.findChild<QListWidget*>();
        auto* source = editor.findChild<QPushButton*>("sourceMonitor");
        auto* program = editor.findChild<QPushButton*>("programMonitor");
        auto* position = editor.findChild<QLabel*>("monitorPosition");
        QVERIFY(timeline && bin && source && program && position);
        auto atFrame = [position](int frame) { return position->text().contains(QString("第 %1 / ").arg(frame)); };

        // Select V1, place the program playhead at 90, then seek source to 30.
        QTest::mouseClick(timeline->viewport(), Qt::LeftButton, Qt::NoModifier, {280,60});
        QTest::mouseClick(timeline->viewport(), Qt::LeftButton, Qt::NoModifier, {370,15});
        QTRY_VERIFY_WITH_TIMEOUT(atFrame(90), 15000);
        bin->setCurrentRow(0);
        QTest::mouseClick(source, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(atFrame(0), 15000);
        for (int i=0; i<30; ++i) QTest::keyClick(&editor, Qt::Key_Right);
        QTRY_VERIFY_WITH_TIMEOUT(atFrame(30), 15000);
        const auto before = editor.project().json(QDir::currentPath());
        QTest::keyClick(&editor, Qt::Key_K, Qt::ControlModifier);
        QCOMPARE(editor.project().json(QDir::currentPath()), before);
        QCOMPARE(editor.project().clips.size(), size_t(5));
        bool explanation = false;
        for (auto* label : editor.findChildren<QLabel*>()) explanation |= label->text().contains("再分割时间线片段");
        QVERIFY(explanation); // Proves the shortcut handler ran instead of being lost to focus.

        // Program mode still splits at its explicitly positioned frame.
        QTest::mouseClick(program, Qt::LeftButton);
        QTest::mouseClick(timeline->viewport(), Qt::LeftButton, Qt::NoModifier, {370,15});
        QTRY_VERIFY_WITH_TIMEOUT(atFrame(90), 15000);
        QTest::keyClick(&editor, Qt::Key_K, Qt::ControlModifier);
        QCOMPARE(editor.project().clips.size(), size_t(7));
        int rightHalves = 0;
        for (const auto& clip : editor.project().clips)
            if (clip.start.value == 90 && clip.sourceIn == frameTime({90})) ++rightHalves;
        QCOMPARE(rightHalves, 2); // Linked video and original audio.
        QTest::keyClick(&editor, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editor.project().json(QDir::currentPath()), before);
        // Destruction tears down the preview directly without a save-dialog interaction.
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try { Runtime runtime; EditorTests tests; return QTest::qExec(&tests, argc, argv); }
    catch (const std::exception& error) { std::fprintf(stderr,"%s\n",error.what()); return 1; }
}
#include "EditorTests.moc"
