#pragma once
#include <QElapsedTimer>
#include <QList>
#include <QPair>
#include <QPoint>
#include <QPointF>
#include <QtGlobal>

// The timing of the camera's coast after a mouse release. The velocities live in ViewportInteractionController and the camera moves in the
// viewport; this class decides WHEN a step happens and HOW MUCH time it stands for:
//  - the coast is stepped by elapsed time (a slow frame moves the camera further in one step instead of running several 16 ms ticks between two
//    displayed frames, so the coast keeps its duration and speed);
//  - it is stepped right after each frame is shown (a 16 ms timer beats against the 16.67 ms display refresh: some frames got no step, some two),
//    with the timer as the fallback when frames stop arriving (a hidden or stalled window);
//  - the release velocity of a rotate drag is measured over the last ~100 ms of mouse positions instead of the last event alone.
class InertiaPacer
{
public:
	enum class FrameAction { Ignore, StepNow, StepLater };
	struct FrameDecision { FrameAction action = FrameAction::Ignore; int waitMs = 0; };

	// Time since the previous step in units of the nominal 16.67 ms tick. The first step of a coast (and the first after a pause longer than
	// 100 ms) counts as one tick; a very slow frame counts at most three. Restarts the clock; a restart also drops the pan remainder.
	float beginStep();
	// The fraction of a pixel the pan coast has not moved yet, carried to the next step so the tail moves smoothly.
	QPointF& panRemainder() { return _panRemainder; }

	// The fallback timer fired: false while frames are driving the coast.
	bool timerMayStep();
	// A frame was shown while the coast runs.
	FrameDecision onFrameSwapped();
	// The deferred step scheduled by a StepLater decision is due; false when it should be dropped (the coast has since stopped).
	void deferredStepDue(bool coastRunning, bool& step);
	void markFrameStepped() { _frameStepped = true; }
	void markDeferredStepScheduled() { _stepPending = true; }

	// The coast is over (or was cancelled): forget the clock and the remainder.
	void reset();

	// Adds a rotate-drag sample (position, event time in ms). Returns true once the window holds enough samples to measure; then movedOut is the
	// displacement over the window and spanMsOut its duration.
	bool addRotateSample(const QPoint& pos, qint64 timeMs, QPoint& movedOut, qint64& spanMsOut);

private:
	QElapsedTimer _clock;
	bool _clockRunning = false;
	bool _stepPending = false;
	bool _frameStepped = false;
	QPointF _panRemainder;
	QList<QPair<QPoint, qint64>> _rotateSamples;
};