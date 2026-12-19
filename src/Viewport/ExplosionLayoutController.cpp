#include "ExplosionLayoutController.h"
#include "ExplodedViewRuntimeController.h"
#include "RenderableMesh.h"
#include "SceneGraph.h"
#include "SceneMesh.h"
#include <QHash>
#include <QPair>

ExplosionLayoutController::ExplosionLayoutController(IExplosionHost& host, ExplodedViewRuntimeController& runtime)
	: _host(host), _runtime(runtime)
{
}

bool ExplosionLayoutController::reusable(const ExplosionParams& params) const
{
	const ExplodedViewManager* manager = _runtime.explodedViewManager();
	return _key.valid && manager->hasLayout()
		&& _key.boundsRevision == RenderableMesh::currentRuntimeBoundsRevision()
		&& _key.mode == static_cast<int>(params.mode) && _key.strategy == params.strategyKey
		&& _key.depth == params.depth
		&& _key.anchor == params.anchor
		&& _key.vector == params.vector
		&& _key.assemblies == params.assemblies;
}

void ExplosionLayoutController::remember(const ExplosionParams& params)
{
	_key.assemblies = params.assemblies;
	_key.anchor = params.anchor;
	_key.mode = static_cast<int>(params.mode);
	_key.vector = params.vector;
	_key.strategy = params.strategyKey;
	_key.depth = params.depth;
	_key.boundsRevision = RenderableMesh::currentRuntimeBoundsRevision();
	_key.valid = true;
}

ExplosionLayoutController::Result ExplosionLayoutController::update(const ExplosionParams& params)
{
	ExplodedViewManager* manager = _runtime.explodedViewManager();

	if (params.assemblies.isEmpty())
	{
		manager->reset();
		_key.valid = false;
		_host.explosionClearOffsets();
		return Result::NothingToExplode;
	}

	// Factor-only tick (the slider, or a step of the preview animation): the layout is the same as at the last update, so only the offsets are
	// rescaled. Everything else, sorting parts into sectors and placing them, is skipped, and so is the pass that cleared and re-applied every
	// mesh's offset to measure the unexploded boxes.
	if (reusable(params))
	{
		manager->setFactor(params.factor);
		for (const QUuid& uuid : params.assemblies)
		{
			if (SceneMesh* mesh = _host.explosionMesh(uuid))
			{
				mesh->setExplosionOffset(manager->offsetForMesh(uuid));
				mesh->setSceneRenderTransformFast(mesh->getSceneRenderTransform());
			}
		}
		_key.boundsRevision = RenderableMesh::currentRuntimeBoundsRevision();
		return Result::Rescaled;
	}

	// Clear any previous offsets BEFORE building centroids so that getBoundingSphere() (used in the no-scene-graph fallback) returns the
	// original non-exploded centers.
	_host.explosionClearOffsets();

	// World-space centroids and AABBs of each assembly mesh. Offsets were cleared above, so getBoundingBox() returns the unmodified
	// world-space AABB at the mesh's original (non-exploded) position. (Without a scene graph the same boxes are used: bounding boxes.)
	SceneGraph* sg = _host.explosionSceneGraph();
	QHash<QUuid, QVector3D> worldCentroids;
	QHash<QUuid, QPair<QVector3D, QVector3D>> worldBoxes;
	for (const QUuid& uuid : params.assemblies)
	{
		SceneMesh* mesh = _host.explosionMesh(uuid);
		if (!mesh)
			continue;

		const BoundingBox bb = mesh->getBoundingBox();
		const QVector3D bbMin(static_cast<float>(bb.xMin()), static_cast<float>(bb.yMin()), static_cast<float>(bb.zMin()));
		const QVector3D bbMax(static_cast<float>(bb.xMax()), static_cast<float>(bb.yMax()), static_cast<float>(bb.zMax()));
		// Centroid = midpoint of world-space AABB.
		worldCentroids.insert(uuid, (bbMin + bbMax) * 0.5f);
		worldBoxes.insert(uuid, { bbMin, bbMax });
	}

	const bool useAssemblyAwareAutoHints = params.assemblyAwareStrategy;

	// Auto mode lays the assembly out level by level (ExplodedGroupTree): Assembly-aware follows the scene tree, Classic a spatial hierarchy
	// over the part boxes. The other modes, and a missing scene graph for Assembly-aware, keep the flat layout.
	// MODELVIEWER_EXPLODED_FLAT=1 forces the flat layout everywhere.
	static const bool forceFlatExplosion = qEnvironmentVariableIntValue("MODELVIEWER_EXPLODED_FLAT") != 0;
	const bool hierarchicalExplosion = !forceFlatExplosion
		&& (params.mode == ExplodedViewManager::Mode::Auto || params.mode == ExplodedViewManager::Mode::AutoMating)
		&& (!useAssemblyAwareAutoHints || sg);
	ExplodedGroupTree::Tree groupTree;
	if (hierarchicalExplosion)
	{
		groupTree = useAssemblyAwareAutoHints
			? AssemblyRelationGraph::buildSceneGroupTree(params.assemblies, sg)
			: ExplodedGroupTree::fromBoxes(params.assemblies, worldBoxes);
		// Levels offers the depth of the hierarchy of the selected strategy.
		_host.explosionLevelsAvailable(groupTree.levelCount());
	}

	// Rebuild the placement hints only when the assembly or anchor changes, not on every slider tick. Hierarchical layout computes them among
	// siblings only (the flat set is O(n^2) in the part count).
	if (useAssemblyAwareAutoHints)
	{
		if (!_runtime.cachedHintsValid()
			|| _runtime.cachedHintsAssemblyUuids() != params.assemblies
			|| _runtime.cachedHintsAnchorUuid() != params.anchor)
		{
			_runtime.setHintsCache(params.assemblies, params.anchor, _host.explosionBuildHints(hierarchicalExplosion, groupTree, params.assemblies));
		}
	}
	else
	{
		_runtime.invalidateHintsCache();
	}

	if (hierarchicalExplosion)
	{
		manager->recomputeHierarchical(groupTree, params.anchor, params.factor, worldCentroids, worldBoxes,
			useAssemblyAwareAutoHints ? &_runtime.cachedAutoHints() : nullptr, params.depth, params.mode);
	}
	else
	{
		manager->recompute(params.assemblies, params.anchor, params.mode, params.vector, params.factor, worldCentroids, worldBoxes,
			useAssemblyAwareAutoHints ? &_runtime.cachedAutoHints() : nullptr);
	}

	// Push computed offsets onto the meshes so combinedRenderTransform() returns the exploded position for every render path (main,
	// selection, shadow, etc.).
	for (const QUuid& uuid : params.assemblies)
	{
		if (SceneMesh* mesh = _host.explosionMesh(uuid))
		{
			mesh->setExplosionOffset(manager->offsetForMesh(uuid));
			mesh->setSceneRenderTransformFast(mesh->getSceneRenderTransform());
		}
	}

	remember(params);
	return Result::Recomputed;
}