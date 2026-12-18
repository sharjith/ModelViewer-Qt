#pragma once

#include <QObject>

class QMdiArea;
class QTabBar;
class QToolBar;
class QToolButton;
class QWidget;

// The Workbench's document tab strip: a tab bar that mirrors the MDI area's own (hidden) tab bar, so the header can
// show the tabs in its own row. Selecting, closing and moving a tab here acts on the real one; the real one's changes,
// and documents appearing or going, update this one.
//
// In the single-row header the strip also sits inside the header toolbar: it then takes the width the other header
// widgets leave (scrolling when it is too narrow) and has a window-list button at its right end.
class WorkbenchDocumentTabs : public QObject
{
	Q_OBJECT

public:
	WorkbenchDocumentTabs(QMdiArea* mdiArea, QWidget* tabParent, QObject* parent);

	QTabBar* bar() const { return _bar; }
	void sync();                                  // queued; mirrors text, icons and current tab of the real tab bar

	// Single-row header: puts the strip and its window-list button into the header and keeps the strip within the room left.
	void attachToHeader(QToolBar* header);

signals:
	void synced();                                // after the mirror was updated (the MDI clip may need re-placing)

protected:
	bool eventFilter(QObject* watched, QEvent* event) override;

private:
	QToolButton* buildWindowList(QWidget* parent);
	QTabBar* realBar() const;

	QMdiArea* _mdi = nullptr;
	QTabBar* _bar = nullptr;
	QToolBar* _header = nullptr;
	bool _syncing = false;
	bool _syncQueued = false;
};
