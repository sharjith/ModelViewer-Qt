#include "Workbench/WorkbenchDensity.h"

#include "Workbench/WorkbenchInspector.h"
#include "Workbench/WorkbenchSettings.h"

#include <QAction>
#include <QActionGroup>
#include <QMenu>

WorkbenchDensity::WorkbenchDensity(QObject* parent) : QObject(parent) {}

bool WorkbenchDensity::compact() { return WorkbenchSettings::compactRail(); }
bool WorkbenchDensity::singleRowHeader() { return WorkbenchSettings::singleRowHeader(); }
bool WorkbenchDensity::compactTree() { return WorkbenchSettings::compactTree(); }

QMenu* WorkbenchDensity::buildMenu(QMenu* parent)
{
	QMenu* menu = parent->addMenu(tr("Interface density"));
	auto* group = new QActionGroup(menu);
	QAction* comfortable = menu->addAction(tr("Comfortable"));
	QAction* compactMode = menu->addAction(tr("Compact (more room for the model)"));
	for (QAction* mode : { comfortable, compactMode }) {
		mode->setCheckable(true);
		group->addAction(mode);
	}
	(compact() ? compactMode : comfortable)->setChecked(true);
	connect(compactMode, &QAction::toggled, this, [this](bool on) { choose(on); });
	return menu;
}

void WorkbenchDensity::choose(bool compactChoice)
{
	const bool headerChanges = WorkbenchSettings::singleRowHeader() != compactChoice;
	WorkbenchSettings::setDensityBundle(compactChoice);
	WorkbenchInspector::storeCompactPreference(compactChoice);
	emit changed(compactChoice, headerChanges);
}
