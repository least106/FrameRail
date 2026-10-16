#include "engine/ExportContainer.h"
#include <QtTest>
#include <QtEndian>
#include <limits>
#include <stdexcept>

using namespace cut;
namespace {
QByteArray u32(quint32 value) {QByteArray bytes(4,Qt::Uninitialized);qToBigEndian(value,bytes.data());return bytes;}
QByteArray u64(quint64 value) {QByteArray bytes(8,Qt::Uninitialized);qToBigEndian(value,bytes.data());return bytes;}
QByteArray box(const char* type,const QByteArray& payload={}) {return u32(quint32(payload.size()+8))+QByteArray(type,4)+payload;}
QByteArray seiPayload() {
    return QByteArray::fromHex("dc45e9bde6d948b7962cd820d923eeef")+
        QByteArray("x264 - core 165 - options: threads=8 lookahead_threads=1 sliced_threads=0 crf=20.0")+'\0';
}
QByteArray seiSample(const QByteArray& payload=seiPayload()) {
    QByteArray nal(1,char(6));nal.append(char(5));
    auto remaining=payload.size();
    while(remaining>=255){nal.append(char(255));remaining-=255;}
    nal.append(char(remaining));nal+=payload;nal.append(char(0x80));
    return u32(quint32(nal.size()))+nal;
}
// Structural fixtures exercise bounded indexing, not a decoder or synthetic encoder.
QByteArray movie(quint64 offset,quint32 sampleSize,const QByteArray& padding={},bool wide=false,
                 const QByteArray& extraTable={},bool fragmented=false,quint32 count=1) {
    const auto avcc=box("avcC",QByteArray::fromHex("0164001fffe100016701000168"));
    const auto description=box("avc1",QByteArray(78,'\0')+avcc);
    const auto stsd=box("stsd",u32(0)+u32(1)+description);
    const auto stsc=box("stsc",u32(0)+u32(1)+u32(1)+u32(1)+u32(1));
    const auto stsz=box("stsz",u32(0)+u32(0)+u32(count)+u32(sampleSize));
    const auto stco=wide?box("co64",u32(0)+u32(1)+u64(offset)):
        box("stco",u32(0)+u32(1)+u32(quint32(offset)));
    const auto stbl=box("stbl",stsd+stsc+stsz+stco+extraTable);
    const auto hdlr=box("hdlr",u32(0)+u32(0)+"vide"+QByteArray(12,'\0'));
    return box("moov",box("free",padding)+box("trak",box("mdia",hdlr+box("minf",stbl)))+
        (fragmented?box("mvex"):QByteArray()));
}
QByteArray mp4(const QByteArray& sample=seiSample(),const QByteArray& padding={},bool wide=false,
               const QByteArray& extraTable={},bool fragmented=false,quint32 count=1) {
    const auto type=box("ftyp","isom"+u32(512)+"isomiso2avc1mp41");
    const auto prototype=movie(0,quint32(sample.size()),padding,wide,extraTable,fragmented,count);
    const auto index=movie(quint64(type.size()+prototype.size()+8),quint32(sample.size()),padding,wide,extraTable,fragmented,count);
    return type+index+box("mdat",sample);
}
bool write(const QString& path,const QByteArray& bytes) {
    QFile file(path);return file.open(QIODevice::WriteOnly|QIODevice::Truncate)&&file.write(bytes)==bytes.size();
}
}
class ContainerTests final : public QObject {
    Q_OBJECT
private slots:
    void namesAndSuffixes() {
        QCOMPARE(exportContainerName(ExportContainer::Mkv),QString("mkv"));
        QCOMPARE(exportContainerFromName("mp4"),ExportContainer::Mp4);
        QCOMPARE(exportContainerExtension(ExportContainer::Mp4),QString(".mp4"));
        QCOMPARE(exportMuxerName(ExportContainer::Mkv),QString("matroska"));
        QCOMPARE(exportMuxerName(ExportContainer::Mp4),QString("mp4"));
        QCOMPARE(normalizeExportPath("",ExportContainer::Mp4),QString());
        QCOMPARE(normalizeExportPath("E:/clips/name",ExportContainer::Mp4),QString("E:/clips/name.mp4"));
        QCOMPARE(normalizeExportPath("E:/clips/name.MKV",ExportContainer::Mp4),QString("E:/clips/name.mp4"));
        QCOMPARE(normalizeExportPath("E:/clips/name.mp4",ExportContainer::Mkv),QString("E:/clips/name.mkv"));
        QCOMPARE(normalizeExportPath("parent.mkv/name.mp4",ExportContainer::Mp4),QString("parent.mkv/name.mp4"));
        QVERIFY_EXCEPTION_THROWN(normalizeExportPath("movie.mov",ExportContainer::Mp4),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(validateExportTargetSuffix("",ExportContainer::Mkv),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(validateExportTargetSuffix("movie.mkv",ExportContainer::Mp4),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(validateExportTargetSuffix("movie",ExportContainer::Mp4),std::runtime_error);
        validateExportTargetSuffix("movie.MP4",ExportContainer::Mp4);
        QVERIFY_EXCEPTION_THROWN(exportContainerFromName("MP4"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(exportContainerFromName("matroska"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(exportContainerName(static_cast<ExportContainer>(99)),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(exportMuxerName(static_cast<ExportContainer>(99)),std::runtime_error);
    }
    void evidenceTimeoutClassification() {
        QTemporaryDir dir;const auto path=dir.filePath("timeout.mp4");
        QVERIFY(write(path,mp4()));
        for(const auto& evidence:{exportContainerEvidence(path,ExportContainer::Mp4,0),boundedH264Evidence(path,0)}) {
            QVERIFY(!evidence["available"].toBool());QVERIFY(evidence["timeout"].toBool());
            QCOMPARE(evidence["timeLimitMs"].toInt(),0);
            QVERIFY(!evidence["reason"].toString().isEmpty());
        }
        QVERIFY(exportContainerEvidence(path,ExportContainer::Mp4)["available"].toBool());
        QVERIFY(boundedH264Evidence(path)["available"].toBool());
        for(const int budget:{-1,2001}) {
            const auto result=boundedH264Evidence(path,budget);
            QVERIFY(!result["available"].toBool());QVERIFY(!result["timeout"].toBool());
        }
        QVERIFY(write(path,QByteArray("truncated")));
        for(const auto& evidence:{exportContainerEvidence(path,ExportContainer::Mp4),boundedH264Evidence(path)}) {
            QVERIFY(!evidence["available"].toBool());QVERIFY(!evidence["timeout"].toBool());
        }
    }
    void actualContainerIndependentOfSuffix() {
        QTemporaryDir dir;QVERIFY(dir.isValid());const auto path=dir.filePath("misnamed.mkv");
        QVERIFY(write(path,mp4()));
        const auto result=exportContainerEvidence(path,ExportContainer::Mp4);
        QVERIFY2(result["available"].toBool(),qPrintable(result["reason"].toString()));
        QCOMPARE(result["container"].toString(),QString("mp4"));
        QCOMPARE(result["formatName"].toString(),QString("mp4"));
        QCOMPARE(result["majorBrand"].toString(),QString("isom"));
        QVERIFY(result["faststart"].toBool());QVERIFY(!result["fragmented"].toBool());
        QVERIFY(result["moovOffset"].toInteger()<result["mdatOffset"].toInteger());
        QVERIFY(!exportContainerEvidence(path,ExportContainer::Mkv)["available"].toBool());
        const QByteArray ebml=QByteArray::fromHex("1a45dfa38b428288")+"matroska";
        QVERIFY(write(path,ebml));
        QVERIFY(exportContainerEvidence(path,ExportContainer::Mkv)["available"].toBool());
        QVERIFY(!exportContainerEvidence(path,ExportContainer::Mp4)["available"].toBool());
        QVERIFY(write(path,QByteArray::fromHex("1a45dfa387428284")+"webm"));
        QVERIFY(!exportContainerEvidence(path,ExportContainer::Mkv)["available"].toBool());
    }
    void malformedAndFragmentedContainers_data() {
        QTest::addColumn<QByteArray>("bytes");
        QTest::newRow("missing")<<QByteArray();
        QTest::newRow("truncated-header")<<QByteArray("1234");
        QTest::newRow("size-smaller-than-header")<<(u32(4)+"ftyp");
        QTest::newRow("overflow-extended-size")<<(u32(1)+"ftyp"+u64(std::numeric_limits<quint64>::max()));
        auto truncated=mp4();truncated.chop(1);
        QTest::newRow("truncated-mdat")<<truncated;
        QTest::newRow("truncated-tail")<<(mp4()+"x");
        QTest::newRow("missing-moov")<<(box("ftyp","isom"+u32(0))+box("mdat","abc"));
        QTest::newRow("duplicate-moov")<<(mp4()+box("moov"));
        QTest::newRow("moof")<<(mp4()+box("moof"));
        QTest::newRow("mvex")<<mp4(seiSample(),{},false,{},true);
        QTest::newRow("quicktime-not-mp4")<<(box("ftyp","qt  "+u32(0))+movie(0,1)+box("mdat","x"));
        QTest::newRow("index-after-data")<<(box("ftyp","isom"+u32(0))+box("mdat","x")+movie(0,1));
        QByteArray tooMany=mp4();for(int i=0;i<4096;++i)tooMany+=box("free");
        QTest::newRow("box-count-budget")<<tooMany;
    }
    void malformedAndFragmentedContainers() {
        QFETCH(QByteArray,bytes);QTemporaryDir dir;const auto path=dir.filePath("bad.mp4");
        QVERIFY(write(path,bytes));const auto result=exportContainerEvidence(path,ExportContainer::Mp4);
        QVERIFY(!result["available"].toBool());QVERIFY(!result["reason"].toString().isEmpty());
        QVERIFY(result["bytesRead"].toInteger()<=16*1024*1024);
    }
    void largeFrontIndexAndCo64() {
        QTemporaryDir dir;const auto path=dir.filePath("large.mp4");
        QVERIFY(write(path,mp4(seiSample(),QByteArray(2*1024*1024,'x'),true)));
        const auto layout=exportContainerEvidence(path,ExportContainer::Mp4);
        QVERIFY2(layout["available"].toBool(),qPrintable(layout["reason"].toString()));
        QVERIFY(layout["moovBytes"].toInteger()>1024*1024);
        const auto result=boundedH264Evidence(path);
        QVERIFY2(result["available"].toBool(),qPrintable(result["reason"].toString()));
        QCOMPARE(result["threads"].toInt(),8);QCOMPARE(result["lookahead_threads"].toInt(),1);
        QCOMPARE(result["sliced_threads"].toInt(),0);QCOMPARE(result["crf"].toDouble(),20.0);
        QCOMPARE(result["method"].toString(),QString("MP4 AVC sample table"));
        QVERIFY(result["offsetBytes"].toInteger()>2*1024*1024);
        QVERIFY(result["bytesRead"].toInteger()<8192);
    }
    void metadataUuidCannotReplaceVideoEvidence() {
        QTemporaryDir dir;const auto path=dir.filePath("metadata.mp4");
        const auto vcl=u32(2)+QByteArray::fromHex("6500");
        QVERIFY(write(path,mp4(vcl,seiPayload())));
        QVERIFY(!boundedH264Evidence(path)["available"].toBool());
    }
    void unavailableEvidence_data() {
        QTest::addColumn<QByteArray>("bytes");
        QTest::newRow("no-sei")<<mp4(u32(2)+QByteArray::fromHex("6500"));
        auto missingNul=seiPayload();missingNul.chop(1);
        QTest::newRow("incomplete-parameter-text")<<mp4(seiSample(missingNul));
        auto wrongUuid=seiPayload();wrongUuid[0]=0;
        QTest::newRow("wrong-uuid")<<mp4(seiSample(wrongUuid));
        QTest::newRow("truncated-nal")<<mp4(u32(100)+QByteArray::fromHex("060580"));
        QTest::newRow("malicious-sample-count")<<mp4(seiSample(),{},false,{},false,0xffffffffU);
        auto wrongOffset=mp4();const auto chunk=wrongOffset.indexOf("stco");
        QVERIFY(chunk>=0);wrongOffset.replace(chunk+12,4,u32(8));
        QTest::newRow("sample-points-into-metadata")<<wrongOffset;
        auto hugeSample=mp4();const auto sizeAt=hugeSample.indexOf("stsz");
        QVERIFY(sizeAt>=0);hugeSample.replace(sizeAt+16,4,u32(8*1024*1024+1));
        QTest::newRow("sample-size-budget")<<hugeSample;
    }
    void unavailableEvidence() {
        QFETCH(QByteArray,bytes);QTemporaryDir dir;const auto path=dir.filePath("bad.mp4");
        QVERIFY(write(path,bytes));const auto result=boundedH264Evidence(path);
        QVERIFY(!result["available"].toBool());QVERIFY(!result["reason"].toString().isEmpty());
        QVERIFY(result["bytesRead"].toInteger()<=16*1024*1024);
    }
    void signedCompositionOffsetsAreNotContainerFailures() {
        QTemporaryDir dir;const auto path=dir.filePath("reordered.mp4");
        // Version 1 ctts can carry negative offsets for legally reordered video.
        const auto ctts=box("ctts",u32(0x01000000)+u32(1)+u32(1)+u32(0xfffffffeU));
        QVERIFY(write(path,mp4(seiSample(),{},false,ctts)));
        QVERIFY(exportContainerEvidence(path,ExportContainer::Mp4)["available"].toBool());
        const auto result=boundedH264Evidence(path);
        QVERIFY2(result["available"].toBool(),qPrintable(result["reason"].toString()));
    }
    void extendedMediaAndZeroToEndSizes() {
        QTemporaryDir dir;const auto path=dir.filePath("sized.mp4");
        auto ordinary=mp4();const auto mdat=ordinary.indexOf("mdat")-4;
        QVERIFY(mdat>=0);
        auto toEnd=ordinary;toEnd.replace(mdat,4,u32(0));
        QVERIFY(write(path,toEnd));QVERIFY(exportContainerEvidence(path,ExportContainer::Mp4)["available"].toBool());
        QVERIFY(boundedH264Evidence(path)["available"].toBool());
        const auto mediaSize=ordinary.size()-mdat;
        ordinary.replace(mdat,8,u32(1)+"mdat"+u64(quint64(mediaSize+8)));
        const auto stco=ordinary.indexOf("stco");QVERIFY(stco>=0);
        ordinary.replace(stco+12,4,u32(quint32(mdat+16)));
        QVERIFY(write(path,ordinary));
        QVERIFY(exportContainerEvidence(path,ExportContainer::Mp4)["available"].toBool());
        QVERIFY(boundedH264Evidence(path)["available"].toBool());
    }
    void matroskaEvidencePrefixContract() {
        QTemporaryDir dir;const auto path=dir.filePath("legacy.mkv");
        QVERIFY(write(path,seiPayload()));
        QVERIFY(boundedH264Evidence(path)["available"].toBool());
        QVERIFY(write(path,QByteArray(1024*1024,'x')+seiPayload()));
        const auto result=boundedH264Evidence(path);
        QVERIFY(!result["available"].toBool());QCOMPARE(result["bytesRead"].toInteger(),qint64(1024*1024));
        QVERIFY(!boundedH264Evidence(dir.filePath("missing.mp4"))["available"].toBool());
    }
};
QTEST_APPLESS_MAIN(ContainerTests)
#include "ContainerTests.moc"
