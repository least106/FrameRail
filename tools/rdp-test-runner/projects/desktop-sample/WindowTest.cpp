#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wtsapi32.h>
#include <objidl.h>
#include <gdiplus.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
constexpr INT_PTR buttonId = 100;
constexpr auto pending = RGB(255, 0, 255);
constexpr auto confirmed = RGB(0, 255, 0);
struct WindowState {
    HWND button{};
    int clicks{};
};

std::wstring environment(const wchar_t* name)
{
    const auto size = GetEnvironmentVariableW(name, nullptr, 0);
    std::wstring value(size, 0);
    if (size) value.resize(GetEnvironmentVariableW(name, value.data(), size));
    return value;
}

bool boundRdpSession(DWORD session)
{
    if (session == 0 || session == WTSGetActiveConsoleSessionId()
        || environment(L"RDP_TEST_SESSION_ID") != std::to_wstring(session)) return false;
    LPWSTR data{};
    DWORD bytes{};
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session, WTSClientProtocolType, &data, &bytes))
        return false;
    const bool remote = bytes == sizeof(USHORT) && *reinterpret_cast<USHORT*>(data) == 2;
    WTSFreeMemory(data);
    if (!remote || !WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session, WTSConnectState, &data, &bytes))
        return false;
    const bool active = bytes == sizeof(WTS_CONNECTSTATE_CLASS) && *reinterpret_cast<WTS_CONNECTSTATE_CLASS*>(data) == WTSActive;
    WTSFreeMemory(data);
    return active;
}

LRESULT CALLBACK handleMessage(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_NCCREATE) {
        auto cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto state = reinterpret_cast<WindowState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (state && message == WM_CREATE) {
        state->button = CreateWindowExW(0, L"BUTTON", L"Confirm", WS_VISIBLE | WS_CHILD | BS_PUSHBUTTON,
            20, 80, 180, 32, window, reinterpret_cast<HMENU>(buttonId), nullptr, nullptr);
        return state->button ? 0 : -1;
    }
    if (state && message == WM_COMMAND && LOWORD(wparam) == buttonId && HIWORD(wparam) == BN_CLICKED
        && reinterpret_cast<HWND>(lparam) == state->button) {
        ++state->clicks;
        InvalidateRect(window, nullptr, TRUE);
        return 0;
    }
    if (state && message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window, &paint);
        const RECT marker{20, 20, 60, 60};
        const auto brush = CreateSolidBrush(state->clicks ? confirmed : pending);
        FillRect(dc, &marker, brush);
        DeleteObject(brush);
        SetBkMode(dc, TRANSPARENT);
        RECT text{80, 20, 250, 60};
        DrawTextW(dc, state->clicks ? L"Confirmed" : L"Waiting for click", -1, &text, DT_SINGLELINE | DT_VCENTER);
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void pump()
{
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

template<class Predicate> bool waitFor(Predicate ready)
{
    const auto until = GetTickCount64() + 5000;
    do {
        pump();
        if (ready()) return true;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 40, QS_ALLINPUT);
    } while (GetTickCount64() < until);
    return false;
}

COLORREF screenMarker(HWND window)
{
    POINT marker{40, 40};
    if (!ClientToScreen(window, &marker)) return CLR_INVALID;
    const auto dc = GetDC(nullptr);
    const auto pixel = GetPixel(dc, marker.x, marker.y);
    ReleaseDC(nullptr, dc);
    return pixel;
}

bool saveCapture(HWND window, const std::filesystem::path& file)
{
    RECT client{};
    POINT origin{};
    if (!GetClientRect(window, &client) || !ClientToScreen(window, &origin)) return false;
    Gdiplus::Bitmap capture(client.right, client.bottom, PixelFormat24bppRGB);
    {
        Gdiplus::Graphics graphics(&capture);
        const auto destination = graphics.GetHDC();
        const auto screen = GetDC(nullptr);
        const auto copied = BitBlt(destination, 0, 0, client.right, client.bottom,
            screen, origin.x, origin.y, SRCCOPY | CAPTUREBLT);
        ReleaseDC(nullptr, screen);
        graphics.ReleaseHDC(destination);
        if (!copied) return false;
    }
    const CLSID png{0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0, 0, 0xf8, 0x1e, 0xf3, 0x2e}};
    return capture.Save(file.c_str(), &png) == Gdiplus::Ok;
}
}

int wmain(int argc, wchar_t** argv)
{
    const bool expectedFailure = argc == 3 && std::wstring(argv[2]) == L"expect-failure";
    if (argc != 3 || std::wstring(argv[1]) != L"--click" || (!expectedFailure && std::wstring(argv[2]) != L"confirm"))
        return 2;
    DWORD session{};
    const std::filesystem::path output = environment(L"RDP_TEST_OUTPUT");
    const auto job = environment(L"RDP_TEST_JOB_ID");
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || !boundRdpSession(session)
        || job.size() != 32 || job.find_first_not_of(L"0123456789abcdef") != std::wstring::npos
        || !output.is_absolute() || !std::filesystem::is_directory(output)) {
        std::cerr << "Run through the RDP test worker in its bound session.\n";
        return 2;
    }
    SetProcessDPIAware();
    Gdiplus::GdiplusStartupInput startup;
    ULONG_PTR token{};
    if (Gdiplus::GdiplusStartup(&token, &startup, nullptr) != Gdiplus::Ok) return 2;
    WindowState state;
    HWND window{};
    bool hit = false;
    std::string error;
    try {
        WNDCLASSW cls{};
        cls.lpfnWndProc = handleMessage;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
        cls.lpszClassName = L"RdpClickSample";
        if (!RegisterClassW(&cls)) throw std::runtime_error("Window registration failed");
        RECT work{};
        if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) throw std::runtime_error("No usable desktop");
        window = CreateWindowExW(WS_EX_TOPMOST, cls.lpszClassName, L"Desktop click sample",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, (work.left + work.right - 300) / 2,
            (work.top + work.bottom - 180) / 2, 300, 180, nullptr, nullptr, cls.hInstance, &state);
        if (!window) throw std::runtime_error("Window creation failed");
        ShowWindow(window, SW_SHOWNORMAL);
        SetForegroundWindow(window);
        UpdateWindow(window);
        RECT button{};
        if (!GetWindowRect(state.button, &button)) throw std::runtime_error("Button has no bounds");
        const POINT center{(button.left + button.right) / 2, (button.top + button.bottom) / 2};
        if (!waitFor([&]{ return screenMarker(window) == pending && WindowFromPoint(center) == state.button; }))
            throw std::runtime_error("Initial marker or button is not visible on the desktop");
        if (!boundRdpSession(session) || !SetCursorPos(center.x, center.y))
            throw std::runtime_error("Could not position pointer in the bound RDP session");
        POINT cursor{};
        hit = GetCursorPos(&cursor) && WindowFromPoint(cursor) == state.button;
        if (!hit) throw std::runtime_error("Pointer missed the button");
        INPUT click[2]{};
        click[0].type = click[1].type = INPUT_MOUSE;
        click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        if (SendInput(2, click, sizeof(INPUT)) != 2) throw std::runtime_error("Mouse injection failed");
        if (!waitFor([&]{ return state.clicks == 1 && screenMarker(window) == confirmed; }))
            throw std::runtime_error("Button click did not change the visible marker");
        if (expectedFailure) throw std::runtime_error("Deliberate failing assertion after the observed click");
    } catch (const std::exception& ex) { error = ex.what(); }
    const bool saved = window && saveCapture(window, output / L"window.png");
    if (!saved && error.empty()) error = "Window screenshot could not be saved";
    if (window) DestroyWindow(window);
    Gdiplus::GdiplusShutdown(token);
    // Error strings are fixed English diagnostic literals from the checks above.
    std::ofstream report(output / L"result.json");
    report << std::boolalpha << "{\n  \"jobId\": \"";
    for (auto hex : job) report.put(static_cast<char>(hex));
    report << "\",\n  \"passed\": " << error.empty() << ",\n  \"session\": " << session
           << ",\n  \"buttonHit\": " << hit << ",\n  \"clicks\": " << state.clicks
           << ",\n  \"screenshotSaved\": " << saved << ",\n  \"error\": \"" << error << "\"\n}\n";
    report.close();
    if (!error.empty()) std::cerr << error << '\n';
    return report && error.empty() ? 0 : 1;
}
