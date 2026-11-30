#pragma once

#include <QList>
#include <QString>

#include <functional>

class QWidget;

// The file dialog of File > Export: the file name, the format ("Save as type"), and two choices that belong to the file - the length unit and
// the up axis it is written with. On Windows this is the system's own save dialog with the two choices added to it (IFileDialogCustomize);
// elsewhere, and if the system dialog cannot be created, it is Qt's file dialog with the same choices in a row of its own.
namespace ExportFileDialog
{
struct Format
{
    QString label;      // as shown in the "Save as type" list, for example "Wavefront OBJ format (*.obj)"
    QString extension;  // without the dot
    QString id;         // the exporter's format id; empty for a format that is not written by the model exporter (3D PDF)
};

struct Choice
{
    QString key;
    QString label;
};

// What the two choices do for the format that is selected; asked again whenever the format changes.
struct State
{
    bool optionsEnabled = false;  // false: the unit and up axis are fixed by the format (glTF) or do not apply
    QString hint;                 // one line under the choices
};

struct Request
{
    QString title;
    QString directory;
    QString fileName;                       // offered, without extension
    QList<Format> formats;
    int formatIndex = 0;                    // selected format
    QList<Choice> units;                    // the unit entries
    QString unitKey;                        // selected unit
    QList<Choice> upAxes;                   // the first entry is "format default"; State::hint says which axis that is
    QString upKey;                          // selected up-axis entry
    std::function<State(int formatIndex)> stateFor;
};

struct Result
{
    bool accepted = false;
    QString path;           // as typed or chosen; the extension may be missing
    int formatIndex = 0;
    QString unitKey;
    QString upKey;
};

Result run(QWidget* parent, const Request& request);
}
