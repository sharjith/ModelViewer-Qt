#include "InertiaPacer.h"
#include <algorithm>

float InertiaPacer::beginStep()
{
	constexpr float kNominalTickMs = 1000.0f / 60.0f;
	float tickScale = 1.0f;
	if (_clockRunning)
	{
		const float gapMs = static_cast<float>(_clock.nsecsElapsed()) / 1.0e6f;
		if (gapMs <= 100.0f)
			tickScale = std::clamp(gapMs, 1.0f, 50.0f) / kNominalTickMs;
		else
			_panRemainder = QPointF();
	}
	else
		_panRemainder = QPointF();
	_clock.restart();
	_clockRunning = true;
	return tickScale;
}

bool InertiaPacer::timerMayStep()
{
	// While frames drive the coast the timer only steps when frames stopped arriving.
	if (_frameStepped && _clockRunning && _clock.nsecsElapsed() < 50000000)
		return false;
	_frameStepped = false;
	return true;
}

InertiaPacer::FrameDecision InertiaPacer::onFrameSwapped()
{
	const qint64 sinceStepNs = _clockRunning ? _clock.nsecsElapsed() : qint64(1) << 40;
	if (sinceStepNs < 8000000)
	{
		// The frame came right after a late step (measured in a log: a 27 ms step followed by a frame 6 ms later): do not drop the chain, which
		// left the timer to take over 66 ms later (a visible hitch). Step a little later, and not faster than ~120 steps per second when vsync is off.
		if (_stepPending)
			return {};
		_stepPending = true;
		return { FrameAction::StepLater, static_cast<int>((8000000 - sinceStepNs) / 1000000) + 1 };
	}
	_frameStepped = true;
	return { FrameAction::StepNow, 0 };
}

void InertiaPacer::deferredStepDue(bool coastRunning, bool& step)
{
	_stepPending = false;
	step = coastRunning;
	if (step)
		_frameStepped = true;
}

void InertiaPacer::reset()
{
	_clockRunning = false;
	_frameStepped = false;
	_panRemainder = QPointF();
}

bool InertiaPacer::addRotateSample(const QPoint& pos, qint64 timeMs, QPoint& movedOut, qint64& spanMsOut)
{
	if (!_rotateSamples.isEmpty() && timeMs - _rotateSamples.last().second > 100)
		_rotateSamples.clear(); // a new drag
	_rotateSamples.append({ pos, timeMs });
	while (_rotateSamples.size() > 2 && timeMs - _rotateSamples.first().second > 80)
		_rotateSamples.removeFirst();
	spanMsOut = _rotateSamples.last().second - _rotateSamples.first().second;
	movedOut = _rotateSamples.last().first - _rotateSamples.first().first;
	return _rotateSamples.size() >= 2 && spanMsOut >= 4;
}