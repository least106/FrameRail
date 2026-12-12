#pragma once
#include <QJsonObject>

// The long-PCM benchmark enables these observers only in its separate trace process.
struct PcmPacketSpan {
    int stream = 0;
    int packets = 0, headers = 0, lastStream = -1;
    qint64 lastBlockMs = -1;
    int audioPackets = 0;
    qint64 payloadBytes = 0;
    const void* ioContext = nullptr;
    qint64 firstIoBytes = -1, lastIoBytes = -1;
    bool singleIoContext = true;
    qint64 firstAudioMs = -1, lastAudioMs = -1;
    int cancelAfter = 0;
    bool cancelled = false;
    bool decoding = false, lastWasHeader = false;
    QJsonObject json() const;
};

void enablePcmPacketTrace();
int pcmTraceFallbackCount();
int pollPcmPacketTrace(void* span);
void finishPcmPacketTrace();
void armPcmScanGate(int stream, qint64 minimum = 3000, qint64 maximum = 6000, bool headersOnly = false);
bool waitForPcmScanGate();
void releasePcmScanGate();
QJsonObject finishPcmScanGate();
