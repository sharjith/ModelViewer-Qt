#include "Workbench/WorkbenchRail.h"

#include <QBoxLayout>
#include <QFrame>
#include <QIcon>
#include <QLabel>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

WorkbenchRail::WorkbenchRail(QWidget* shell, QBoxLayout* shellLayout, QObject* parent)
	: QObject(parent)
{
	_widget = new QWidget(shell);
	_widget->setObjectName(QStringLiteral("workbenchRail"));
	_widget->setFixedWidth(70);
	auto* railShell = new QVBoxLayout(_widget);
	railShell->setContentsMargins(0, 0, 0, 0);
	auto* railScroll = new QScrollArea(_widget);
	railScroll->setFrameShape(QFrame::NoFrame);
	railScroll->setWidgetResizable(true);
	railScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	// A hairline scroll bar: it only shows when the rail is taller than the window and takes 3 px.
	railScroll->verticalScrollBar()->setStyleSheet(QStringLiteral(
		"QScrollBar:vertical { background: transparent; width: 3px; margin: 0; }"
		"QScrollBar::handle:vertical { background: rgba(128, 128, 128, 150); min-height: 24px; border-radius: 1px; }"
		"QScrollBar::handle:vertical:hover { background: rgba(128, 128, 128, 220); }"
		"QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"
		"QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }"));
	auto* railContent = new QWidget(railScroll);
	_layout = new QVBoxLayout(railContent);
	_layout->setContentsMargins(3, 5, 3, 5);
	_layout->setSpacing(3);
	railScroll->setWidget(railContent);
	railShell->addWidget(railScroll);
	_widget->setStyleSheet(QStringLiteral(
		"QWidget#workbenchRail { background: palette(window); border-right: 1px solid palette(mid); }"
		"QToolButton#workbenchTool { border: 0; border-radius: 6px; padding: 2px; font-size: 11px; font-weight: 500; }"
		"QToolButton#workbenchTool:hover { background: palette(midlight); }"
		"QToolButton#workbenchTool::menu-indicator { image: none; }"
		"QToolButton#workbenchTool:checked, QToolButton#workbenchTool[panelOn=\"true\"] { background: palette(highlight); color: palette(highlighted-text); }"));
	_widget->hide();
	shellLayout->addWidget(_widget);
}

void WorkbenchRail::clearTools()
{
	while (QLayoutItem* item = _layout->takeAt(0)) {
		delete item->widget();
		delete item;
	}
}

bool WorkbenchRail::compactPreference()
{
	return QSettings().value(QStringLiteral("UI/workbenchCompactRail"), false).toBool();
}

// Icons-only rail: 46 px wide instead of 70, names stay in the tooltips.
int WorkbenchRail::applyDensity(bool compact)
{
	const int railWidth = compact ? 46 : 70;
	_widget->setFixedWidth(railWidth);
	for (QToolButton* tool : _widget->findChildren<QToolButton*>(QStringLiteral("workbenchTool"))) {
		tool->setFixedSize(compact ? 40 : 66, compact ? 42 : 68);
		tool->setIconSize(compact ? QSize(28, 28) : QSize(34, 34));
		tool->setToolButtonStyle(compact ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextUnderIcon);
		if (compact && tool->toolTip().isEmpty()) tool->setToolTip(tool->text());
	}
	for (QLabel* note : _widget->findChildren<QLabel*>()) note->setVisible(!compact);
	return railWidth;
}

bool WorkbenchRail::isShown() const { return _widget->isVisible(); }
int WorkbenchRail::shownWidth() const { return _widget->isVisible() ? _widget->width() : 0; }
void WorkbenchRail::setShown(bool shown) { _widget->setVisible(shown); }
void WorkbenchRail::setUsable(bool usable) { _widget->setEnabled(usable); }

void WorkbenchRail::setPanelStates(const QList<QPair<QString, bool>>& states)
{
	for (QToolButton* tool : _widget->findChildren<QToolButton*>(QStringLiteral("workbenchTool"))) {
		for (const auto& state : states) {
			if (tool->text() != state.first) continue;
			if (tool->property("panelOn").toBool() == state.second) break;
			tool->setProperty("panelOn", state.second);
			tool->style()->unpolish(tool);
			tool->style()->polish(tool);
			break;
		}
	}
}

void WorkbenchRail::setToolsEnabled(const QStringList& labels, bool enabled)
{
	for (QToolButton* tool : _widget->findChildren<QToolButton*>())
		if (labels.contains(tool->text())) tool->setEnabled(enabled);
}

void WorkbenchRail::setRecentToolsEnabled(bool enabled)
{
	for (QToolButton* tool : _widget->findChildren<QToolButton*>())
		if (tool->property("recentTool").toBool()) tool->setEnabled(enabled);
}

void WorkbenchRail::setSectionIcon(const QString& name)
{
	for (QToolButton* button : _widget->findChildren<QToolButton*>()) {
		if (!button->property("sectionTool").toBool() || button->property("clipIcon").toString() == name) continue;
		button->setProperty("clipIcon", name);
		button->setIcon(QIcon(QStringLiteral(":/icons/res/") + name + QStringLiteral(".png")));
	}
}
