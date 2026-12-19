#pragma once
#include "AssemblyRelationGraph.h"
#include "ExplodedViewManager.h"
#include <QSet>
#include <QUuid>
#include <QVector3D>

class ExplodedViewRuntimeController;
class SceneGraph;
class SceneMesh;

// What the explosion needs from the viewport: the meshes, the scene graph and the placement hints (which are built from the viewport's meshes).
class IExplosionHost
{
public:
	virtual ~IExplosionHost() = default;
	virtual SceneMesh* explosionMesh(const QUuid& uuid) = 0;
	// Every mesh of the scene back to its assembled place (no explosion offset).
	virtual void explosionClearOffsets() = 0;
	virtual SceneGraph* explosionSceneGraph() = 0;
	// The number of levels the hierarchy of the chosen strategy offers (the panel's Levels list).
	virtual void explosionLevelsAvailable(int levels) = 0;
	virtual AssemblyRelationGraph::AutoPlacementHints explosionBuildHints(bool hierarchical, const ExplodedGroupTree::Tree& tree,
		const QSet<QUuid>& assemblies) = 0;
};

// The settings an explosion is computed from (read from the exploded-view panel).
struct ExplosionParams
{
	QSet<QUuid> assemblies;
	QUuid anchor;
	ExplodedViewManager::Mode mode = ExplodedViewManager::Mode::Auto;
	bool assemblyAwareStrategy = true;   // Assembly-aware (scene tree) rather than Classic (spatial hierarchy)
	int strategyKey = 0;
	int depth = 0;                       // 0 = every level
	QVector3D vector;
	float factor = 0.0f;
};

// Turns the exploded-view settings into mesh offsets. The layout (which part goes where) depends on everything but the factor, so a factor-only
// change reuses it: only the offsets are rescaled. Anything else changes the layout key (or a mesh's transform or bounds changes, which the
// runtime bounds revision shows) and the layout is computed again, hierarchically for Auto and Auto-mating, flat otherwise.
class ExplosionLayoutController
{
public:
	enum class Result { NothingToExplode, Rescaled, Recomputed };

	ExplosionLayoutController(IExplosionHost& host, ExplodedViewRuntimeController& runtime);

	Result update(const ExplosionParams& params);

private:
	struct LayoutKey
	{
		QSet<QUuid> assemblies;
		QUuid anchor;
		int mode = 0;
		QVector3D vector;
		int strategy = 0;
		int depth = 0;
		quint64 boundsRevision = 0;
		bool valid = false;
	};
	bool reusable(const ExplosionParams& params) const;
	void remember(const ExplosionParams& params);

	IExplosionHost& _host;
	ExplodedViewRuntimeController& _runtime;
	LayoutKey _key;
};