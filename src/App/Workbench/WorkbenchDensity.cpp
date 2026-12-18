#include "Workbench/WorkbenchDensity.h"

#include "Workbench/WorkbenchInspector.h"

#include <QAction>
#include <QActionGroup>
#include <QMenu>
#include <QSettings>

namespace {
const QString kKeyRail = QStringLiteral("UI/workbenchCompactRail");
const QString kKeySingleRow = QStringLiteral("UI/workbenchSingleRow");
const QString kKeyTree = QStringLiteral("UI/compactTree");
}

WorkbenchDensity::WorkbenchDensity(QObject* parent) : QObject(parent) {}

bool WorkbenchDensity::compact() { return QSettings().value(kKeyRail, false).toBool(); }
bool WorkbenchDensity::singleRowHeader() { return QSettings().value(kKeySingleRow, false).toBool(); }
bool WorkbenchDensity::compactTree() { return QSettings().value(kKeyTree, false).toBool(); }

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
	QSettings settings;
	const bool headerChanges = settings.value(kKeySingleRow, false).toBool() != compactChoice;
	settings.setValue(kKeyRail, compactChoice);
	WorkbenchInspector::storeCompactPreference(compactChoice);
	settings.setValue(kKeySingleRow, compactChoice);
	settings.setValue(kKeyTree, compactChoice);
	emit changed(compactChoice, headerChanges);
}
