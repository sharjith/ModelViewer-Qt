#pragma once

#include <QObject>

class QActionGroup;
class QMenu;

// The one Comfortable / Compact interface-density choice. Compact bundles an icons-only rail, the Inspector as a card
// over the viewport, document tabs in the header row, and tighter Model Tree rows. This class owns that choice: the
// stored settings, the "Interface density" menu, and a signal; the parts (rail, Inspector, trees) apply it themselves
// when told. Nothing else reads or writes these settings keys.
class WorkbenchDensity : public QObject
{
	Q_OBJECT

public:
	explicit WorkbenchDensity(QObject* parent);

	static bool compact();              // the whole bundle follows this choice
	static bool singleRowHeader();      // read once at startup; changing it needs a restart
	static bool compactTree();

	QMenu* buildMenu(QMenu* parent);    // the "Interface density" submenu, ticked from the stored choice

signals:
	// headerNeedsRestart: the single-row header only applies at the next start.
	void changed(bool compact, bool headerNeedsRestart);

private:
	void choose(bool compact);
};
