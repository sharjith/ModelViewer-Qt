#pragma once
#include <QAbstractNativeEventFilter>
#include <QObject>
#include <QPoint>
#include <functional>

class QWidget;

// Lets the application's own top row act as the window's title bar (Windows): the window keeps its native frame, border, shadow and snapping, but
// its client area reaches up over the title bar. The area the row marks as empty is the drag area (move, double-click to maximise, system menu);
// the top edge and corners still resize. The row draws its own minimise, maximise and close buttons. Elsewhere this does nothing.
class WindowChrome : public QObject, public QAbstractNativeEventFilter
{
    Q_OBJECT
public:
    // `dragArea` tells whether a point (window coordinates) is an empty part of the title row.
    using DragArea = std::function<bool(const QPoint& windowPosition)>;
    WindowChrome(QWidget* window, DragArea dragArea);
    ~WindowChrome() override;
    static bool isSupported();
    void setEnabled(bool enabled);
    bool isEnabled() const { return _enabled; }
    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override;
private:
    QWidget* _window;
    DragArea _dragArea;
    bool _enabled = false;
};