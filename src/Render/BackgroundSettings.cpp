#include "BackgroundSettings.h"

namespace {
const QString kStyleIndex = QStringLiteral("Background/StyleIndex");
const QString kGradientStyle = QStringLiteral("Background/GradientStyle");
const QString kTopColor = QStringLiteral("Background/TopColor");
const QString kBottomColor = QStringLiteral("Background/BottomColor");
const QString kRecent = QStringLiteral("Background/RecentColors");
const QString kUserPresets = QStringLiteral("Background/UserPresets");
const QString kLivePreview = QStringLiteral("Background/LivePreview");
}

namespace BackgroundSettings
{
	QVariant styleIndex(const QSettings& settings, const QVariant& fallback) { return settings.value(kStyleIndex, fallback); }
	QVariant gradientStyle(const QSettings& settings, const QVariant& fallback) { return settings.value(kGradientStyle, fallback); }
	QVariant topColor(const QSettings& settings, const QVariant& fallback) { return settings.value(kTopColor, fallback); }
	QVariant bottomColor(const QSettings& settings, const QVariant& fallback) { return settings.value(kBottomColor, fallback); }

	void save(QSettings& settings, int styleIndexValue, int gradientStyleValue, const QColor& top, const QColor& bottom)
	{
		settings.setValue(kStyleIndex, styleIndexValue);
		settings.setValue(kGradientStyle, gradientStyleValue);
		settings.setValue(kTopColor, top);
		settings.setValue(kBottomColor, bottom);
	}

	QStringList recentColors() { return QSettings().value(kRecent).toStringList(); }
	void setRecentColors(const QStringList& colors) { QSettings().setValue(kRecent, colors); }
	QStringList userPresets() { return QSettings().value(kUserPresets).toStringList(); }
	void setUserPresets(const QStringList& presets) { QSettings().setValue(kUserPresets, presets); }
	bool livePreview() { return QSettings().value(kLivePreview, true).toBool(); }
	void setLivePreview(bool on) { QSettings().setValue(kLivePreview, on); }
}
