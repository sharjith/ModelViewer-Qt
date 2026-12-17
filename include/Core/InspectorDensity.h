#pragma once

#include <QList>

class QGroupBox;
class QWidget;

// Helpers that make the existing Inspector panels denser in the Workbench layout, following the Web workbench
// (24 px fields, numeric fields at most 140 px wide, collapsible sections). Everything is reversible so the
// Classic layout keeps the panels exactly as designed in the .ui files.
namespace InspectorDensity
{
    // Group box that collapses when its title is clicked. `openByDefault` is used until the user toggles it;
    // the choice is remembered in QSettings under UI/inspectorSections/<object name>. While collapsing is off the
    // box behaves like any other group box.
    void makeCollapsible(QGroupBox* box, bool openByDefault);
    void setCollapsingEnabled(QGroupBox* box, bool enabled);

    // Compact field sizes for every spin box, combo box and line edit under `root` (restored when `compact` is false).
    void setCompactFields(QWidget* root, bool compact);
}
