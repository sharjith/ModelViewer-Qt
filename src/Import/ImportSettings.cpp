#include "ImportSettings.h"

#include <QSettings>

namespace {
bool readBool(const char* key, bool fallback) { return QSettings().value(QLatin1String(key), fallback).toBool(); }
void writeValue(const char* key, const QVariant& value) { QSettings().setValue(QLatin1String(key), value); }
}

namespace ImportSettings
{
	bool assimpGenNormals(bool fallback) { return readBool("assimpGenNormalsCheckBox", fallback); }
	void setAssimpGenNormals(bool on) { writeValue("assimpGenNormalsCheckBox", on); }
	bool assimpSmoothNormals(bool fallback) { return readBool("assimpSmoothNormalsCheckBox", fallback); }
	void setAssimpSmoothNormals(bool on) { writeValue("assimpSmoothNormalsCheckBox", on); }
	bool assimpCalcTangents(bool fallback) { return readBool("assimpCalcTangentsCheckBox", fallback); }
	void setAssimpCalcTangents(bool on) { writeValue("assimpCalcTangentsCheckBox", on); }
	bool assimpOptimizeMesh(bool fallback) { return readBool("assimpOptimizeMeshCheckBox", fallback); }
	void setAssimpOptimizeMesh(bool on) { writeValue("assimpOptimizeMeshCheckBox", on); }
	bool assimpRemoveDuplicates(bool fallback) { return readBool("assimpRemoveDuplicatesCheckBox", fallback); }
	void setAssimpRemoveDuplicates(bool on) { writeValue("assimpRemoveDuplicatesCheckBox", on); }
	bool assimpAutoOrient(bool fallback) { return readBool("assimpAutoOrientCheckBox", fallback); }
	void setAssimpAutoOrient(bool on) { writeValue("assimpAutoOrientCheckBox", on); }
	bool assimpAutoScale(bool fallback) { return readBool("assimpAutoScaleCheckBox", fallback); }
	void setAssimpAutoScale(bool on) { writeValue("assimpAutoScaleCheckBox", on); }

	bool threeDxmlStrict() { return readBool("threeDxmlStrict", false); }
	void setThreeDxmlStrict(bool on) { writeValue("threeDxmlStrict", on); }
	int threeDxmlThreads() { return QSettings().value(QStringLiteral("threeDxmlThreads"), 0).toInt(); }
	void setThreeDxmlThreads(int threads) { writeValue("threeDxmlThreads", threads); }
	bool inventorStrict() { return readBool("inventorStrict", false); }
	void setInventorStrict(bool on) { writeValue("inventorStrict", on); }
	int usdMaxVariantMeshes() { return QSettings().value(QStringLiteral("usdMaxVariantMeshes"), 4000).toInt(); }
	void setUsdMaxVariantMeshes(int count) { writeValue("usdMaxVariantMeshes", count); }

	bool progressiveLoading() { return readBool("checkProgressiveLoading", true); }
	bool animateProgressiveFit() { return readBool("checkAnimateProgressiveFit", true); }
	bool purgeRedundantNodes() { return readBool("checkPurgeRedundantNodes", true); }

	bool rememberUVMethod(bool fallback) { return readBool("RememberUVMethod", fallback); }
	void setRememberUVMethod(bool on) { writeValue("RememberUVMethod", on); }
	void clearRememberUVMethod() { QSettings().remove(QStringLiteral("RememberUVMethod")); }
	int uvMethod(int fallback) { return QSettings().value(QStringLiteral("UVMethod"), fallback).toInt(); }
	void setUvMethod(int method) { writeValue("UVMethod", method); }
	void clearUvMethod() { QSettings().remove(QStringLiteral("UVMethod")); }
}
