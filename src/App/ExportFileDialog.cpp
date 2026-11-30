#include "ExportFileDialog.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QDebug>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QGridLayout>
#include <QLabel>
#include <QSettings>
#include <QWidget>

#include <algorithm>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX // windows.h must not define min and max: std::max and std::clamp are used
#endif
#include <windows.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <string>
#include <vector>
#endif

namespace ExportFileDialog
{
namespace
{
int indexOfKey(const QList<Choice>& choices, const QString& key)
{
    for (int i = 0; i < choices.size(); ++i)
        if (choices[i].key == key)
            return i;
    return 0;
}

// ---- Qt's own dialog: the fallback, and the dialog on other platforms ------------------------------------------------------------------
Result runQtDialog(QWidget* parent, const Request& request)
{
    QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
    QFileDialog dialog(parent, request.title, request.directory);
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setFileMode(QFileDialog::AnyFile);
    dialog.setOption(QFileDialog::DontConfirmOverwrite, true);
    dialog.setOption(QFileDialog::DontUseNativeDialog, true);
    QStringList filters;
    for (const Format& format : request.formats)
        filters << format.label;
    dialog.setNameFilters(filters);
    if (request.formatIndex >= 0 && request.formatIndex < filters.size())
        dialog.selectNameFilter(filters[request.formatIndex]);
    dialog.selectFile(request.fileName);
    dialog.restoreGeometry(settings.value(QStringLiteral("Export/fileDialogGeometry")).toByteArray());

    QWidget* optionsRow = new QWidget(&dialog);
    QGridLayout* layout = new QGridLayout(optionsRow);
    layout->setContentsMargins(0, 0, 0, 0);
    QComboBox* unitCombo = new QComboBox(optionsRow);
    for (const Choice& choice : request.units)
        unitCombo->addItem(choice.label, choice.key);
    unitCombo->setCurrentIndex(indexOfKey(request.units, request.unitKey));
    QComboBox* upCombo = new QComboBox(optionsRow);
    for (const Choice& choice : request.upAxes)
        upCombo->addItem(choice.label, choice.key);
    upCombo->setCurrentIndex(indexOfKey(request.upAxes, request.upKey));
    QLabel* hint = new QLabel(optionsRow);
    hint->setWordWrap(true);
    layout->addWidget(new QLabel(QObject::tr("Unit:"), optionsRow), 0, 0);
    layout->addWidget(unitCombo, 0, 1);
    layout->addWidget(new QLabel(QObject::tr("Up axis:"), optionsRow), 0, 2);
    layout->addWidget(upCombo, 0, 3);
    layout->setColumnStretch(4, 1);
    layout->addWidget(hint, 1, 0, 1, 5);

    const auto refresh = [&]() {
        const int index = std::max(0, static_cast<int>(filters.indexOf(dialog.selectedNameFilter())));
        const State state = request.stateFor ? request.stateFor(index) : State();
        unitCombo->setEnabled(state.optionsEnabled);
        upCombo->setEnabled(state.optionsEnabled);
        hint->setText(state.hint);
    };
    QObject::connect(&dialog, &QFileDialog::filterSelected, &dialog, [refresh](const QString&) { refresh(); });
    refresh();

    // A row of its own at the bottom of the dialog's grid (the buttons sit beside the file name and file type rows).
    if (QGridLayout* grid = qobject_cast<QGridLayout*>(dialog.layout()))
        grid->addWidget(optionsRow, grid->rowCount(), 0, 1, std::max(1, grid->columnCount()));

    const int code = dialog.exec();
    settings.setValue(QStringLiteral("Export/fileDialogGeometry"), dialog.saveGeometry());
    Result result;
    if (code != QDialog::Accepted || dialog.selectedFiles().isEmpty())
        return result;
    result.accepted = true;
    result.path = dialog.selectedFiles().first();
    result.formatIndex = std::max(0, static_cast<int>(filters.indexOf(dialog.selectedNameFilter())));
    result.unitKey = unitCombo->currentData().toString();
    result.upKey = upCombo->currentData().toString();
    return result;
}

#ifdef Q_OS_WIN
// ---- The Windows save dialog with the two choices added to it --------------------------------------------------------------------------
using Microsoft::WRL::ComPtr;

enum ControlId : DWORD
{
    kUnitGroup = 2001,
    kUnitCombo,
    kUpGroup,
    kUpCombo,
    kHint
};

std::wstring wide(const QString& text)
{
    return text.toStdWString();
}

// Listens for a change of the "Save as type" entry: the choices are switched on or off and the hint changes with the format.
class DialogEvents : public IFileDialogEvents
{
public:
    explicit DialogEvents(const Request& request) : _request(request) {}

    // formatIndex: the selected format when the caller knows it (before the dialog is shown it cannot be asked); otherwise it is asked.
    void refresh(IFileDialog* dialog, int formatIndex = -1)
    {
        ComPtr<IFileDialogCustomize> custom;
        if (!dialog || FAILED(dialog->QueryInterface(IID_PPV_ARGS(&custom))))
            return;
        if (formatIndex < 0)
        {
            UINT index = 1;
            dialog->GetFileTypeIndex(&index);
            formatIndex = static_cast<int>(index) - 1;
        }
        const State state = _request.stateFor ? _request.stateFor(formatIndex) : State();
        const CDCONTROLSTATEF flags = state.optionsEnabled ? (CDCS_VISIBLE | CDCS_ENABLED) : CDCS_VISIBLE;
        const HRESULT unitState = custom->SetControlState(kUnitCombo, flags);
        const HRESULT upState = custom->SetControlState(kUpCombo, flags);
        const HRESULT hintState = custom->SetControlLabel(kHint, wide(state.hint).c_str());
        qDebug().noquote() << QStringLiteral("[ExportDialog] format %1 selected: options %2, hint \"%3\" (results %4 %5 %6)")
            .arg(formatIndex).arg(state.optionsEnabled ? QStringLiteral("on") : QStringLiteral("off"), state.hint)
            .arg(static_cast<long>(unitState), 0, 16).arg(static_cast<long>(upState), 0, 16).arg(static_cast<long>(hintState), 0, 16);
    }

    IFACEMETHODIMP QueryInterface(REFIID riid, void** object) override
    {
        if (!object)
            return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IFileDialogEvents))
        {
            *object = static_cast<IFileDialogEvents*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++_references; }
    IFACEMETHODIMP_(ULONG) Release() override
    {
        const ULONG left = --_references;
        if (left == 0)
            delete this;
        return left;
    }

    IFACEMETHODIMP OnFileOk(IFileDialog*) override { return S_OK; }
    IFACEMETHODIMP OnFolderChanging(IFileDialog*, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP OnFolderChange(IFileDialog*) override { return S_OK; }
    IFACEMETHODIMP OnSelectionChange(IFileDialog*) override { return S_OK; }
    IFACEMETHODIMP OnShareViolation(IFileDialog*, IShellItem*, FDE_SHAREVIOLATION_RESPONSE*) override { return S_OK; }
    IFACEMETHODIMP OnTypeChange(IFileDialog* dialog) override
    {
        refresh(dialog);
        return S_OK;
    }
    IFACEMETHODIMP OnOverwrite(IFileDialog*, IShellItem*, FDE_OVERWRITE_RESPONSE* response) override
    {
        if (response)
            *response = FDEOR_ACCEPT; // the caller asks about replacing a file itself
        return S_OK;
    }

private:
    ~DialogEvents() = default;
    const Request& _request;
    ULONG _references = 1;
};

// Returns false when the system dialog could not be built (the caller then uses Qt's dialog); true when it was shown, with `result` filled in.
bool runWindowsDialog(QWidget* parent, const Request& request, Result* result)
{
    ComPtr<IFileSaveDialog> dialog;
    if (FAILED(CoCreateInstance(__uuidof(FileSaveDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return false;

    // the format list: one entry per format, its pattern is the extension
    std::vector<std::wstring> names, patterns;
    for (const Format& format : request.formats)
    {
        names.push_back(wide(format.label));
        patterns.push_back(L"*." + wide(format.extension));
    }
    std::vector<COMDLG_FILTERSPEC> specs;
    for (std::size_t i = 0; i < names.size(); ++i)
        specs.push_back({ names[i].c_str(), patterns[i].c_str() });
    if (specs.empty() || FAILED(dialog->SetFileTypes(static_cast<UINT>(specs.size()), specs.data())))
        return false;
    dialog->SetFileTypeIndex(static_cast<UINT>(std::clamp(request.formatIndex, 0, static_cast<int>(specs.size()) - 1)) + 1);

    DWORD options = 0;
    dialog->GetOptions(&options);
    options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOREADONLYRETURN | FOS_NOCHANGEDIR;
    options &= ~static_cast<DWORD>(FOS_OVERWRITEPROMPT); // File > Export asks about replacing a file itself
    dialog->SetOptions(options);
    dialog->SetTitle(wide(request.title).c_str());
    dialog->SetFileName(wide(request.fileName).c_str());
    if (!request.directory.isEmpty())
    {
        ComPtr<IShellItem> folder;
        const std::wstring path = wide(QDir::toNativeSeparators(request.directory));
        if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&folder))))
            dialog->SetFolder(folder.Get());
    }

    // the two choices and the hint, below the file name and type
    ComPtr<IFileDialogCustomize> custom;
    if (FAILED(dialog.As(&custom)))
        return false;
    // item ids are the list position + 1
    const auto addChoices = [&](DWORD group, DWORD combo, const QString& label, const QList<Choice>& choices, const QString& selected) {
        custom->StartVisualGroup(group, wide(label).c_str());
        custom->AddComboBox(combo);
        for (int i = 0; i < choices.size(); ++i)
            custom->AddControlItem(combo, static_cast<DWORD>(i + 1), wide(choices[i].label).c_str());
        custom->SetSelectedControlItem(combo, static_cast<DWORD>(indexOfKey(choices, selected) + 1));
        custom->EndVisualGroup();
    };
    addChoices(kUnitGroup, kUnitCombo, QObject::tr("Unit:"), request.units, request.unitKey);
    addChoices(kUpGroup, kUpCombo, QObject::tr("Up axis:"), request.upAxes, request.upKey);
    custom->AddText(kHint, L"");

    DialogEvents* events = new DialogEvents(request);
    DWORD cookie = 0;
    dialog->Advise(events, &cookie);
    events->refresh(dialog.Get(), std::clamp(request.formatIndex, 0, static_cast<int>(request.formats.size()) - 1));

    HWND owner = parent ? reinterpret_cast<HWND>(parent->window()->winId()) : nullptr;
    const HRESULT shown = dialog->Show(owner);
    dialog->Unadvise(cookie);
    events->Release();

    if (shown == HRESULT_FROM_WIN32(ERROR_CANCELLED))
    {
        result->accepted = false;
        return true;
    }
    if (FAILED(shown))
        return false;

    ComPtr<IShellItem> item;
    if (FAILED(dialog->GetResult(&item)))
        return false;
    PWSTR path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path)
        return false;
    result->path = QDir::fromNativeSeparators(QString::fromWCharArray(path));
    CoTaskMemFree(path);

    UINT typeIndex = 1;
    dialog->GetFileTypeIndex(&typeIndex);
    result->formatIndex = std::clamp(static_cast<int>(typeIndex) - 1, 0, static_cast<int>(request.formats.size()) - 1);
    DWORD item_id = 0;
    if (SUCCEEDED(custom->GetSelectedControlItem(kUnitCombo, &item_id)) && item_id >= 1 && static_cast<int>(item_id) <= request.units.size())
        result->unitKey = request.units[static_cast<int>(item_id) - 1].key;
    else
        result->unitKey = request.unitKey;
    if (SUCCEEDED(custom->GetSelectedControlItem(kUpCombo, &item_id)) && item_id >= 1 && static_cast<int>(item_id) <= request.upAxes.size())
        result->upKey = request.upAxes[static_cast<int>(item_id) - 1].key;
    else
        result->upKey = request.upKey;
    result->accepted = true;
    return true;
}
#endif
}

Result run(QWidget* parent, const Request& request)
{
#ifdef Q_OS_WIN
    Result result;
    if (runWindowsDialog(parent, request, &result))
        return result;
    qWarning() << "[Export] the system file dialog could not be created; using Qt's file dialog";
#endif
    return runQtDialog(parent, request);
}
}
