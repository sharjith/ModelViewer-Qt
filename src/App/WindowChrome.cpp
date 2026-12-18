#include "WindowChrome.h"
#include <QCoreApplication>
#include <QWidget>

#ifdef Q_OS_WIN
#include <windows.h>
#include <windowsx.h>
#endif

WindowChrome::WindowChrome(QWidget* window, DragArea dragArea) : QObject(window), _window(window), _dragArea(std::move(dragArea)) {}

WindowChrome::~WindowChrome()
{
    setEnabled(false);
}

bool WindowChrome::isSupported()
{
#ifdef Q_OS_WIN
    return true;
#else
    return false;
#endif
}

#ifdef Q_OS_WIN
void WindowChrome::setEnabled(bool enabled)
{
    if (enabled == _enabled || !isSupported())
        return;
    _enabled = enabled;
    if (enabled)
        QCoreApplication::instance()->installNativeEventFilter(this);
    else
        QCoreApplication::instance()->removeNativeEventFilter(this);
    // Have Windows recompute the client area (and so the layout) with or without the title bar.
    const auto hwnd = reinterpret_cast<HWND>(_window->winId());
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

bool WindowChrome::nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result)
{
    if (!_enabled || eventType != "windows_generic_MSG")
        return false;
    MSG* msg = static_cast<MSG*>(message);
    const auto hwnd = reinterpret_cast<HWND>(_window->winId());
    if (msg->hwnd != hwnd)
        return false;
    switch (msg->message) {
    case WM_NCCALCSIZE: {
        if (!msg->wParam)
            return false;
        // Let Windows take its frame off the left, right and bottom, then give the title bar back to the client area.
        auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(msg->lParam);
        RECT& rect = params->rgrc[0];
        const LONG top = rect.top;
        const LRESULT defaulted = DefWindowProcW(hwnd, WM_NCCALCSIZE, msg->wParam, msg->lParam);
        if (defaulted != 0) {
            *result = defaulted;
            return true;
        }
        rect.top = top;
        if (IsZoomed(hwnd)) {
            // A maximised window overhangs the screen by its frame; keep the row inside.
            const UINT dpi = GetDpiForWindow(hwnd);
            rect.top += GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
        }
        *result = 0;
        return true;
    }
    case WM_NCHITTEST: {
        // Left, right and bottom borders (and the system buttons' region, now empty) come from Windows.
        const LRESULT hit = DefWindowProcW(hwnd, WM_NCHITTEST, msg->wParam, msg->lParam);
        if (hit != HTCLIENT) {
            *result = hit;
            return true;
        }
        POINT point { GET_X_LPARAM(msg->lParam), GET_Y_LPARAM(msg->lParam) };
        ScreenToClient(hwnd, &point);
        RECT client;
        GetClientRect(hwnd, &client);
        const UINT dpi = GetDpiForWindow(hwnd);
        const int border = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
        if (!IsZoomed(hwnd) && point.y < border) {
            const int corner = border * 2;
            *result = point.x < corner ? HTTOPLEFT : (point.x > client.right - corner ? HTTOPRIGHT : HTTOP);
            return true;
        }
        const qreal ratio = _window->devicePixelRatioF();
        const QPoint position(qRound(point.x / ratio), qRound(point.y / ratio));
        *result = (_dragArea && _dragArea(position)) ? HTCAPTION : HTCLIENT;
        return true;
    }
    case WM_NCACTIVATE:
        // Without this Windows repaints its own caption over the client area when the window is (de)activated.
        *result = DefWindowProcW(hwnd, WM_NCACTIVATE, msg->wParam, -1);
        return true;
    default:
        return false;
    }
}
#else
void WindowChrome::setEnabled(bool) {}
bool WindowChrome::nativeEventFilter(const QByteArray&, void*, qintptr*) { return false; }
#endif