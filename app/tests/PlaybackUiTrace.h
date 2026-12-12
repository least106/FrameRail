#pragma once
#include "engine/PreviewTiming.h"
#include <QAbstractEventDispatcher>
#include <QAbstractNativeEventFilter>
#include <windows.h>
#include <QApplication>
#include <QEvent>
#include <algorithm>
#include <array>

namespace {
// Qt 6.11 on Windows handles theme updates on a private window before
// sending QEvent::ThemeChange. Exercise that whole synchronous path on
// this test process's GUI thread only, without changing desktop settings.
HWND themeObserver()
{
    HWND observer=nullptr;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM result) -> BOOL {
        wchar_t name[128]{};
        if (GetClassNameW(window,name,128) && wcsstr(name,L"ThemeChangeObserverWindow")) {
            *reinterpret_cast<HWND*>(result)=window;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&observer));
    return observer;
}

// Test executable only. Keep the trace on the GUI thread and serialize it
// after the SDL capture window. No new timers or posted heartbeat events.
class PlaybackTrace final : public QAbstractNativeEventFilter {
    struct Span { qint64 from, to; char target[64]; int type; };
    struct Metric {
        qint64 longest = 0, at = 0;
        int count = 0;
        void sample(qint64 start, qint64 end) {
            ++count;
            if (end-start > longest) { at=start; longest=end-start; }
        }
        QJsonObject json() const {
            return {{"count",count},{"longestNs",longest},{"startNs",at}};
        }
    };
    std::array<Span, 512> events_{};
    struct NativeSpan { int kind; unsigned message; qint64 begin, end; };
    std::array<NativeSpan, 512> native_{};
    int nativeUsed_ = 0;
    std::array<Metric, 10> nativeTotals_{};
    QMetaObject::Connection blockConnection_;
    qint64 lastBlock_ = 0;
    Metric waiting_, active_;
    int used_ = 0;
    qint64 lastWake_ = 0, start_ = 0, end_ = 0;
    Metric dispatch_, outside_, wakeGap_, ready_, sleep_;
    QMetaObject::Connection connection_;
public:
    static inline thread_local PlaybackTrace* current = nullptr;
    qint64 suppressPollUntil = 0;
    void begin() {
        lastWake_ = start_ = cut::previewClockNs();
        blockConnection_ = QObject::connect(QAbstractEventDispatcher::instance(),
            &QAbstractEventDispatcher::aboutToBlock, [this] {
                lastBlock_=cut::previewClockNs();
                active_.sample(lastWake_,lastBlock_);
            });
        connection_ = QObject::connect(QAbstractEventDispatcher::instance(),
            &QAbstractEventDispatcher::awake, [this] {
                const auto now = cut::previewClockNs();
                if (lastBlock_) waiting_.sample(lastBlock_,now);
                else active_.sample(lastWake_,now);
                lastBlock_=0;
                wakeGap_.sample(lastWake_, now);
                lastWake_=now;
            });
        current = this;
        qApp->installNativeEventFilter(this);
    }
    void finish() {
        if (current != this) return;
        end_=cut::previewClockNs();
        wakeGap_.sample(lastWake_,end_);
        qApp->removeNativeEventFilter(this);
        current=nullptr;
        QObject::disconnect(blockConnection_);
        QObject::disconnect(connection_);
    }
    ~PlaybackTrace() override { finish(); }
    bool nativeEventFilter(const QByteArray& type, void* event, qintptr*) override {
        if (type != "windows_generic_MSG") return false;
        const auto* msg=static_cast<MSG*>(event);
        const char* name=nullptr;
        switch (msg->message) {
        case WM_SETTINGCHANGE:
            name=msg->wParam == SPI_SETDESKWALLPAPER ? "Wallpaper" : "Settings";
            if (!msg->wParam && msg->lParam &&
                !wcscmp(reinterpret_cast<const wchar_t*>(msg->lParam), L"ImmersiveColorSet"))
                name="ImmersiveColorSet";
            break;
        case WM_THEMECHANGED: name="Theme"; break;
        case WM_SYSCOLORCHANGE: name="SystemColors"; break;
        case WM_DWMCOLORIZATIONCOLORCHANGED: name="Accent"; break;
        case WM_DISPLAYCHANGE: name="Display"; break;
        default: return false;
        }
        const auto now=cut::previewClockNs();
        record(now,now,name,-int(msg->message));
        return false;
    }
    void nativeSpan(int kind, unsigned message, qint64 begin, qint64 end) {
        if (kind < 1 || kind > int(nativeTotals_.size()) || begin < start_) return;
        nativeTotals_[kind-1].sample(begin,end);
        // Keep ordinary waits and individual short pump calls in totals.
        if (kind >= 7 && end-begin < (kind==9 ? 20000000 : 3000000)) return;
        if (kind == 1 && end-begin < 500000 && message!=WM_SETTINGCHANGE
            && message!=WM_THEMECHANGED && message!=WM_DISPLAYCHANGE) return;
        if (nativeUsed_ < int(native_.size())) native_[nativeUsed_] = {kind,message,begin,end};
        ++nativeUsed_;
    }
    void pump(qint64 from, qint64 to) { dispatch_.sample(from,to); }
    void outside(qint64 from, qint64 to) { outside_.sample(from,to); }
    void predicate(qint64 from, qint64 to) { ready_.sample(from,to); }
    void sleep(qint64 from, qint64 to) { sleep_.sample(from,to); }
    void record(qint64 from,qint64 to,const char* receiver,int type) {
        if (used_ < int(events_.size())) {
            auto& e = events_[used_];
            e.from = from;
            e.to = to;
            e.type = type;
            qstrncpy(e.target, receiver, sizeof e.target);
        }
        ++used_;
    }
    QJsonObject json() const {
        QJsonArray spans;
        for (int i=0; i<std::min(used_,int(events_.size())); ++i) {
            const auto& e=events_[i];
            spans.append(QJsonObject{{"begin",e.from},{"end",e.to},{"receiver",e.target},{"type",e.type}});
        }
        QJsonArray nativeEvents, totals;
        for (int i=0; i<std::min(nativeUsed_,int(native_.size())); ++i) {
            const auto& e=native_[i];
            nativeEvents.append(QJsonArray{e.kind,qint64(e.message),e.begin,e.end});
        }
        for (const auto& m : nativeTotals_) totals.append(m.json());
        return {{"native",nativeEvents},{"nativeTotals",totals},
                {"aboutToBlockToAwake",waiting_.json()},{"dispatchBeforeWait",active_.json()},
                {"begin",start_},{"end",end_},{"awakeGap",wakeGap_.json()},
                {"processEvents",dispatch_.json()},{"outside",outside_.json()},
                {"predicate",ready_.json()},{"sleep",sleep_.json()},
                {"overflow",used_>int(events_.size()) || nativeUsed_>int(native_.size())},{"events",spans}};
    }
};

class MonitorApplication final : public QApplication {
public:
    using QApplication::QApplication;
    bool notify(QObject* receiver, QEvent* event) override {
        auto* trace = PlaybackTrace::current;
        if (!trace) return QApplication::notify(receiver,event);
        const auto type=event->type();
        const bool poll=type==QEvent::Timer && receiver->objectName()==QStringLiteral("previewPoll");
        // The receiver or event can be destroyed during delivery.
        char name[64];
        qstrncpy(name, poll ? "previewPoll" : receiver->metaObject()->className(), sizeof name);
        const auto begin=cut::previewClockNs();
        if (poll && begin < trace->suppressPollUntil) {
            trace->record(begin,begin,"skippedPoll",int(type));
            return true;
        }
        const bool handled=QApplication::notify(receiver,event);
        if (PlaybackTrace::current != trace) return handled;
        const auto end=cut::previewClockNs();
        if (poll || type==QEvent::UpdateRequest || (type==QEvent::ThemeChange && receiver==this)
            || (type==QEvent::MetaCall && qstrcmp(name,"cut::Editor")==0) || end-begin>=3000000)
            trace->record(begin,end,name,int(type));
        return handled;
    }
};
}
