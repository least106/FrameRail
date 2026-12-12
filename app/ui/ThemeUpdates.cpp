#include "ThemeUpdates.h"
#include <QtGlobal>

#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#include <commctrl.h>
#include <QApplication>
#include <QPointer>
#include <QTimer>

namespace {
// Qt 6.11.1's qThemeChangeObserverWndProc refreshes the palette and fonts
// synchronously, then calls PeekMessage. That call can re-enter the same
// procedure for every sent ImmersiveColorSet notification in an accent change.
class ThemeUpdates final : public QObject {
    HWND observer_ = nullptr;
    QTimer quiet_, limit_;
    bool pending_ = false;

    void cancel()
    {
        pending_ = false;
        quiet_.stop();
        limit_.stop();
    }
    void detach()
    {
        cancel();
        if (observer_) {
            RemoveWindowSubclass(observer_,dispatch,reinterpret_cast<UINT_PTR>(this));
            observer_=nullptr;
        }
    }

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT message, WPARAM w, LPARAM l,
                                     UINT_PTR, DWORD_PTR data)
    {
        auto& self = *reinterpret_cast<ThemeUpdates*>(data);
        if (message == WM_NCDESTROY) {
            self.detach();
        } else if (message == WM_THEMECHANGED || message == WM_SYSCOLORCHANGE) {
            // Qt will already reread all theme properties for these messages.
            self.cancel();
        } else if (message == WM_DWMCOLORIZATIONCOLORCHANGED ||
                   (message == WM_SETTINGCHANGE && !w && l &&
                    wcscmp(reinterpret_cast<LPCWSTR>(l),L"ImmersiveColorSet")==0)) {
            // Nothing from the message (particularly the sender's pointer)
            // survives this call. Do not intercept settings on application windows.
            self.pending_=true;
            if (!self.limit_.isActive()) self.limit_.start();
            self.quiet_.start();
            if (self.quiet_.isActive() || self.limit_.isActive()) return 0;
        }
        return DefSubclassProc(hwnd,message,w,l);
    }

public:
    explicit ThemeUpdates(HWND observer) : QObject(qApp)
    {
        quiet_.setInterval(120);
        limit_.setInterval(500); // Continuous color animation must also make progress.
        for (auto* timer : {&quiet_, &limit_}) {
            timer->setSingleShot(true);
            timer->setTimerType(Qt::PreciseTimer);
            connect(timer, &QTimer::timeout, this, [this] {
                if (!pending_) return;
                cancel();
                DWORD_PTR owner=0;
                if (observer_ && !QCoreApplication::closingDown()
                    && GetWindowSubclass(observer_,dispatch,reinterpret_cast<UINT_PTR>(this),&owner)
                    && owner==reinterpret_cast<DWORD_PTR>(this))
                    SendMessageW(observer_,WM_THEMECHANGED,0,0);
            });
        }
        connect(qApp,&QCoreApplication::aboutToQuit,this,&ThemeUpdates::detach);
        if (SetWindowSubclass(observer,dispatch,reinterpret_cast<UINT_PTR>(this),
                              reinterpret_cast<DWORD_PTR>(this)))
            observer_=observer;
    }
    ~ThemeUpdates() override { detach(); }
};
}
#endif

void cut::installThemeUpdates()
{
#ifdef Q_OS_WIN
    // Only the known Qt Windows backend and its private, hidden window on
    // this GUI thread. Other versions/backends keep their own behavior.
    static QPointer<ThemeUpdates> updates;
    if (updates || qstrcmp(qVersion(),"6.11.1") || QGuiApplication::platformName()!="windows")
        return;
    HWND observer=nullptr;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM result) -> BOOL {
        wchar_t name[128]{};
        if (!IsWindowVisible(window) && GetClassNameW(window,name,128)
            && wcscmp(name,L"Qt6111ThemeChangeObserverWindow")==0) {
            *reinterpret_cast<HWND*>(result)=window;
            return FALSE;
        }
        return TRUE;
    },reinterpret_cast<LPARAM>(&observer));
    if (observer) updates=new ThemeUpdates(observer);
#endif
}
