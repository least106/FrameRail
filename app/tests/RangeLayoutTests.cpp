#include "ui/RangeLayout.h"
#include <QtTest>
#include "ui/HoverTip.h"
using namespace cut;
class RangeLayoutTests final:public QObject {
    Q_OBJECT
private slots:
    void tooltipScreenEdges(){
        for(const QRect screen:{QRect(0,0,1920,1080),QRect(-2560,80,2560,1440),QRect(1920,-200,1280,720)})for(const QPoint p:{screen.center(),screen.topLeft(),screen.topRight(),screen.bottomLeft(),screen.bottomRight()}){
            const auto tip=tooltipRect({320,64},p,screen);QVERIFY(screen.contains(tip));QVERIFY(!tip.adjusted(-3,-3,3,3).contains(p));if(p==screen.center())QVERIFY(tip.bottom()<p.y()-10);
        }
    }

    void straightOverlap(){
        const auto layout=layoutRanges({{{0},{4}},{{3},{7}},{{8},{10}}});
        QCOMPARE(layout.depth,2);
        QCOMPARE(layout.lines[0],(std::vector<RangePiece>{{{{0},{4}},0}}));
        QCOMPARE(layout.lines[1],(std::vector<RangePiece>{{{{3},{7}},1}}));
        QCOMPARE(layout.lines[2],(std::vector<RangePiece>{{{{8},{10}},0}}));
    }
    void adjacentRangesShareRow(){
        std::vector<Range> spans;for(int i=0;i<10000;++i)spans.push_back({{i},{i+1}});
        const auto layout=layoutRanges(spans);QCOMPARE(layout.depth,1);QCOMPARE(layout.lines.size(),spans.size());
        for(size_t i=0;i<spans.size();++i)QCOMPARE(layout.lines[i],(std::vector<RangePiece>{{spans[i],0}}));
    }
    void nestedAndIdentical(){
        const auto layout=layoutRanges({{{0},{10}},{{2},{8}},{{4},{6}},{{4},{6}}});QCOMPARE(layout.depth,4);
        QCOMPARE(layout.lines[1],(std::vector<RangePiece>{{{{2},{8}},1}}));
        QCOMPARE(layout.lines[2],(std::vector<RangePiece>{{{{4},{6}},2}}));QCOMPARE(layout.lines[3][0].row,3);
    }
    void singleFrameAndEmpty(){
        const auto layout=layoutRanges({{{42},{43}},{{43},{44}},{{9},{9}}});QCOMPARE(layout.depth,1);QVERIFY(layout.lines[2].empty());
        QCOMPARE(layoutRanges({}).depth,0);
    }
};
QTEST_APPLESS_MAIN(RangeLayoutTests)
#include "RangeLayoutTests.moc"
