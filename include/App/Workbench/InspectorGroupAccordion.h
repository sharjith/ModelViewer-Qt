#pragma once

#include <QList>
#include <QObject>

class QSplitter;
class QTabWidget;
class QToolButton;

// Two tab groups stacked in a vertical splitter (Document: Variants / Animations / Cameras above,
// Selections / States / Simulation Results below) where at most one can be folded at a time.
//
// Each group gets a small arrow at the right end of its tab row. Folding a group hides its pages and leaves only the
// tab row, so the other group takes the whole height; folding the second group unfolds the first. The state is not
// persisted: both groups always start unfolded.
class InspectorGroupAccordion : public QObject
{
	Q_OBJECT

public:
	InspectorGroupAccordion(QSplitter* splitter, QTabWidget* upper, QTabWidget* lower, QObject* parent);

	// -1 when both are unfolded, otherwise 0 (upper) or 1 (lower).
	int foldedGroup() const { return _folded; }
	void unfoldAll();

private:
	void onArrowClicked(int group);
	void setFolded(int group, bool folded);
	void updateArrows();

	QSplitter* _splitter = nullptr;
	QTabWidget* _groups[2] = { nullptr, nullptr };
	QToolButton* _arrows[2] = { nullptr, nullptr };
	int _folded = -1;
	QList<int> _savedSizes; // the splitter division before a group was folded
};
