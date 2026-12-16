#pragma once

#include <QWidget>
#include <QPointer>

// Lets the document refuse another operation window during a synchronous mesh run.
class OperationBusyScope
{
public:
    explicit OperationBusyScope(QWidget* window) : _window(window)
    {
        _window->setProperty("operationBusy", true);
    }
    ~OperationBusyScope() { if (_window) _window->setProperty("operationBusy", false); }
    OperationBusyScope(const OperationBusyScope&) = delete;
    OperationBusyScope& operator=(const OperationBusyScope&) = delete;

private:
    QPointer<QWidget> _window;
};
