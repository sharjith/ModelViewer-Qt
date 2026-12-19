#pragma once
#include <QPoint>
#include <QRectF>
#include <QString>
#include <QUuid>
#include <QVector>
#include <QVector3D>
#include <algorithm>

// A text note of a 3D plot: a screen-space label at a position in the plot's own (scaled) space. Each belongs to a plot and is that plot's
// `index`-th note.
struct Plot3DNote
{
	QUuid plot;
	int index = 0;
	QString text;
	QVector3D position;
	QVector3D color{ 1.0f, 0.88f, 0.35f };
};

// The notes a viewport shows over its 3D plots, with their interaction state: where each was drawn last frame (for hit-testing), whether the
// placement tool is armed, and the note being dragged. Holds no drawing and no widget; the viewport draws the notes and feeds the rectangles back.
// A dragged note slides in the plane of the view, so its window depth is kept while it moves.
class Plot3DNotes
{
public:
	const QVector<Plot3DNote>& notes() const { return _notes; }
	bool isEmpty() const { return _notes.isEmpty(); }
	int size() const { return static_cast<int>(_notes.size()); }
	const Plot3DNote& note(int index) const { return _notes[index]; }
	// Replaces the notes; the drawn rectangles are stale then, and a drag whose note no longer exists ends.
	void setNotes(const QVector<Plot3DNote>& notes)
	{
		_notes = notes;
		_rects.clear();
		if (_drag >= size())
			_drag = -1;
	}

	// Drawing: a frame starts by forgetting the old rectangles and adds one per note in order (an empty one for a note that is not shown).
	void beginFrame() { _rects.clear(); }
	void addRect(const QRectF& rect) { _rects.push_back(rect); }
	// The note under a point (widget coordinates) as drawn last frame: the last drawn is on top, so the search runs from the end. -1 for none.
	int noteAt(const QPoint& pixel) const
	{
		for (int i = std::min<int>(static_cast<int>(_rects.size()), size()) - 1; i >= 0; --i)
			if (!_rects[i].isEmpty() && _rects[i].contains(QPointF(pixel)))
				return i;
		return -1;
	}

	bool placementArmed() const { return _placeArmed; }
	void setPlacementArmed(bool armed) { _placeArmed = armed; }

	bool dragging() const { return _drag >= 0; }
	int dragIndex() const { return _drag; }
	float dragDepth() const { return _dragDepth; }
	bool dragMoved() const { return _dragMoved; }
	void beginDrag(int index, float windowDepth) { _drag = index; _dragDepth = windowDepth; _dragMoved = false; }
	// Moves the dragged note; false when no note is being dragged.
	bool moveDragged(const QVector3D& position)
	{
		if (_drag < 0 || _drag >= size())
			return false;
		_notes[_drag].position = position;
		_dragMoved = true;
		return true;
	}
	void endDrag() { _drag = -1; }

private:
	QVector<Plot3DNote> _notes;
	QVector<QRectF> _rects; // where each note was drawn last frame (widget coordinates)
	bool _placeArmed = false;
	int _drag = -1;         // the note being dragged, or -1
	float _dragDepth = 0.0f;
	bool _dragMoved = false;
};