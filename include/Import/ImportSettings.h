#pragma once

// The stored import options (Settings > Import/Export and the UV prompt). The only place that spells these keys, so the
// Settings dialog, the loader and the viewer read and write the same value with the same default. The key strings are
// unchanged from earlier versions. A getter's argument is the value to use when nothing is stored (the Settings dialog
// passes its current control state; the loader keeps the default).
namespace ImportSettings
{
	// Assimp post-processing and placement
	bool assimpGenNormals(bool fallback = true);
	void setAssimpGenNormals(bool on);
	bool assimpSmoothNormals(bool fallback = true);
	void setAssimpSmoothNormals(bool on);
	bool assimpCalcTangents(bool fallback = true);
	void setAssimpCalcTangents(bool on);
	bool assimpOptimizeMesh(bool fallback = true);
	void setAssimpOptimizeMesh(bool on);
	bool assimpRemoveDuplicates(bool fallback = true);
	void setAssimpRemoveDuplicates(bool on);
	bool assimpAutoOrient(bool fallback = true);
	void setAssimpAutoOrient(bool on);
	bool assimpAutoScale(bool fallback = true);
	void setAssimpAutoScale(bool on);

	// Format importers
	bool threeDxmlStrict();
	void setThreeDxmlStrict(bool on);
	int threeDxmlThreads();                          // 0 = automatic
	void setThreeDxmlThreads(int threads);
	bool inventorStrict();
	void setInventorStrict(bool on);
	int usdMaxVariantMeshes();
	void setUsdMaxVariantMeshes(int count);

	// UV prompt for large meshes: reuse the last chosen method without asking
	bool rememberUVMethod(bool fallback = false);
	void setRememberUVMethod(bool on);
	void clearRememberUVMethod();
	// Loading behaviour
	bool progressiveLoading();                    // show the model while it loads
	bool animateProgressiveFit();
	bool purgeRedundantNodes();                  // drop single-child wrapper nodes after a load

	int uvMethod(int fallback);                  // the remembered UV method (an UVMethod value)
	void setUvMethod(int method);
	void clearUvMethod();
}
