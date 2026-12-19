#include "Workbench/InspectorGroupAccordion.h"
#include "LanguageManager.h"

#include <QDebug>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QToolButton>

InspectorGroupAccordion::InspectorGroupAccordion(QSplitter* splitter, QTabWidget* upper, QTabWidget* lower, QObject* parent)
	: QObject(parent), _splitter(splitter)
{
	_groups[0] = upper;
	_groups[1] = lower;
	for (int group = 0; group < 2; ++group) {
		auto* arrow = new QToolButton(_groups[group]);
		arrow->setAutoRaise(true);
		arrow->setToolTip(tr("Fold this group so the other one takes the whole height"));
		connect(&LanguageManager::instance(), &LanguageManager::languageChanged, arrow,
			[arrow]() { arrow->setToolTip(tr("Fold this group so the other one takes the whole height")); });
		_groups[group]->setCornerWidget(arrow, Qt::TopRightCorner);
		_arrows[group] = arrow;
		// Clicks only; the log line tells whether a fold ever comes from anything else.
		connect(arrow, &QToolButton::clicked, this, [this, group]() { onArrowClicked(group); });
	}
	updateArrows();
}

void InspectorGroupAccordion::onArrowClicked(int group)
{
	qInfo() << "Inspector group arrow clicked:" << group << "folded now:" << _folded;
	if (_folded == group) {
		unfoldAll();
		return;
	}
	setFolded(group, true);
}

void InspectorGroupAccordion::unfoldAll()
{
	for (int group = 0; group < 2; ++group) {
		QTabWidget* tabs = _groups[group];
		if (auto* stack = tabs->findChild<QStackedWidget*>(QStringLiteral("qt_tabwidget_stackedwidget")))
			stack->setVisible(true);
		tabs->setMaximumHeight(QWIDGETSIZE_MAX);
	}
	_folded = -1;
	_splitter->setSizes(_savedSizes.size() == 2 && _savedSizes[0] > 0 && _savedSizes[1] > 0 ? _savedSizes : QList<int>{ 1000, 1000 });
	updateArrows();
}

void InspectorGroupAccordion::setFolded(int group, bool folded)
{
	if (!folded) {
		unfoldAll();
		return;
	}
	if (_folded < 0) _savedSizes = _splitter->sizes(); // the division the user made, restored on unfolding
	unfoldAll(); // at most one group is folded: the other one is shown whole
	QTabWidget* tabs = _groups[group];
	if (auto* stack = tabs->findChild<QStackedWidget*>(QStringLiteral("qt_tabwidget_stackedwidget")))
		stack->setVisible(false);
	tabs->setMaximumHeight(tabs->tabBar()->sizeHint().height() + 6);
	_folded = group;
	updateArrows();
}

void InspectorGroupAccordion::updateArrows()
{
	for (int group = 0; group < 2; ++group)
		_arrows[group]->setArrowType(_folded == group ? Qt::RightArrow : Qt::DownArrow);
}
