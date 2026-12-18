#pragma once

#include <QColor>
#include <QSettings>
#include <QStringList>
#include <QVariant>

// The stored viewer background (QSettings group "Background/"): style, gradient direction, the two colours, plus the
// Background dialog's recent colours, user presets and live-preview switch. The only place that spells these keys, so
// the Settings dialog, the Background dialog and the viewport read and write the same thing. Key strings are unchanged.
//
// The four core values are passed the QSettings to use (each caller already holds one) and return a QVariant that is
// invalid when nothing was stored, so a caller can tell "never set" from a stored value.
namespace BackgroundSettings
{
	QVariant styleIndex(const QSettings& settings, const QVariant& fallback = QVariant());     // 0 = Gradient, 1 = Solid
	QVariant gradientStyle(const QSettings& settings, const QVariant& fallback = QVariant());  // 0..3
	QVariant topColor(const QSettings& settings, const QVariant& fallback = QVariant());
	QVariant bottomColor(const QSettings& settings, const QVariant& fallback = QVariant());
	void save(QSettings& settings, int styleIndex, int gradientStyle, const QColor& top, const QColor& bottom);

	// Background dialog
	QStringList recentColors();
	void setRecentColors(const QStringList& colors);
	QStringList userPresets();                  // "name|RRGGBB|RRGGBB|style|gradient"
	void setUserPresets(const QStringList& presets);
	bool livePreview();
	void setLivePreview(bool on);
}
