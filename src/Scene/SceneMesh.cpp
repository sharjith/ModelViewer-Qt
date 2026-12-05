#include "SceneMesh.h"
#include "MeshBuildProfile.h"
#include "MeshMemoryUsage.h"
#include "ImportDiagnostics.h"
#include "ScopedMaterialWireframe.h"
#include "ScopedSelectionDepthBias.h"
#include "TextureLocationManager.h"
#include "IGpuContextResource.h"
#include "MeasurementGeometry.h"
#include "MeshRepair.h"

#include <QFileInfo>
#include <QImage>
#include <QElapsedTimer>
#include <QVariantMap>
#include <QDebug>
#include <QSettings>
#include <atomic>
#include "Logger.h"
#include <mutex>
#include <QCoreApplication>
#include <QOpenGLContext>
#include <QOpenGLFunctions>

#include <algorithm>
#include <array>
#include <map>
#include <unordered_map>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <type_traits>
#include <unordered_map>
#include <meshoptimizer.h>
#include <utility>

// See shrinkWrapMeshes()'s doc comment (SceneMesh.h) for why alpha_wrap_3.
#include <CGAL/Exact_predicates_inexact_constructions_kernel.h>
#include <CGAL/Surface_mesh.h>
#include <CGAL/alpha_wrap_3.h>
#include <CGAL/Polygon_mesh_processing/compute_normal.h>

// See booleanUnionMeshes()'s doc comment (SceneMesh.h) for why these -
// CGAL::Polygon_mesh_processing::corefine_and_compute_union() requires
// watertight, self-intersection-free, consistently-oriented input, which
// this repair pipeline exists to establish from an arbitrary imported soup.
#include <CGAL/Exact_predicates_exact_constructions_kernel.h>
#include <CGAL/boost/graph/border.h>
#include <CGAL/boost/graph/helpers.h>
#include <CGAL/boost/graph/iterator.h>
#include <CGAL/Polygon_mesh_processing/corefinement.h>
#include <CGAL/Polygon_mesh_processing/measure.h>
#include <CGAL/Polygon_mesh_processing/orientation.h>
#include <CGAL/Polygon_mesh_processing/orient_polygon_soup.h>
#include <CGAL/Polygon_mesh_processing/polygon_soup_to_polygon_mesh.h>
#include <CGAL/Polygon_mesh_processing/repair_polygon_soup.h>
#include <CGAL/Polygon_mesh_processing/repair_self_intersections.h>
#include <CGAL/Polygon_mesh_processing/self_intersections.h>
#include <CGAL/Polygon_mesh_processing/stitch_borders.h>
#include <CGAL/Polygon_mesh_processing/triangulate_hole.h>

// See subdivideMesh()'s doc comment (SceneMesh.h) - repair_polygon_soup.h/
// polygon_soup_to_polygon_mesh.h/stitch_borders.h above are reused verbatim
// from the booleanUnionMeshes() repair pipeline (subdivision needs the same
// "turn an arbitrary soup into a valid polygon mesh" step, just not the
// closed/watertight/self-intersection-free preconditions boolean union
// additionally requires).
#include <CGAL/subdivision_method_3.h>
#include <CGAL/Polygon_mesh_processing/triangulate_faces.h>
#include <CGAL/Polygon_mesh_processing/remesh.h>

// See reconstructSurfaceFromPoints()'s doc comment (SceneMesh.h). Verified
// directly against the actual build tree (out/build/ninja_*_vcpkg/
// vcpkg_installed/.../include/CGAL, NOT the separate vcpkg/packages/... tree
// that also exists on disk but isn't what CMakeCache.txt's CGAL_DIR points
// at - don't re-derive availability from the wrong tree again) - both
// Poisson_surface_reconstruction_3 and advancing_front_surface_reconstruction
// are genuinely available; advancing_front is used here since it needs no
// oriented-normal pre-pass at all (Poisson has that as a hard precondition),
// matching this codebase's other single-call CGAL wrappers.
#include <CGAL/Advancing_front_surface_reconstruction.h>
#include <CGAL/grid_simplify_point_set.h>

using namespace std;

namespace {

// Only authored vertex-alpha draws change wire coverage. Preserve the calling
// pass's blend/depth state, including when a following mesh is opaque.
class ScopedWireVertexAlpha
{
public:
	ScopedWireVertexAlpha(QOpenGLShaderProgram* program, bool enabled)
		: _program(program), _gl(enabled ? QOpenGLContext::currentContext()->functions() : nullptr)
	{
		if (!_gl) return;
		_blend = _gl->glIsEnabled(GL_BLEND);
		_gl->glGetBooleanv(GL_DEPTH_WRITEMASK, &_depthWrite);
		_gl->glGetIntegerv(GL_BLEND_SRC_RGB, &_srcRgb);
		_gl->glGetIntegerv(GL_BLEND_DST_RGB, &_dstRgb);
		_gl->glGetIntegerv(GL_BLEND_SRC_ALPHA, &_srcAlpha);
		_gl->glGetIntegerv(GL_BLEND_DST_ALPHA, &_dstAlpha);
		_gl->glGetIntegerv(GL_BLEND_EQUATION_RGB, &_equationRgb);
		_gl->glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &_equationAlpha);
		_gl->glEnable(GL_BLEND);
		_gl->glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
		_gl->glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
		_gl->glDepthMask(GL_FALSE);
		_program->setUniformValue("vertexAlphaEnabled", true);
	}
	~ScopedWireVertexAlpha()
	{
		if (!_gl) return;
		_program->setUniformValue("vertexAlphaEnabled", false);
		_gl->glBlendFuncSeparate(_srcRgb, _dstRgb, _srcAlpha, _dstAlpha);
		_gl->glBlendEquationSeparate(_equationRgb, _equationAlpha);
		_gl->glDepthMask(_depthWrite);
		if (!_blend) _gl->glDisable(GL_BLEND);
	}
	ScopedWireVertexAlpha(const ScopedWireVertexAlpha&) = delete;
	ScopedWireVertexAlpha& operator=(const ScopedWireVertexAlpha&) = delete;
private:
	QOpenGLShaderProgram* _program;
	QOpenGLFunctions* _gl;
	GLboolean _blend = GL_FALSE, _depthWrite = GL_TRUE;
	GLint _srcRgb = GL_ONE, _dstRgb = GL_ZERO, _srcAlpha = GL_ONE, _dstAlpha = GL_ZERO;
	GLint _equationRgb = GL_FUNC_ADD, _equationAlpha = GL_FUNC_ADD;
};

// CGAL's stock Loop and Catmull-Clark masks intentionally smooth every
// interior edge. These variants retain the stock rules except at a geometric
// crease, where the standard infinitely-sharp subdivision rules apply.
template <class PolygonMesh, class BaseMask>
class CreaseAwareMaskBase : public BaseMask
{
public:
	using Mesh = PolygonMesh;
	using Base = BaseMask;
	using Point = typename Base::Point;
	using Vertex_index = typename Mesh::Vertex_index;
	using Halfedge_index = typename Mesh::Halfedge_index;

	// Explicitly obtains the vertex point map and calls BaseMask's 2-arg
	// constructor - its 1-arg convenience overload (Loop_mask_3(Mesh*)/
	// CatmullClark_mask_3(Mesh*)) is broken in this vcpkg-shipped CGAL
	// version: both call `get(vertex_point, pmesh)` with pmesh as a raw
	// pointer (subdivision_masks_3.h) where get() needs a reference,
	// failing to compile. Confirmed in the actual installed header, not
	// just here - not something to work around by chasing the "right"
	// syntax further, the library call itself is missing a dereference.
	explicit CreaseAwareMaskBase(Mesh* mesh, double cosineThreshold)
		: Base(mesh, get(CGAL::vertex_point, *mesh))
		, _cosineThreshold(cosineThreshold)
	{
	}

protected:
	bool isSharp(Halfedge_index h) const
	{
		const Mesh& mesh = *this->pmesh;
		if (mesh.is_border(h) || mesh.is_border(mesh.opposite(h)))
			return false;

		const auto n0 = CGAL::Polygon_mesh_processing::compute_face_normal(mesh.face(h), mesh);
		const auto n1 = CGAL::Polygon_mesh_processing::compute_face_normal(mesh.face(mesh.opposite(h)), mesh);
		const double n0LengthSquared = CGAL::to_double(n0.squared_length());
		const double n1LengthSquared = CGAL::to_double(n1.squared_length());
		if (n0LengthSquared <= 1.0e-24 || n1LengthSquared <= 1.0e-24)
			return false;

		const double dot = CGAL::to_double(n0.x()) * CGAL::to_double(n1.x())
			+ CGAL::to_double(n0.y()) * CGAL::to_double(n1.y())
			+ CGAL::to_double(n0.z()) * CGAL::to_double(n1.z());
		return dot / std::sqrt(n0LengthSquared * n1LengthSquared) < _cosineThreshold;
	}

	void midpoint(Halfedge_index h, Point& pt) const
	{
		const Mesh& mesh = *this->pmesh;
		const auto& a = get(this->vpmap, mesh.source(h));
		const auto& b = get(this->vpmap, mesh.target(h));
		pt = Point((a[0] + b[0]) / 2, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2);
	}

	bool creaseVertexPoint(Vertex_index vertex, Point& pt) const
	{
		const Mesh& mesh = *this->pmesh;
		std::vector<Halfedge_index> creaseEdges;
		for (Halfedge_index h : CGAL::halfedges_around_target(vertex, mesh))
		{
			if (isSharp(h))
				creaseEdges.push_back(h);
		}

		if (creaseEdges.empty())
			return false;

		const auto& center = get(this->vpmap, vertex);
		if (creaseEdges.size() != 2)
		{
			// A crease endpoint or junction is a corner: keep it fixed.
			pt = center;
			return true;
		}

		const auto& a = get(this->vpmap, mesh.source(creaseEdges[0]));
		const auto& b = get(this->vpmap, mesh.source(creaseEdges[1]));
		pt = Point((a[0] + 6 * center[0] + b[0]) / 8,
		           (a[1] + 6 * center[1] + b[1]) / 8,
		           (a[2] + 6 * center[2] + b[2]) / 8);
		return true;
	}

private:
	double _cosineThreshold;
};

template <class PolygonMesh>
class CreaseAwareLoopMask
	: public CreaseAwareMaskBase<PolygonMesh, CGAL::Loop_mask_3<PolygonMesh>>
{
	using Base = CreaseAwareMaskBase<PolygonMesh, CGAL::Loop_mask_3<PolygonMesh>>;
public:
	using Mesh = PolygonMesh;
	using Point = typename Base::Point;
	using Vertex_index = typename Mesh::Vertex_index;
	using Halfedge_index = typename Mesh::Halfedge_index;

	explicit CreaseAwareLoopMask(Mesh* mesh, double cosineThreshold)
		: Base(mesh, cosineThreshold)
	{
	}

	void edge_node(Halfedge_index h, Point& pt)
	{
		if (this->isSharp(h))
			this->midpoint(h, pt);
		else
			CGAL::Loop_mask_3<Mesh>::edge_node(h, pt);
	}

	void vertex_node(Vertex_index vertex, Point& pt)
	{
		if (!this->creaseVertexPoint(vertex, pt))
			CGAL::Loop_mask_3<Mesh>::vertex_node(vertex, pt);
	}
};

template <class PolygonMesh>
class CreaseAwareCatmullClarkMask
	: public CreaseAwareMaskBase<PolygonMesh, CGAL::CatmullClark_mask_3<PolygonMesh>>
{
	using Base = CreaseAwareMaskBase<PolygonMesh, CGAL::CatmullClark_mask_3<PolygonMesh>>;
public:
	using Mesh = PolygonMesh;
	using Point = typename Base::Point;
	using Vertex_index = typename Mesh::Vertex_index;
	using Halfedge_index = typename Mesh::Halfedge_index;

	explicit CreaseAwareCatmullClarkMask(Mesh* mesh, double cosineThreshold)
		: Base(mesh, cosineThreshold)
	{
	}

	void edge_node(Halfedge_index h, Point& pt)
	{
		if (this->isSharp(h))
			this->midpoint(h, pt);
		else
			CGAL::CatmullClark_mask_3<Mesh>::edge_node(h, pt);
	}

	void vertex_node(Vertex_index vertex, Point& pt)
	{
		if (!this->creaseVertexPoint(vertex, pt))
			CGAL::CatmullClark_mask_3<Mesh>::vertex_node(vertex, pt);
	}
};

constexpr quint64 kFnvOffset = 1469598103934665603ull;
constexpr quint64 kFnvPrime = 1099511628211ull;

inline void mixHash(quint64& hash, quint64 value)
{
	hash ^= value;
	hash *= kFnvPrime;
}

inline void mixInt(quint64& hash, int value)
{
	mixHash(hash, static_cast<quint64>(static_cast<quint32>(value)));
}

inline void mixBool(quint64& hash, bool value)
{
	mixHash(hash, value ? 1ull : 0ull);
}

inline void mixFloat(quint64& hash, float value)
{
	static_assert(sizeof(float) == sizeof(quint32), "unexpected float size");
	quint32 bits = 0;
	std::memcpy(&bits, &value, sizeof(float));
	mixHash(hash, static_cast<quint64>(bits));
}

inline void mixVec3(quint64& hash, const QVector3D& value)
{
	mixFloat(hash, value.x());
	mixFloat(hash, value.y());
	mixFloat(hash, value.z());
}

// Read once a second at most: this is asked for every mesh created, and a QSettings read is a registry read on Windows
// (about 70 us each, 2.8 s for a 40,000-part assembly). A change in the Settings dialog is picked up within a second.
inline bool wireframeFeaturesEnabled()
{
	static std::mutex mutex;
	static QElapsedTimer clock;
	static bool cached = true;
	std::lock_guard<std::mutex> lock(mutex);
	if (!clock.isValid() || clock.elapsed() > 1000)
	{
		cached = QSettings(QCoreApplication::organizationName(),
		                   QCoreApplication::applicationName())
		    .value("showWireframeCheckBox", true)
		    .toBool();
		clock.restart();
	}
	return cached;
}

}

bool SceneMesh::featureEdgesEnabledInSettings()
{
	return wireframeFeaturesEnabled();
}

bool SceneMesh::_currentBlendEnabled;
GLenum SceneMesh::_currentFrontFace;
QOpenGLShaderProgram* SceneMesh::_currentUniformStateShader = nullptr;
quint64 SceneMesh::_currentUniformStateSignature = 0;
bool SceneMesh::_currentUniformStateHadDebugOverrides = false;

/*  Functions  */
// Constructor
SceneMesh::SceneMesh(QOpenGLShaderProgram* shader, QString name, vector<Vertex> vertices, vector<unsigned int> indices, vector<Material::Texture> textures, Material material, bool skipOptimization, GLenum primitiveMode, std::vector<quint64> initialSourceMeshIds, std::vector<unsigned int> preparedLod1Indices, bool geometryPrepared, std::vector<uint32_t> preparedFeatureEdges, bool featureEdgesPrepared)
    : RenderableMesh(shader, "SceneMesh")
    , _textures(_materialState.textures())
    , _currentMorphWeights(_animState.currentMorphWeights())
{
	MeshBuildProfile::Lap ctorBodyLap(MeshBuildProfile::CtorBody);
	_currentBlendEnabled = false;
	_currentFrontFace = GL_CCW;
	_importState.setSkipOptimization(skipOptimization);
	// Stored before optimizeMesh() below runs so its vertex-fetch reorder can
	// permute this array in lockstep with _vertices - see
	// MeshImportAdaptor::sourceMeshIds()'s doc comment. Defensive size check:
	// a mismatched array (a caller bug) is treated as absent rather than
	// silently misaligned with the vertices it's supposed to tag.
	if (!initialSourceMeshIds.empty() && initialSourceMeshIds.size() == vertices.size())
		_importState.setSourceMeshIds(std::move(initialSourceMeshIds));
	//setAutoIncrName(name);
	_name = std::move(name);
	// Transfer the constructor payload into the live arrays. A separate rest
	// pose is allocated later only if setMorphTargets() receives actual morph
	// data; ordinary rigid assembly meshes keep a single Vertex array.
	_vertices = std::move(vertices);
	trackVertexStructBytes();
	_indices = std::move(indices);
	_textures = std::move(textures);
	_material = std::move(material);
	cacheBaseVolumeProperties();

	// Set primitive mode before setupMesh() so picking triangles are built (or
	// correctly skipped) for the right primitive type from the first upload.
	setPrimitiveMode(primitiveMode);

	// Optimize the mesh (reorder indices and vertices for better vertex cache locality, overdraw, and vertex fetch). An importer may
	// already have done this on a worker thread (optimizeGeometry()); then the arrays arrive reordered, with the LOD1 tier.
	_preparedFeatureEdges = std::move(preparedFeatureEdges);
	_featureEdgesPrepared = featureEdgesPrepared;
	ImportDiagnostics::checkpoint("mesh.ctor-optimize-begin");
	if (geometryPrepared)
		_pendingLod1Indices = std::move(preparedLod1Indices);
	else
		optimizeMesh();
	ImportDiagnostics::checkpoint("mesh.ctor-optimize-end");

	// Now that we have all the required data, set the vertex buffers and its attribute pointers.
	ctorBodyLap.stop();
	setupMesh();
}

SceneMesh::~SceneMesh()
{
	// Must be called from here, not left to ~RenderableMesh() alone: a
	// virtual call from a base class destructor can never reach a derived
	// override (the vtable has already unwound to the base by the time
	// that runs), so ~RenderableMesh()'s own deleteTextures() call only
	// ever resolves to RenderableMesh::deleteTextures() - the six ADS
	// material texture handles SceneMesh::deleteTextures() deletes before
	// delegating to it were leaking on every SceneMesh destruction
	// (confirmed via clang-analyzer's optin.cplusplus.VirtualCall check).
	// Calling it here, still within SceneMesh's own destructor, resolves
	// correctly; ~RenderableMesh()'s later call becomes a harmless no-op
	// (it already zeroes/guards its own handle). clang-analyzer still
	// flags this call generically (any virtual call during destruction),
	// but SceneMesh has no further subclass, so this - unlike the base
	// class's own later call - already reaches the real, only override.
	deleteTextures(); // NOLINT(clang-analyzer-optin.cplusplus.VirtualCall)
	std::vector<Vertex>().swap(_vertices);
	trackVertexStructBytes();
}

SceneMesh* SceneMesh::clone()
{
	std::vector<Vertex> sourceScratch;
	const std::vector<Vertex>& sourceVertices = restPoseVertices(sourceScratch);
	// sourceVertices is the unmorphed rest pose when one exists, otherwise the
	// rigid mesh's live array. It is exactly the array passed into the new
	// constructor below, so this mesh's OWN current sourceMeshIds() (already aligned to
	// sourceVertices' order, same invariant clone() relies on for OCC face
	// data) is the right "pre-optimization" SHAPE for the clone too - its own
	// optimizeMesh() pass reorders it again in lockstep, same as any other
	// freshly-constructed mesh. The VALUES, though, must NOT be copied
	// verbatim: a clone is its own distinct scene entity, and reusing the
	// parent's literal ids would make a later merge of the clone against its
	// own parent (or against another clone of it) wrongly treat their
	// touching vertices as "the same body" (same id => no cross-body
	// advisory), even though they are genuinely two separate mesh objects in
	// the scene. Each distinct id present in the parent's array is rekeyed
	// to a fresh, globally-unique one here, preserving the INTERNAL grouping
	// (a parent merged from N parts still clones as N distinct groups) while
	// guaranteeing the clone's ids never collide with the parent's. Empty
	// for the common (never-merged) case - the loop below is then a no-op.
	std::vector<quint64> clonedSourceIds = _importState.sourceMeshIds();
	if (!clonedSourceIds.empty())
	{
		std::unordered_map<quint64, quint64> idRekey;
		for (quint64& id : clonedSourceIds)
		{
			auto it = idRekey.find(id);
			if (it == idRekey.end())
				it = idRekey.emplace(id, MeshImportAdaptor::nextSourceMeshId()).first;
			id = it->second;
		}
	}
	SceneMesh* mesh = new SceneMesh(_prog, _name, sourceVertices, _indices, _textures, _material, _importState.skipOptimization(), getPrimitiveMode(), std::move(clonedSourceIds));
	mesh->setPrimitivePointSize(primitivePointSize());
	mesh->setPrimitiveLineWidth(primitiveLineWidth());
	mesh->setMorphTargets(_morphTargets, _defaultMorphWeights);
	if (!_currentMorphWeights.isEmpty())
		mesh->applyMorphWeights(_currentMorphWeights);
	if (_importState.hasOccEdges())
		mesh->setPrecomputedOccEdges(_importState.occEdgeSegments(), _importState.occEdgeBoundaries(), _importState.occEdgeCircles(), _importState.occEdgeVertexTolerance());
	if (_importState.hasOccFaces())
	{
		// Re-derive against the CLONE's own triangle order rather than
		// blindly copying this mesh's sparse mapping - the clone's own
		// optimizeMesh() pass (triggered by the constructor call above,
		// same skipOptimization setting) isn't guaranteed to reorder
		// triangles identically to this mesh's, even given the same input
		// (see SceneMesh::remapOccFaceTriangleIndicesByPosition()'s doc
		// comment). sourceVertices/_indices are exactly what was just
		// passed into the clone's constructor above, so they're the
		// correct "source" reference to re-match against.
		std::vector<int> remappedTriangleIndices, remappedFaceIndices;
		SceneMesh::remapOccFaceTriangleIndicesByPosition(
			sourceVertices, _indices, _importState.occFaceTriangleIndices(), _importState.occFaceIndexPerTriangle(),
			mesh, remappedTriangleIndices, remappedFaceIndices);
		mesh->setPrecomputedOccFaceAxes(remappedTriangleIndices, remappedFaceIndices, _importState.occFaceAxes());
	}

	// Copy import provenance so export, skinning, animation and variant paths
	// behave identically on the clone.
	mesh->setSceneIndex(getSceneIndex());
	mesh->setOriginalMaterialIndex(getOriginalMaterialIndex());
	mesh->setSourceFile(getSourceFile());
	mesh->setSourceNodeName(getSourceNodeName());
	mesh->setSkinJoints(skinJoints());
	if (hasDeclaredMass())
		mesh->setDeclaredMass(declaredMassKg(), declaredMassSource(), declaredMassGroup());   // a clone is the same part
	if (hasDeclaredMaterial())
		mesh->setDeclaredMaterial(declaredMaterialName(), declaredMaterialSource());
	mesh->setTopologyRepaired(_topologyRepaired);

	// Copy material variant tables.
	mesh->setVariantMappings(variantMappings());
	mesh->setAllVariantMaterials(allVariantMaterials());

	// Copy full transform so the clone superimposes on the original.
	// sceneRenderTransform is set once at file load from the glTF node hierarchy
	// and never re-applied to new meshes, so it must be copied explicitly.
	// Fast setters avoid redundant O(N) bounds rebuilds; one fullUpdateRuntimeBounds()
	// resyncs all world-space caches after all three transform layers are in place.
	mesh->setTranslationFast(getTranslation());
	mesh->setRotationQuaternionFast(getRotationQuaternion(), getRotation());
	mesh->setScalingFast(getScaling());
	mesh->setHasNegativeScale(hasNegativeScale());
	mesh->setSceneRenderTransformFast(getSceneRenderTransform());

	// Copy exploded-view TRS and auto-explode offset so the clone appears at
	// the same exploded position regardless of which explosion mode is active.
	mesh->setExplodedViewTranslationFast(getExplodedViewTranslation());
	mesh->setExplodedViewRotationQuaternionFast(getExplodedViewRotationQuaternion(), getExplodedViewRotation());
	mesh->setExplodedViewScalingFast(getExplodedViewScaling());
	mesh->_instanceState.setExplosionOffset(_instanceState.explosionOffset());

	mesh->fullUpdateRuntimeBounds();

	return mesh;
}

SceneMesh* SceneMesh::extractFragment(const std::vector<int>& triangleIndices, const QString& fragmentName) const
{
	std::vector<Vertex> sourceScratch;
	const std::vector<Vertex>& sourceVertices = restPoseVertices(sourceScratch);
	// Morph targets and precomputed OCC edge/face data are keyed to THIS
	// mesh's FULL vertex/triangle index space (see setMorphTargets()'s and
	// setPrecomputedOccEdges()'s/setPrecomputedOccFaceAxes()'s own doc
	// comments) - a triangle subset invalidates both, so neither is copied
	// to the fragment. Not a practical loss for the feature this exists for
	// (splitting an OBJ/glTF mesh whose disjoint parts got merged on
	// import): those sources don't carry OCC data at all, and a model
	// needing morph-target/skinned splitting isn't the "several spatially
	// separate rigid parts" case findConnectedTriangleGroups() targets.
	std::unordered_map<unsigned int, unsigned int> oldToNew;
	std::vector<Vertex> fragVertices;
	std::vector<unsigned int> fragIndices;
	// A "triangle" index here is a primitive index: 3 vertex indices for triangles, 2 for line segments, 1 for points. A mesh drawn
	// without an index buffer (glTF points and lines) uses the vertex order itself.
	const unsigned int primitiveMode = getPrimitiveMode();
	const size_t perPrimitive = primitiveMode == GL_POINTS ? 1u : (primitiveMode == GL_LINES ? 2u : 3u);
	oldToNew.reserve(triangleIndices.size() * 2);
	fragVertices.reserve(triangleIndices.size() * 2);
	fragIndices.reserve(triangleIndices.size() * perPrimitive);

	for (int tri : triangleIndices)
	{
		const size_t base = static_cast<size_t>(tri) * perPrimitive;
		for (size_t k = 0; k < perPrimitive; ++k)
		{
			const unsigned int oldIdx = _indices.empty() ? static_cast<unsigned int>(base + k) : _indices[base + k];
			auto it = oldToNew.find(oldIdx);
			unsigned int newIdx;
			if (it == oldToNew.end())
			{
				newIdx = static_cast<unsigned int>(fragVertices.size());
				fragVertices.push_back(sourceVertices[oldIdx]);
				oldToNew.emplace(oldIdx, newIdx);
			}
			else
				newIdx = it->second;
			fragIndices.push_back(newIdx);
		}
	}

	SceneMesh* mesh = new SceneMesh(_prog, fragmentName, fragVertices, fragIndices, _textures, _material,
	                                 _importState.skipOptimization(), getPrimitiveMode());

	// Import provenance - same set clone() copies, minus morph targets/OCC
	// data (see this method's doc comment above).
	mesh->setSceneIndex(getSceneIndex());
	mesh->setOriginalMaterialIndex(getOriginalMaterialIndex());
	mesh->setSourceFile(getSourceFile());
	mesh->setSourceNodeName(getSourceNodeName());
	mesh->setSkinJoints(skinJoints());

	mesh->setVariantMappings(variantMappings());
	mesh->setAllVariantMaterials(allVariantMaterials());

	// Full transform so the fragment sits exactly where the original did -
	// same fast-setter + single fullUpdateRuntimeBounds() pattern clone() uses.
	mesh->setTranslationFast(getTranslation());
	mesh->setRotationQuaternionFast(getRotationQuaternion(), getRotation());
	mesh->setScalingFast(getScaling());
	mesh->setHasNegativeScale(hasNegativeScale());
	mesh->setSceneRenderTransformFast(getSceneRenderTransform());

	mesh->fullUpdateRuntimeBounds();

	return mesh;
}

SceneMesh* SceneMesh::mergeMeshes(const QVector<SceneMesh*>& meshes, const QString& mergedName)
{
	if (meshes.isEmpty())
		return nullptr;

	std::vector<Vertex> mergedVertices;
	std::vector<unsigned int> mergedIndices;
	// One entry per mergedVertices entry, tagging which INPUT it came from -
	// see MeshImportAdaptor::sourceMeshIds()'s doc comment and project memory
	// project_curvature_edge_welding_provenance_design.md. An input that
	// already carries its own per-vertex ids (e.g. it's itself an earlier
	// merge result) contributes those forward unchanged, correctly preserving
	// finer-grained distinctions from a nested merge; an input with no ids of
	// its own (the common case) is treated as one whole body and given ONE
	// freshly-minted id for all of its vertices.
	std::vector<quint64> mergedSourceIds;

	for (SceneMesh* mesh : meshes)
	{
		if (!mesh)
			continue;

		// Bake this mesh's CURRENT world-space position/normal/tangent/
		// bitangent (see MeshInstanceState::fullUpdateRuntimeBounds()'s
		// "Transform positions/normals/tangents/bitangents" steps) - the
		// merged result gets an identity transform below, so this is the
		// only place each input's own placement gets folded in.
		const std::vector<float>& pts = mesh->getTrsfPoints();
		const std::vector<float>& nrm = mesh->getTrsfNormals();
		const std::vector<float>& tan = mesh->getTrsfTangents();
		const std::vector<float>& bit = mesh->getTrsfBitangents();
		const std::vector<Vertex> srcVertices = mesh->vertices();
		const std::vector<unsigned int> srcIndices = mesh->indices();
		const std::vector<quint64>& srcSourceIds = mesh->getSourceMeshIds();
		const quint64 wholeMeshId = srcSourceIds.empty() ? MeshImportAdaptor::nextSourceMeshId() : 0;

		const unsigned int vertexOffset = static_cast<unsigned int>(mergedVertices.size());
		const size_t nVerts = srcVertices.size();
		mergedVertices.reserve(mergedVertices.size() + nVerts);
		mergedSourceIds.reserve(mergedSourceIds.size() + nVerts);

		for (size_t i = 0; i < nVerts; ++i)
		{
			// Copies Color/TexCoords/JointIndices/JointWeights as-is; only
			// the position/normal/tangent/bitangent fields get overwritten
			// with the baked world-space values below.
			Vertex v = srcVertices[i];
			const size_t base = i * 3;
			if (base + 2 < pts.size())
				v.Position = glm::vec3(pts[base], pts[base + 1], pts[base + 2]);
			if (base + 2 < nrm.size())
				v.Normal = glm::vec3(nrm[base], nrm[base + 1], nrm[base + 2]);
			if (base + 2 < tan.size())
				v.Tangent = glm::vec3(tan[base], tan[base + 1], tan[base + 2]);
			if (base + 2 < bit.size())
				v.Bitangent = glm::vec3(bit[base], bit[base + 1], bit[base + 2]);
			mergedVertices.push_back(v);
			mergedSourceIds.push_back(srcSourceIds.empty() ? wholeMeshId : srcSourceIds[i]);
		}

		mergedIndices.reserve(mergedIndices.size() + srcIndices.size());
		for (unsigned int idx : srcIndices)
			mergedIndices.push_back(idx + vertexOffset);
	}

	SceneMesh* first = meshes.first();
	SceneMesh* mesh = new SceneMesh(first->_prog, mergedName, mergedVertices, mergedIndices,
	                                 first->_textures, first->_material,
	                                 first->_importState.skipOptimization(), first->getPrimitiveMode(),
	                                 std::move(mergedSourceIds));

	// Import provenance from the (already confirmed materially-compatible)
	// first input - same set extractFragment() copies.
	mesh->setSceneIndex(first->getSceneIndex());
	mesh->setOriginalMaterialIndex(first->getOriginalMaterialIndex());
	mesh->setSourceFile(first->getSourceFile());
	mesh->setSourceNodeName(first->getSourceNodeName());
	mesh->setSkinJoints(first->skinJoints());

	mesh->setVariantMappings(first->variantMappings());
	mesh->setAllVariantMaterials(first->allVariantMaterials());

	// Identity transform - the vertex data above already encodes each
	// input's world-space placement, so the merged mesh needs none of its
	// own.
	mesh->setTranslationFast(QVector3D(0.0f, 0.0f, 0.0f));
	mesh->setRotationQuaternionFast(QQuaternion(), QVector3D(0.0f, 0.0f, 0.0f));
	mesh->setScalingFast(QVector3D(1.0f, 1.0f, 1.0f));
	mesh->setHasNegativeScale(false);
	mesh->setSceneRenderTransformFast(QMatrix4x4());

	mesh->fullUpdateRuntimeBounds();

	return mesh;
}

namespace {

// CGAL accepts arbitrary topology in several soup APIs, but every face index
// must still reference a real, finite input point. Validate that contract once
// at each public CGAL entry point instead of relying on importer invariants.
bool isValidCgalTriangleInput(const std::vector<float>& positions,
	const std::vector<unsigned int>& indices)
{
	if (positions.empty() || indices.empty()
		|| positions.size() % 3 != 0 || indices.size() % 3 != 0)
		return false;

	for (float coordinate : positions)
	{
		if (!std::isfinite(coordinate))
			return false;
	}

	const std::size_t vertexCount = positions.size() / 3;
	for (unsigned int index : indices)
	{
		if (static_cast<std::size_t>(index) >= vertexCount)
			return false;
	}
	return true;
}

template <class Point>
bool appendValidatedCgalTriangleSoup(const std::vector<float>& positions,
	const std::vector<unsigned int>& indices, std::vector<Point>& points,
	std::vector<std::array<std::size_t, 3>>& faces)
{
	if (!isValidCgalTriangleInput(positions, indices))
		return false;

	const std::size_t vertexOffset = points.size();
	const std::size_t vertexCount = positions.size() / 3;
	points.reserve(points.size() + vertexCount);
	for (std::size_t i = 0; i < vertexCount; ++i)
		points.emplace_back(positions[i * 3], positions[i * 3 + 1], positions[i * 3 + 2]);

	faces.reserve(faces.size() + indices.size() / 3);
	for (std::size_t i = 0; i < indices.size(); i += 3)
		faces.push_back({ vertexOffset + indices[i], vertexOffset + indices[i + 1], vertexOffset + indices[i + 2] });
	return true;
}

// Repairs a world-space (points, faces) soup - built the same way
// shrinkWrapMeshes() builds its own - into a mesh
// CGAL::Polygon_mesh_processing's boolean corefinement can safely operate
// on. corefine_and_compute_union()'s own documented preconditions are
// !does_self_intersect() && does_bound_a_volume() on BOTH inputs - typical
// imported/concatenated meshes satisfy neither by default, so this exists
// to establish them (or fail cleanly if it can't). Returns false - repair
// failed, caller should abandon the boolean-union attempt entirely rather
// than risk feeding corefinement input it doesn't support - if the result
// still can't bound a volume afterward.
//
// Templated on Kernel (currently instantiated with
// Exact_predicates_inexact_constructions_kernel, same as elsewhere in this
// file, e.g. alpha_wrap_3) so a different kernel can be dropped in without
// duplicating this whole pipeline - tried Exact_predicates_exact_
// constructions_kernel here on the theory that corefine_and_compute_union()
// producing 28 near-zero-area sliver triangles along a real T-junction
// test case's intersection curve was a floating-point precision artifact.
// It was not: exact constructions produced BIT-FOR-BIT IDENTICAL sliver
// counts and areas, proving those slivers are a genuine EXACT geometric
// degeneracy in that configuration (two round-dimension cylinders meeting
// at a numerically tangent angle), not a rounding issue - so the exact
// kernel bought nothing and was reverted. The slivers themselves also
// turned out to be visually irrelevant (a true zero-area triangle renders
// as nothing whether present or not) - whatever is causing the actually-
// visible crease/facet artifact at the join is a SEPARATE, still-open
// question; don't re-attempt a kernel swap for it without new evidence.
// The shared soup-repair steps (repair_polygon_soup/orient_polygon_soup/
// is_polygon_soup_a_polygon_mesh/polygon_soup_to_polygon_mesh/stitch_borders/
// duplicate_non_manifold_vertices/remove_self_intersections) now live in
// MeshRepair::repairSoupToMesh() - shared with subdivideMesh()/
// reconstructSurfaceFromPoints() below and MeasurementController's Geodesic Distance
// resolver, which each used to duplicate this same pipeline independently (confirmed via
// search - none of the other three ever did non-manifold-vertex fixing, unlike this one).
// What's left here is specific to booleanUnionMeshes()'s own, stricter needs: corefine_and_
// compute_union()'s documented precondition is !does_self_intersect() && does_bound_a_volume()
// on BOTH inputs, i.e. a closed, watertight, volume-bounding mesh - not required for repair in
// general (an open panel is meant to stay open), which is why this stays a separate step layered
// on top rather than folded into the shared helper.
template <class Kernel>
bool tryBuildRepairedVolumeMesh(
	std::vector<typename Kernel::Point_3> points,
	std::vector<std::array<std::size_t, 3>> faces,
	CGAL::Surface_mesh<typename Kernel::Point_3>& outMesh)
{
	namespace PMP = CGAL::Polygon_mesh_processing;

	static_assert(std::is_same<Kernel, MeshRepair::Kernel>::value,
		"tryBuildRepairedVolumeMesh is only ever instantiated with MeshRepair::Kernel - "
		"see MeshRepair.h's doc comment for why a single fixed kernel is used throughout.");

	if (!MeshRepair::repairSoupToMesh(std::move(points), std::move(faces), outMesh))
		return false;

	if (PMP::does_self_intersect(outMesh))
		return false; // MeshRepair's best-effort removal didn't fully resolve it

	// orient_to_bound_a_volume()'s own documented precondition is
	// CGAL::is_closed(tm) - calling it on an open mesh (e.g. a cylinder
	// shell with no end caps, common in non-CAD test assets) is undefined
	// behavior, not a clean failure, and was confirmed to produce corrupted-
	// looking normals/shading rather than an error. does_bound_a_volume()
	// itself requires a closed mesh too, so an open mesh can never satisfy
	// this function's contract anyway - reject it explicitly here instead
	// of risking UB.
	if (!CGAL::is_closed(outMesh))
		return false;

	PMP::orient_to_bound_a_volume(outMesh);  // void return - does_bound_a_volume() below is the actual success check
	return PMP::does_bound_a_volume(outMesh);
}

} // namespace

namespace {
// Temporary diagnostic for the boolean-union pipeline - logs vertex/face
// counts, min/max/avg face area, and the highest vertex valence (number of
// incident faces) found. A fan-triangulated region (many thin triangles
// radiating from one hub vertex, confirmed visually on both end caps of a
// real test case) shows up unambiguously as one or a few vertices with a
// FAR higher valence than their neighbors, and/or a huge spread between
// min and max face area - this pins down WHERE in the pipeline (post-
// repair vs post-corefinement) the odd triangulation actually appears,
// rather than guessing again.
template <class Mesh>
void logBooleanUnionMeshStats(const char* label, const Mesh& m)
{
	std::size_t maxValence = 0;
	for (auto v : m.vertices())
	{
		const auto range = CGAL::halfedges_around_target(v, m);
		const std::size_t valence = static_cast<std::size_t>(std::distance(range.begin(), range.end()));
		maxValence = std::max(maxValence, valence);
	}
	double minArea = std::numeric_limits<double>::max(), maxArea = 0.0, sumArea = 0.0;
	for (auto f : m.faces())
	{
		const double area = CGAL::to_double(CGAL::Polygon_mesh_processing::face_area(f, m));
		minArea = std::min(minArea, area);
		maxArea = std::max(maxArea, area);
		sumArea += area;
	}
	const double avgArea = m.number_of_faces() > 0 ? sumArea / static_cast<double>(m.number_of_faces()) : 0.0;
	qDebug() << "[BooleanUnion]" << label << "verts" << m.number_of_vertices() << "faces" << m.number_of_faces()
	         << "maxValence" << maxValence << "faceArea min" << minArea << "max" << maxArea << "avg" << avgArea;
}
} // namespace

SceneMesh* SceneMesh::booleanUnionMeshes(const QVector<SceneMesh*>& meshes, const QString& mergedName,
                                          bool* outUsedRealUnion, bool allowMergeFallback)
{
	if (outUsedRealUnion)
		*outUsedRealUnion = false;

	if (meshes.isEmpty())
		return nullptr;

	// Single fallback exit point so every one of this function's several
	// "abandon the real union, use plain concatenation instead" returns
	// correctly reports that choice to the caller via outUsedRealUnion.
	// allowMergeFallback=false turns every one of those same exit points into
	// a plain "return nullptr" instead - see this function's own header doc
	// comment for why (ModelViewer::unionSelectedMeshes() uses this to ask
	// the user first, rather than silently combining differently from what
	// they asked for).
	auto fallback = [&]() -> SceneMesh* { return allowMergeFallback ? mergeMeshes(meshes, mergedName) : nullptr; };

	if (meshes.size() < 2 || !meshes[0])
		return fallback();

	// NOTE: exact-constructions kernel was tried here and reverted - it
	// produced BIT-FOR-BIT IDENTICAL results to the inexact kernel (same
	// sliver count, same minimum face area to 6 significant figures),
	// proving the degenerate faces are a genuine EXACT geometric
	// degeneracy in this configuration (not a floating-point rounding
	// artifact), so exact arithmetic bought nothing here - just added cost.
	using Kernel  = CGAL::Exact_predicates_inexact_constructions_kernel;
	using Point_3 = Kernel::Point_3;
	using Mesh    = CGAL::Surface_mesh<Point_3>;
	namespace PMP = CGAL::Polygon_mesh_processing;

	// Builds ONE mesh's own world-space (points, faces) soup - same baked-
	// geometry accessors as mergeMeshes()/shrinkWrapMeshes(), but for a
	// single input at a time (no vertexOffset concatenation needed here -
	// each mesh is repaired/converted to its own Surface_mesh independently,
	// then folded pairwise via corefine_and_compute_union() below).
	auto buildSoup = [](SceneMesh* mesh, std::vector<Point_3>& points, std::vector<std::array<std::size_t, 3>>& faces)
	{
		const std::vector<float>& pts = mesh->getTrsfPoints();
		const std::vector<unsigned int> srcIndices = mesh->indices();
		return appendValidatedCgalTriangleSoup(pts, srcIndices, points, faces);
	};

	// Fold pairwise across all of meshes, ALL-OR-NOTHING: if repair or
	// corefinement fails for ANY pair in the chain, abandon the whole
	// attempt and fall back to mergeMeshes()'s plain concatenation (today's
	// exact existing "Merge Selected" behavior) for the FULL original list,
	// rather than mixing partial real-union results with concatenated ones.
	// Simpler to reason about, and never worse than today's behavior.
	Mesh accumulated;
	{
		std::vector<Point_3> points;
		std::vector<std::array<std::size_t, 3>> faces;
		if (!buildSoup(meshes[0], points, faces))
			return fallback();
		qDebug() << "[BooleanUnion] mesh 0 soup: points" << points.size() << "faces" << faces.size();
		if (points.empty() || faces.empty()
			|| !tryBuildRepairedVolumeMesh<Kernel>(std::move(points), std::move(faces), accumulated))
			return fallback();
		logBooleanUnionMeshStats("mesh 0 after repair", accumulated);
	}

	for (int i = 1; i < meshes.size(); ++i)
	{
		if (!meshes[i])
			continue;

		std::vector<Point_3> points;
		std::vector<std::array<std::size_t, 3>> faces;
		if (!buildSoup(meshes[i], points, faces))
			return fallback();
		qDebug() << "[BooleanUnion] mesh" << i << "soup: points" << points.size() << "faces" << faces.size();

		Mesh next;
		if (points.empty() || faces.empty()
			|| !tryBuildRepairedVolumeMesh<Kernel>(std::move(points), std::move(faces), next))
			return fallback();
		logBooleanUnionMeshStats("mesh i after repair", next);

		// corefine_and_compute_union() modifies BOTH inputs in place
		// (inserting new vertices/edges along the intersection curve)
		// regardless of the result - neither is reused afterward here, so
		// that's harmless.
		Mesh unioned;
		if (!PMP::corefine_and_compute_union(accumulated, next, unioned))
			return fallback();
		logBooleanUnionMeshStats("after corefine_and_compute_union", unioned);

		accumulated = std::move(unioned);
	}

	if (accumulated.number_of_vertices() == 0 || accumulated.number_of_faces() == 0)
		return fallback();

	// corefine_and_compute_union() can introduce "needle" (near-zero-area
	// sliver) triangles along the new intersection curve - confirmed
	// directly via diagnostic logging: a real test case's minimum face area
	// dropped to ~3e-7 right after corefinement (vs. ~7 as the smallest
	// healthy triangle in either input, average ~227). A triangle that
	// degenerate has 2 of its 3 vertices nearly coincident, so its normal
	// (a cross product of two nearly-parallel edge vectors) is numerically
	// unstable and corrupts normal averaging at its vertices - visually,
	// dark/unlit-looking patches on an otherwise-correct merged shape.
	//
	// Two GLOBAL mesh-repair passes were tried and reverted here because
	// each had destructive side effects FAR beyond the actual slivers:
	// isotropic remeshing retriangulated the ENTIRE mesh (including
	// perfectly healthy flat caps/cylinder walls) into a chaotic fan
	// pattern; remove_almost_degenerate_faces()'s edge-collapse/flip
	// repair cascaded across the whole mesh, collapsing it from 170 to 35
	// vertices (170->35, 336->66 faces, confirmed via the same diagnostic
	// logging) just to clean up one or two triangles. Both tools operate
	// GLOBALLY on the mesh topology, which is the wrong scope for a
	// problem localized to a handful of triangles.
	//
	// The actual fix is the exact-constructions kernel now used throughout
	// this function (see tryBuildRepairedVolumeMesh()'s doc comment) -
	// this area-based exclusion is kept only as a defensive safety net for
	// whatever residual degenerate faces might still slip through (e.g. an
	// input that was already degenerate before corefinement ever ran), not
	// as the primary mechanism: compute each face's area once, and simply
	// IGNORE (not remove - no topology changes, no cascading side effects)
	// any face below a tiny relative-to-average threshold, both when
	// accumulating vertex normals and when writing out the final index
	// buffer. A genuinely healthy triangle is never anywhere close to
	// 1e-6x the mesh's own average face area, so this can't mistake real
	// (if small) geometry for a sliver.
	auto faceArea = accumulated.add_property_map<Mesh::Face_index, double>("f:area_tmp", 0.0).first;
	double areaSum = 0.0;
	for (Mesh::Face_index f : accumulated.faces())
	{
		const double area = CGAL::to_double(PMP::face_area(f, accumulated));
		faceArea[f] = area;
		areaSum += area;
	}
	const double avgFaceArea = accumulated.number_of_faces() > 0
		? areaSum / static_cast<double>(accumulated.number_of_faces()) : 0.0;
	constexpr double kDegenerateAreaRatio = 1.0e-6;
	const double degenerateAreaThreshold = avgFaceArea * kDegenerateAreaRatio;

	// Convert the final unioned Surface_mesh back to Vertex/index arrays -
	// same conversion shrinkWrapMeshes() uses for its own CGAL result
	// (brand-new geometry, no source UVs/skinning to carry over), except
	// each vertex is split per SHADING GROUP across sharp creases rather
	// than given one smoothly-blended normal, unlike shrinkWrapMeshes()'s
	// single compute_vertex_normals() call.
	//
	// Earlier rounds of this investigation ruled out degenerate/sliver
	// triangles (visually irrelevant - a true zero-area triangle renders as
	// nothing either way), exact-vs-inexact kernel precision (bit-for-bit
	// identical results), and normal-averaging CANCELLATION (a diagnostic
	// counting near-zero/weak per-vertex averages found zero such
	// vertices) as causes of the dark/faceted artifact seen right at the
	// T-junction seam. What none of those checked is the case where an
	// area-weighted average is STRONG (no cancellation at all) but still a
	// poor lighting compromise between two genuinely different face
	// normals meeting at a real sharp crease - exactly what a boolean
	// union between two cylinders produces at their seam. Smooth-shading
	// across a real sharp edge is a well-known source of a dark/muddy band
	// (the blended normal is wrong for both adjoining faces), and this
	// codebase already treats sharp angles as hard edges elsewhere -
	// AssImpModelLoader's PP_GSN_MAX_SMOOTHING_ANGLE=15 on import, and the
	// feature-edge wireframe system's 30-degree "sharp geometric crease"
	// threshold for a shared (non-split) edge.
	//
	// Tried 30 degrees first (the wireframe system's threshold) - it
	// visibly helped but didn't fully clean up the seam. That threshold is
	// tuned for "is this edge worth drawing as a visible line," a much
	// coarser bar than "is this angle shallow enough that BLENDING across
	// it still looks right under lighting" - a boolean union's true
	// intersection curve between two cylinders sweeps continuously from 0
	// degrees at the tangent points up to some maximum, so parts of it can
	// be shallower than 30 degrees yet still visibly wrong when smoothed.
	// AssImpModelLoader's own import-time smoothing-angle default (15) is
	// the more relevant precedent for a SHADING decision like this one, so
	// this uses that instead.
	//
	// Implementation: walk each vertex's incident faces in their natural
	// cyclic (halfedge) order, split the fan into runs wherever consecutive
	// faces' normals diverge past the crease threshold (or a degenerate
	// face sits between them), average each run's faces independently, and
	// emit one duplicated vertex per run. A vertex entirely surrounded by
	// coplanar-ish faces (the common case, e.g. mid-cylinder-wall
	// vertices) ends up with exactly one run, i.e. unchanged behavior from
	// before. This assumes a closed mesh (already confirmed above via
	// does_bound_a_volume/is_closed), so every vertex's fan is a full
	// cycle with no border halfedges to special-case.
	constexpr float kCreaseAngleDegrees = 15.0f;
	const float cosCreaseThresh = std::cos(kCreaseAngleDegrees * 3.14159265358979f / 180.0f);

	// Accumulated in plain float (QVector3D) rather than Kernel::Vector_3
	// arithmetic - this is only ever going into a rendering normal (float
	// precision is more than enough), and it sidesteps any doubt about
	// operator overload resolution mixing a raw double weight with the
	// exact kernel's own (non-double) FT number type.
	auto toQVector3D = [](const Kernel::Vector_3& v) {
		return QVector3D(static_cast<float>(CGAL::to_double(v.x())),
		                  static_cast<float>(CGAL::to_double(v.y())),
		                  static_cast<float>(CGAL::to_double(v.z())));
	};

	struct FanEntry
	{
		Mesh::Halfedge_index h{};
		QVector3D normal{0.0f, 0.0f, 0.0f};
		double area = 0.0;
		bool valid = false;
	};

	std::vector<Vertex> resultVertices;
	resultVertices.reserve(accumulated.number_of_vertices());
	std::unordered_map<Mesh::Halfedge_index, unsigned int> halfedgeVertexIndex;
	halfedgeVertexIndex.reserve(accumulated.number_of_halfedges());

	std::size_t splitVertexCount = 0;
	for (Mesh::Vertex_index v : accumulated.vertices())
	{
		std::vector<FanEntry> fan;
		for (Mesh::Halfedge_index h : CGAL::halfedges_around_target(v, accumulated))
		{
			FanEntry entry;
			entry.h = h;
			if (!accumulated.is_border(h))
			{
				const Mesh::Face_index f = accumulated.face(h);
				entry.area = faceArea[f];
				entry.valid = entry.area >= degenerateAreaThreshold;
				if (entry.valid)
					entry.normal = toQVector3D(PMP::compute_face_normal(f, accumulated));
			}
			fan.push_back(entry);
		}

		const int n = static_cast<int>(fan.size());
		if (n == 0)
			continue;

		// same[i] says whether fan[i] and its cyclic successor belong in
		// the same shading group (both valid and within the crease angle).
		std::vector<bool> same(n, false);
		for (int i = 0; i < n; ++i)
		{
			const int j = (i + 1) % n;
			same[i] = fan[i].valid && fan[j].valid
				&& QVector3D::dotProduct(fan[i].normal, fan[j].normal) >= cosCreaseThresh;
		}
		int breakIdx = -1;
		for (int i = 0; i < n; ++i)
		{
			if (!same[i]) { breakIdx = i; break; }
		}

		// Linearize the cyclic run: start right after a break (if any) so
		// the walk below never needs to wrap a group across it.
		std::vector<int> groupId(n, 0);
		const int startIdx = (breakIdx == -1) ? 0 : (breakIdx + 1) % n;
		int currentGroup = 0;
		int idx = startIdx;
		groupId[idx] = 0;
		for (int k = 1; k < n; ++k)
		{
			const int prevIdx = idx;
			idx = (idx + 1) % n;
			if (!same[prevIdx])
				++currentGroup;
			groupId[idx] = currentGroup;
		}
		const int groupCount = currentGroup + 1;
		if (groupCount > 1)
			++splitVertexCount;

		const Point_3& p = accumulated.point(v);
		const glm::vec3 pos(static_cast<float>(CGAL::to_double(p.x())),
		                     static_cast<float>(CGAL::to_double(p.y())),
		                     static_cast<float>(CGAL::to_double(p.z())));

		for (int g = 0; g < groupCount; ++g)
		{
			QVector3D sum(0.0f, 0.0f, 0.0f);
			for (int i = 0; i < n; ++i)
			{
				if (groupId[i] != g || !fan[i].valid)
					continue;
				sum += static_cast<float>(fan[i].area) * fan[i].normal;
			}
			QVector3D normal(0.0f, 0.0f, 0.0f);
			if (sum.lengthSquared() > 1.0e-12f)
			{
				sum.normalize();
				normal = sum;
			}
			else
			{
				// No valid (non-degenerate) face in this run - fall back to
				// any incident face's own normal so the shader never sees a
				// NaN from normalizing a zero vector.
				for (const FanEntry& e : fan)
				{
					if (!accumulated.is_border(e.h))
					{
						normal = toQVector3D(PMP::compute_face_normal(accumulated.face(e.h), accumulated));
						break;
					}
				}
			}

			Vertex vert{};
			vert.Color = glm::vec4(1.0f);
			vert.Tangent = glm::vec3(0.0f);
			vert.Bitangent = glm::vec3(0.0f);
			for (glm::vec2& uv : vert.TexCoords)
				uv = glm::vec2(0.0f);
			vert.Position = pos;
			vert.Normal = glm::vec3(normal.x(), normal.y(), normal.z());

			const unsigned int newIndex = static_cast<unsigned int>(resultVertices.size());
			resultVertices.push_back(vert);
			for (int i = 0; i < n; ++i)
			{
				if (groupId[i] == g && fan[i].valid)
					halfedgeVertexIndex.emplace(fan[i].h, newIndex);
			}
		}
	}
	qDebug() << "[BooleanUnion] crease-aware normal splitting:" << splitVertexCount
	         << "of" << accumulated.number_of_vertices() << "vertices split across a >="
	         << kCreaseAngleDegrees << "degree crease; total output vertices" << resultVertices.size();

	// Skip degenerate (near-zero-area) faces here too, same threshold as
	// above - a sliver contributes no meaningfully visible area, so
	// omitting it from the rendered index buffer entirely is imperceptible,
	// unlike trying to "repair" it via topology changes.
	std::vector<unsigned int> resultIndices;
	resultIndices.reserve(accumulated.number_of_faces() * 3);
	std::size_t skippedDegenerateFaces = 0;
	for (Mesh::Face_index f : accumulated.faces())
	{
		if (faceArea[f] < degenerateAreaThreshold)
		{
			++skippedDegenerateFaces;
			continue;
		}
		for (Mesh::Halfedge_index h : CGAL::halfedges_around_face(accumulated.halfedge(f), accumulated))
			resultIndices.push_back(halfedgeVertexIndex.at(h));
	}
	qDebug() << "[BooleanUnion] final: verts" << resultVertices.size() << "faces" << (resultIndices.size() / 3)
	         << "skipped degenerate faces" << skippedDegenerateFaces << "(of" << accumulated.number_of_faces() << ")"
	         << "area threshold" << degenerateAreaThreshold << "(avg" << avgFaceArea << ")";

	if (outUsedRealUnion)
		*outUsedRealUnion = true;

	SceneMesh* first = meshes.first();
	SceneMesh* result = new SceneMesh(first->_prog, mergedName, resultVertices, resultIndices,
	                                   first->_textures, first->_material,
	                                   first->_importState.skipOptimization(), first->getPrimitiveMode());

	// Same provenance fields mergeMeshes() copies from the (already
	// confirmed materially-compatible) first input.
	result->setSceneIndex(first->getSceneIndex());
	result->setOriginalMaterialIndex(first->getOriginalMaterialIndex());
	result->setSourceFile(first->getSourceFile());
	result->setSourceNodeName(first->getSourceNodeName());
	result->setSkinJoints(first->skinJoints());
	result->setVariantMappings(first->variantMappings());
	result->setAllVariantMaterials(first->allVariantMaterials());

	// Identity transform - the vertex data above is already world-space,
	// same convention as mergeMeshes()/shrinkWrapMeshes().
	result->setTranslationFast(QVector3D(0.0f, 0.0f, 0.0f));
	result->setRotationQuaternionFast(QQuaternion(), QVector3D(0.0f, 0.0f, 0.0f));
	result->setScalingFast(QVector3D(1.0f, 1.0f, 1.0f));
	result->setHasNegativeScale(false);
	result->setSceneRenderTransformFast(QMatrix4x4());

	result->fullUpdateRuntimeBounds();

	return result;
}

quint64 SceneMesh::getRenderMaterialSortKey() const
{
	return uniformStateSignature();
}

void SceneMesh::markUniformsDirty()
{
	_uniformStateSignatureDirty = true;
	_batchKeyDirty = true;
	RenderableMesh::markUniformsDirty();
}

void SceneMesh::resetSharedUniformStateCache()
{
	_currentUniformStateShader = nullptr;
	_currentUniformStateSignature = 0;
	_currentUniformStateHadDebugOverrides = false;
}

void SceneMesh::setProg(QOpenGLShaderProgram* prog)
{
	const bool progChanged = (_prog != prog);
	RenderableMesh::setProg(prog);
	if (progChanged)
	{
		_textureBindingsDirty = true;
		_uniformsDirty = true;
	}
}

void SceneMesh::ensureTextureVertexAttributes()
{
	// An evicted mesh is drawn from a batch (DrawBatcher calls this before it builds one); one without points has nothing to upload.
	if (_textures.empty() || hasUvAndTangentBuffers() || _points.empty() || _gpuEvicted || !QOpenGLContext::currentContext())
		return;
	qDebug() << "[VertexLayout]" << _name << "has textures but no UV/tangent buffers: uploading them";
	setupMesh(); // a texture-bearing mesh uploads its UV sets and tangents (zeros for a mesh without UVs)
}

void SceneMesh::prepareForDraw()
{
	if (!_textures.empty() && !hasUvAndTangentBuffers())
		ensureTextureVertexAttributes();
}

// Model-view matrix with the translation taken relative to the eye, composed in double precision. view is the camera's view
// matrix (rotation about the eye; its own translation is ignored), global and combined are the model matrices, eye the exact
// eye position in world space. The rotation block is the usual one; only the translation differs, so the large world
// translations cancel before they are rounded to float.
static QMatrix4x4 eyeRelativeModelView(const QMatrix4x4& view, const QMatrix4x4& global, const QMatrix4x4& combined, const double eye[3])
{
	const auto mul = [](const double* a, const double* b, double* out)
	{
		for (int col = 0; col < 4; ++col)
			for (int row = 0; row < 4; ++row)
			{
				double sum = 0.0;
				for (int k = 0; k < 4; ++k)
					sum += a[k * 4 + row] * b[col * 4 + k];
				out[col * 4 + row] = sum;
			}
	};
	double g[16], c[16], m[16], v[16], r[16];
	for (int i = 0; i < 16; ++i)
	{
		g[i] = global.constData()[i];
		c[i] = combined.constData()[i];
		v[i] = view.constData()[i];
	}
	mul(g, c, m);
	m[12] -= eye[0] * m[15];
	m[13] -= eye[1] * m[15];
	m[14] -= eye[2] * m[15];
	v[12] = v[13] = v[14] = 0.0;
	mul(v, m, r);
	QMatrix4x4 out;
	float* d = out.data();
	for (int i = 0; i < 16; ++i)
		d[i] = static_cast<float>(r[i]);
	return out;
}

void SceneMesh::render()
{
	if (!_vertexArrayObject.isCreated())
		return;
	prepareForDraw();

	QElapsedTimer renderTimer;
	const bool profiling = renderDiagnosticsEnabled();
	if (profiling)
		renderTimer.start();
	QElapsedTimer probeTimer;
	int probeSlot = 0;
	auto probeLap = [&]()
	{
		if (profiling)
		{
			recordRenderProbeMs(probeSlot++, static_cast<double>(probeTimer.nsecsElapsed()) / 1000000.0);
			probeTimer.restart();
		}
	};
	if (profiling)
		probeTimer.start();

	const QMatrix4x4& globalModelMatrix = currentGlobalModelMatrix();
	const QMatrix4x4 modelMatrix = globalModelMatrix * combinedRenderTransform();
	const QMatrix4x4& viewMatrix = currentViewMatrix();
	const QMatrix4x4 modelViewMatrix = viewMatrix * modelMatrix;

	// Skip the glUseProgram call when the pass loop already established this
	// program on the current context. renderMeshWithDisplayMode always
	// (re-)binds the correct program before calling render(), so the cached
	// value is authoritative at this point.
	bindProgramCached(_prog);
	probeLap(); // 0: matrix prep + program bind

	QElapsedTimer stageTimer;
	if (profiling)
		stageTimer.start();
	cacheTextureBindings();
	if (profiling)
		recordTextureCacheCpuMs(static_cast<double>(stageTimer.nsecsElapsed()) / 1000000.0);
	probeLap(); // 1: texture binding cache

	// Always upload the per-mesh transform state. Skipping identity meshes lets
	// them inherit the previous draw's model matrix from shader state, which
	// causes unrelated meshes later in render order to appear transformed.
	if (profiling)
		stageTimer.restart();
	int transformUniformUploads = 0;
	const DrawUniformLocations& drawLoc = drawUniformLocations();
	if (drawLoc.modelMatrix >= 0)
	{
		_prog->setUniformValue(drawLoc.modelMatrix, modelMatrix);
		++transformUniformUploads;
	}
	if (drawLoc.modelViewMatrix >= 0)
	{
		_prog->setUniformValue(drawLoc.modelViewMatrix, modelViewMatrix);
		++transformUniformUploads;
	}
	// Eye-relative model-view: the model-view matrix composed in double precision with the translation taken relative to the
	// eye, so its numbers stay small and the geometry does not jitter at deep zoom in a large model. Only when the exact eye
	// context belongs to this draw's view and the program has the uniforms; reset after the draw (below).
	bool eyeRelativeUploaded = false;
	if (drawLoc.eyeRelative >= 0 && drawLoc.eyeModelView >= 0)
	{
		double eye[3];
		if (RenderableMesh::eyeRelativeContextFor(viewMatrix, eye))
		{
			_prog->setUniformValue(drawLoc.eyeModelView, eyeRelativeModelView(viewMatrix, globalModelMatrix, combinedRenderTransformRef(), eye));
			_prog->setUniformValue(drawLoc.eyeRelative, true);
			eyeRelativeUploaded = true;
			transformUniformUploads += 2;
		}
	}
	if (drawLoc.normalMatrix >= 0)
	{
		_prog->setUniformValue(drawLoc.normalMatrix, modelViewMatrix.normalMatrix());
		++transformUniformUploads;
	}
	if (drawLoc.worldNormalMatrix >= 0)
	{
		_prog->setUniformValue(drawLoc.worldNormalMatrix, modelMatrix.normalMatrix());
		++transformUniformUploads;
	}
	if (drawLoc.hasSkinning >= 0)
	{
		_prog->setUniformValue(drawLoc.hasSkinning, hasSkinning());
		++transformUniformUploads;
	}
	if (drawLoc.jointCount >= 0)
	{
		_prog->setUniformValue(drawLoc.jointCount, static_cast<int>(jointPalette().size()));
		++transformUniformUploads;
	}
	if (hasSkinning() && !jointPalette().isEmpty())
	{
		const int maxJoints = std::min(static_cast<int>(jointPalette().size()), 128);
		for (int i = 0; i < maxJoints; ++i)
		{
			const QString uniformName = QStringLiteral("jointMatrices[%1]").arg(i);
			const int jointLocation = uniformLocationCached(uniformName);
			if (jointLocation >= 0)
				_prog->setUniformValue(jointLocation, jointPalette()[i]);
		}
		recordJointUniformUploads(maxJoints);
	}
	recordTransformUniformUploads(transformUniformUploads);
	if (profiling)
		recordTransformUniformCpuMs(static_cast<double>(stageTimer.nsecsElapsed()) / 1000000.0);
	probeLap(); // 2: transform uniforms

	const bool hasDebugUniformOverrides = !_debugUniformOverrides.isEmpty();
	const quint64 uniformSignature = uniformStateSignature();
	const bool sameUniformShader = (_currentUniformStateShader == _prog);
	const bool signatureMatches = sameUniformShader && (_currentUniformStateSignature == uniformSignature);
	const bool canReuseUniformState =
		sameUniformShader &&
		signatureMatches &&
		!hasDebugUniformOverrides &&
		!_currentUniformStateHadDebugOverrides;

	if (profiling)
		stageTimer.restart();
	if (!canReuseUniformState || _uniformsDirty)
	{
		const bool explicitDirty = _uniformsDirty;
		const bool shaderSwitch = !sameUniformShader;
		const bool signatureMismatch = sameUniformShader && !signatureMatches;
		const bool debugBlocked = hasDebugUniformOverrides || _currentUniformStateHadDebugOverrides;
		if (!_uniformsDirty)
			_uniformsDirty = true;
		setupUniformsOptimized();
		recordMaterialUniformRefresh(explicitDirty);
		recordMaterialRefreshReason(explicitDirty, shaderSwitch, signatureMismatch, debugBlocked);
	}
	else
	{
		recordMaterialUniformReuse();
	}
	if (profiling)
		recordMaterialUniformCpuMs(static_cast<double>(stageTimer.nsecsElapsed()) / 1000000.0);
	_currentUniformStateShader = _prog;
	_currentUniformStateSignature = uniformSignature;
	_currentUniformStateHadDebugOverrides = hasDebugUniformOverrides;
	probeLap(); // 3: material signature + uniform refresh

	if (profiling)
		stageTimer.restart();
	uploadAnalysisOverlayUniforms(); // every draw - see its definition
	if (profiling)
		recordTransformUniformCpuMs(static_cast<double>(stageTimer.nsecsElapsed()) / 1000000.0);

	// Apply debug uniform overrides (TextureDebugPanel extension toggles).
	// Called unconditionally — NOT inside the _uniformsDirty gate — so the
	// shader reflects the user's toggle state every frame even when the
	// uniform cache is clean.
	applyDebugUniformOverrides();
	probeLap(); // 4: analysis overlay + debug overrides

	// Bind textures efficiently
	if (profiling)
		stageTimer.restart();
	bindTexturesOptimized();
	applyDebugTextureOverrides();  // TextureDebugPanel per-unit overrides
	if (profiling)
		recordTextureBindCpuMs(static_cast<double>(stageTimer.nsecsElapsed()) / 1000000.0);
	probeLap(); // 5: texture binds

	// Set render state efficiently
	if (profiling)
		stageTimer.restart();
	setRenderStateOptimized();
	if (profiling)
		recordRenderStateCpuMs(static_cast<double>(stageTimer.nsecsElapsed()) / 1000000.0);
	probeLap(); // 6: render state
	
	// Transparent draws must NOT write depth, but should still depth-test.	
	constexpr GLboolean prevDepthMask = GL_TRUE;
	if (isTransparent() && needsDepthMaskOff()) glDepthMask(GL_FALSE);

	// A selected opaque mesh is pulled slightly toward the camera so its selection colour is not hidden by meshes that occupy
	// the same place (see ScopedSelectionDepthBias). Transparent meshes are blended and do not write depth, so they are left alone.
	ScopedSelectionDepthBias selectionDepthBias(*this,
		isSelected() && _primitiveMode == GL_TRIANGLES && !isTransparent());

	// Imported/material-authored wireframe applies to triangle color draws.
	// Analysis overlays retain the viewport mode; points/lines and shadow/pick
	// paths keep their existing primitive and visibility behavior.
	ScopedMaterialWireframe materialWireframe(*this,
		_material.wireframe() && _primitiveMode == GL_TRIANGLES && !hasAnalysisOverlay());

	// Surface Analysis overlay (draft-angle-style flat colormap) - REPLACES
	// the normal draw entirely, not an extra pass (same surface/depth, would
	// just z-fight; the overlay is meant to override normal appearance).
	// This duplicates RenderableMesh::render()'s own copy of this branch
	// because SceneMesh::render() (this function) is this app's actual
	// per-frame draw call for every loaded mesh - every real call site in
	// ViewportWidget.cpp holds a SceneMesh*, and this function's own
	// declaration in SceneMesh.h hides RenderableMesh::render() via normal
	// C++ name lookup, so the base class version (and its own flat-overlay
	// branch) is never reached for a live SceneMesh no matter how correctly
	// the overlay's data/attributes were uploaded and bound elsewhere.
	if (_hasAnalysisFlatOverlay && _analysisFlatVAO.isCreated())
	{
		if (profiling)
			stageTimer.restart();
		_analysisFlatVAO.bind();
		glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(_analysisFlatVertexCount));
		_analysisFlatVAO.release();
		recordDrawCall(false, isTransparent());
		if (profiling)
			recordDrawCpuMs(static_cast<double>(stageTimer.nsecsElapsed()) / 1000000.0);
	}
	else
	{
		ensureResident();
		_vertexArrayObject.bind();

		// Adjust vertex count based on primitive mode
		GLsizei drawCount = _nVerts;

		// For point rendering, use point size
		if (_primitiveMode == GL_POINTS)
		{
			// The main scene vertex shader does not write gl_PointSize, so fixed-function point sizing must remain
			// active. Enabling GL_PROGRAM_POINT_SIZE here would make the requested per-mesh size undefined/ignored.
			glDisable(GL_PROGRAM_POINT_SIZE);
			glPointSize(_primitivePointSize);
		}

		// For line rendering, use line width
		if (_primitiveMode == GL_LINES || _primitiveMode == GL_LINE_STRIP || _primitiveMode == GL_LINE_LOOP)
		{
			glLineWidth(_primitiveLineWidth);
		}

		// Draw indexed primitives when an element buffer exists, otherwise fall
		// back to array drawing for glTF point/line primitives that omit indices.
		probeLap(); // 7: wireframe scope, VAO bind, per-draw GL state
		if (profiling)
			stageTimer.restart();
		if (_indices.empty())
		{
			if (!_drawRangesActive)
				glDrawArrays(_primitiveMode, 0, drawCount);
			else if (!_drawFirsts.empty())
				glMultiDrawArrays(_primitiveMode, _drawFirsts.data(), _drawCounts.data(), static_cast<GLsizei>(_drawFirsts.size()));
		}
		else
		{
			// Interaction-time LOD: _hasLod1 is only ever true for eligible rigid
			// triangle meshes (see optimizeMesh()'s eligibility gate), so no extra
			// primitive-mode check is needed here - explicit EBO rebind rather
			// than relying on residual VAO state, since the same VAO is reused
			// across frames for both tiers.
			const bool drawLod1 = _hasLod1 && RenderableMesh::lodPolicyActive();
			if (drawLod1)
				glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, _lodIndexBuffer.bufferId());
			else
				glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, _indexBuffer.bufferId());
			glDrawElements(_primitiveMode, drawLod1 ? static_cast<GLsizei>(_nVertsLod1) : drawCount, GL_UNSIGNED_INT, nullptr);
		}
		recordDrawCall(!_indices.empty(), isTransparent(),
			_primitiveMode == GL_TRIANGLES
				? static_cast<qint64>((_hasLod1 && !_indices.empty() && RenderableMesh::lodPolicyActive() ? _nVertsLod1 : drawCount) / 3)
				: 0);
		if (profiling)
			recordDrawCpuMs(static_cast<double>(stageTimer.nsecsElapsed()) / 1000000.0);
		if (_primitiveMode == GL_POINTS)
			glPointSize(1.0f);
		if (_primitiveMode == GL_LINES || _primitiveMode == GL_LINE_STRIP || _primitiveMode == GL_LINE_LOOP)
			glLineWidth(1.0f);

		_vertexArrayObject.release();
	}

	probeLap(); // 8: draw + VAO release (plus mesh-wireframe scope exit)
	// Other draws that share this program (floor, batches) must see the default again.
	if (eyeRelativeUploaded)
		_prog->setUniformValue(drawLoc.eyeRelative, false);
	if (isTransparent()) glDepthMask(prevDepthMask); // restore immediately
	if (profiling)
		recordAssImpRenderCpuMs(static_cast<double>(renderTimer.nsecsElapsed()) / 1000000.0);
}

void SceneMesh::prepareBatchDraw(QOpenGLShaderProgram* prog)
{
	setProg(prog);
	bindProgramCached(_prog);
	cacheTextureBindings();

	// The batch geometry already carries each part's own transform, so only the global model matrix remains.
	const QMatrix4x4 modelMatrix = currentGlobalModelMatrix();
	const QMatrix4x4 modelViewMatrix = currentViewMatrix() * modelMatrix;
	const DrawUniformLocations& drawLoc = drawUniformLocations();
	int transformUniformUploads = 0;
	if (drawLoc.modelMatrix >= 0)
	{
		_prog->setUniformValue(drawLoc.modelMatrix, modelMatrix);
		++transformUniformUploads;
	}
	if (drawLoc.modelViewMatrix >= 0)
	{
		_prog->setUniformValue(drawLoc.modelViewMatrix, modelViewMatrix);
		++transformUniformUploads;
	}
	if (drawLoc.normalMatrix >= 0)
	{
		_prog->setUniformValue(drawLoc.normalMatrix, modelViewMatrix.normalMatrix());
		++transformUniformUploads;
	}
	if (drawLoc.worldNormalMatrix >= 0)
	{
		_prog->setUniformValue(drawLoc.worldNormalMatrix, modelMatrix.normalMatrix());
		++transformUniformUploads;
	}
	if (drawLoc.hasSkinning >= 0)
	{
		_prog->setUniformValue(drawLoc.hasSkinning, false);
		++transformUniformUploads;
	}
	if (drawLoc.jointCount >= 0)
	{
		_prog->setUniformValue(drawLoc.jointCount, 0);
		++transformUniformUploads;
	}
	recordTransformUniformUploads(transformUniformUploads);

	// Same uniform-state reuse as render(): meshes of one batch share a signature, so this normally refreshes
	// only when the batch's material differs from the previous draw.
	const bool hasDebugUniformOverrides = !_debugUniformOverrides.isEmpty();
	const quint64 uniformSignature = uniformStateSignature();
	const bool sameUniformShader = (_currentUniformStateShader == _prog);
	const bool signatureMatches = sameUniformShader && (_currentUniformStateSignature == uniformSignature);
	const bool canReuseUniformState =
		sameUniformShader &&
		signatureMatches &&
		!hasDebugUniformOverrides &&
		!_currentUniformStateHadDebugOverrides;
	if (!canReuseUniformState || _uniformsDirty)
	{
		const bool explicitDirty = _uniformsDirty;
		const bool shaderSwitch = !sameUniformShader;
		const bool signatureMismatch = sameUniformShader && !signatureMatches;
		const bool debugBlocked = hasDebugUniformOverrides || _currentUniformStateHadDebugOverrides;
		if (!_uniformsDirty)
			_uniformsDirty = true;
		setupUniformsOptimized();
		recordMaterialUniformRefresh(explicitDirty);
		recordMaterialRefreshReason(explicitDirty, shaderSwitch, signatureMismatch, debugBlocked);
	}
	else
	{
		recordMaterialUniformReuse();
	}
	_currentUniformStateShader = _prog;
	_currentUniformStateSignature = uniformSignature;
	_currentUniformStateHadDebugOverrides = hasDebugUniformOverrides;

	uploadAnalysisOverlayUniforms();
	applyDebugUniformOverrides();
	bindTexturesOptimized();
	applyDebugTextureOverrides();
	setRenderStateOptimized();
}

void SceneMesh::renderWireframeFast(QOpenGLShaderProgram* wireProg)
{
	if (!_vertexArrayObject.isCreated() || !wireProg)
		return;

	// Wireframe retains its geometry-first appearance except for authored BLEND
	// vertex alpha. Material-only opacity/transmission keep the existing contract.
	// Skinned meshes are fully supported: joint matrices are uploaded below.
	// Clip planes are handled by the caller (useWireShader gated on activeClipPlaneIndex < 0),
	// so we never reach here while a clip plane is active.
	//
	// IMPORTANT: do not call render() as a fallback here. render() rebinds _fgShader via
	// bindProgramCached, which corrupts the wireframe shader binding for subsequent meshes
	// (Qt's glUniform* calls apply to the currently-bound program, not to wireProg).

	// The caller sets hasVertexColors / hasAlbedoMap / hasSkinning / jointCount to their
	// default (false / false / false / 0) once before the mesh loop. We only upload a
	// uniform when it differs from that default, and restore it immediately after the draw.
	// For a pure CAD assembly this reduces to 2 GL calls per mesh: modelMatrix + baseColor.

	// The two per-mesh uniforms are looked up once per program, not by name for every mesh of every frame.
	static const QOpenGLShaderProgram* cachedProgram = nullptr;
	static GLuint cachedProgramId = 0;
	static int modelMatrixLocation = -1;
	static int baseColorLocation = -1;
	if (cachedProgram != wireProg || cachedProgramId != wireProg->programId())
	{
		cachedProgram = wireProg;
		cachedProgramId = wireProg->programId();
		modelMatrixLocation = wireProg->uniformLocation("modelMatrix");
		baseColorLocation = wireProg->uniformLocation("baseColor");
	}
	const QMatrix4x4 modelMatrix = currentGlobalModelMatrix() * combinedRenderTransform();
	if (modelMatrixLocation >= 0)
		wireProg->setUniformValue(modelMatrixLocation, modelMatrix);
	if (baseColorLocation >= 0)
		wireProg->setUniformValue(baseColorLocation, _material.albedoColor());
	ScopedWireVertexAlpha vertexAlpha(wireProg,
		_hasVertexColors && _material.blendMode() == Material::BlendMode::Alpha);

	if (_hasVertexColors)
		wireProg->setUniformValue("hasVertexColors", true);

	const bool hasAlbedo = _material.hasAlbedoMap() && _material.albedoTextureId() != 0;
	if (hasAlbedo)
	{
		wireProg->setUniformValue("hasAlbedoMap", true);
		bindTextureUnitCached(GL_TEXTURE0, static_cast<GLuint>(_material.albedoTextureId()));
	}

	// Skinning — upload joint palette so animated meshes deform correctly in wire mode.
	// For non-skinned meshes (the common assembly case) this block is skipped entirely.
	const bool skinned = hasSkinning() && !jointPalette().isEmpty();
	if (skinned)
	{
		const int count = std::min(static_cast<int>(jointPalette().size()), 128);
		wireProg->setUniformValue("hasSkinning", true);
		wireProg->setUniformValue("jointCount",  count);
		// Upload per element: sizeof(QMatrix4x4) = 68 bytes (float m[4][4] + int flagBits),
		// so a bulk reinterpret_cast of QVector data misaligns every matrix after [0].
		// OpenGL guarantees consecutive locations for array elements, so baseLoc+i is correct.
		const int baseLoc = wireProg->uniformLocation("jointMatrices[0]");
		if (baseLoc >= 0)
			for (int i = 0; i < count; ++i)
				glUniformMatrix4fv(baseLoc + i, 1, GL_FALSE, jointPalette()[i].constData());
	}

	ensureResident();
	_vertexArrayObject.bind();
	if (_indices.empty())
		glDrawArrays(_primitiveMode, 0, _nVerts);
	else
	{
		// Same interaction-time tier as render(), with the same explicit element-buffer rebind: the VAO is shared by both
		// tiers and by render(), so its element-buffer binding may be left on either one by an earlier draw. Hollow Mesh
		// and the wire pass of Mesh Edges otherwise drew every triangle of a large model while the camera moved.
		const bool drawLod1 = _hasLod1 && RenderableMesh::lodPolicyActive();
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, drawLod1 ? _lodIndexBuffer.bufferId() : _indexBuffer.bufferId());
		glDrawElements(_primitiveMode, drawLod1 ? static_cast<GLsizei>(_nVertsLod1) : static_cast<GLsizei>(_nVerts), GL_UNSIGNED_INT, nullptr);
	}
	_vertexArrayObject.release();

	// Restore any non-default uniforms so the next mesh starts clean.
	if (_hasVertexColors)
		wireProg->setUniformValue("hasVertexColors", false);
	if (hasAlbedo)
		wireProg->setUniformValue("hasAlbedoMap", false);
	if (skinned)
	{
		wireProg->setUniformValue("hasSkinning", false);
		wireProg->setUniformValue("jointCount",  0);
	}
}

void SceneMesh::prepareWireBatchDraw(QOpenGLShaderProgram* wireProg, bool selected)
{
	if (!wireProg)
		return;
	// The batch geometry already carries each part's own transform, so only the global model matrix remains.
	wireProg->setUniformValue("modelMatrix", currentGlobalModelMatrix());
	wireProg->setUniformValue("baseColor", _material.albedoColor());
	wireProg->setUniformValue("hasVertexColors", _hasVertexColors);
	wireProg->setUniformValue("selected", selected);
	const bool hasAlbedo = _material.hasAlbedoMap() && _material.albedoTextureId() != 0;
	wireProg->setUniformValue("hasAlbedoMap", hasAlbedo);
	if (hasAlbedo)
		bindTextureUnitCached(GL_TEXTURE0, static_cast<GLuint>(_material.albedoTextureId()));
}

void SceneMesh::finishWireBatchDraw(QOpenGLShaderProgram* wireProg)
{
	if (!wireProg)
		return;
	if (_hasVertexColors)
		wireProg->setUniformValue("hasVertexColors", false);
	if (_material.hasAlbedoMap() && _material.albedoTextureId() != 0)
		wireProg->setUniformValue("hasAlbedoMap", false);
}

quint64 SceneMesh::drawGroupKey() const
{
	// The program is deliberately not part of the key: a batch is drawn with whichever program the pass uses, and
	// the caller only batches while that is a single program. Selection is deliberately not part of it either: a
	// selected mesh stays in its group and the group is drawn in an unselected and a selected pass (the only thing
	// selection changes for an opaque mesh is the "selected" uniform), so selecting does not move meshes between batches.
	if (_batchKeyDirty)
	{
		_cachedBatchKey = computeUniformStateSignature(false);
		_batchKeyDirty = false;
	}
	return _cachedBatchKey;
}

void SceneMesh::addMemoryUsage(MeshMemoryUsage& u) const
{
	const auto bytes = [](const auto& v) { return static_cast<qint64>(v.capacity()) * static_cast<qint64>(sizeof(typename std::decay_t<decltype(v)>::value_type)); };
	++u.meshes;
	u.vertices += static_cast<qint64>(_points.size() / 3);
	u.triangles += static_cast<qint64>(_indices.size() / 3);
	u.vertexStructs += bytes(_vertices) + bytes(_baseVertices);
	u.points += bytes(_points);
	u.normals += bytes(_normals);
	u.colors += bytes(_colors);
	u.texCoords += bytes(_texCoords);
	u.tangents += bytes(_tangents) + bytes(_bitangents);
	u.joints += bytes(_jointIndices) + bytes(_jointWeights);
	u.indices += bytes(_indices);
	u.worldPoints += bytes(getTrsfPoints());
	u.lodIndices += bytes(_pendingLod1Indices) + bytes(_lod1Indices);
	u.edges += bytes(_featureEdgeIndices) + bytes(_preparedFeatureEdges) + _importState.occDataBytes();
	u.caches += bytes(_triangleAdjacencyCache) + bytes(_detectedCircularLoopsCache)
		+ static_cast<qint64>(_occTriangleFaceLookup.size()) * 40;
	u.morph += static_cast<qint64>(_morphTargets.size()) * 64;
}

bool SceneMesh::isStaticBatchCandidate() const
{
	return isBatchCandidate(false);
}

bool SceneMesh::isBatchCandidate(bool transparent) const
{
	return _primitiveMode == GL_TRIANGLES
		&& !_indices.empty()
		&& isTransparent() == transparent
		&& !hasSkinning()
		&& !hasMorphTargets()
		&& !hasAnalysisOverlay()
		&& (!transparent || !isSelected()) // a transparent run is drawn in sort order under one set of uniforms
		&& !hasNegativeScale()
		&& !_material.wireframe()
		&& !_material.hasVolumeScattering()
		&& !_material.hasTransmission()
		&& _material.diffuseTransmissionFactor() <= 0.0f
		&& !_zebraStripeActive
		&& _debugUniformOverrides.isEmpty();
}

quint64 SceneMesh::uniformStateSignature() const
{
	if (!_uniformStateSignatureDirty)
		return _cachedUniformStateSignature;

	_cachedUniformStateSignature = computeUniformStateSignature(true);
	_uniformStateSignatureDirty = false;
	return _cachedUniformStateSignature;
}

quint64 SceneMesh::computeUniformStateSignature(bool includeSelection) const
{
	quint64 hash = kFnvOffset;

	mixInt(hash, static_cast<int>(_primitiveMode));
	mixBool(hash, _hasVertexColors);
	mixBool(hash, hasNegativeScale());
	if (includeSelection)
		mixBool(hash, isSelected());

	mixVec3(hash, _material.ambient());
	mixVec3(hash, _material.diffuse());
	mixVec3(hash, _material.specular());

	mixInt(hash, static_cast<int>(_material.blendMode()));
	mixBool(hash, _material.twoSided());
	mixBool(hash, _material.isUnlit());
	mixBool(hash, _material.hasClearcoat());
	mixBool(hash, _material.hasSheen());
	mixBool(hash, _material.hasTransmission());
	mixBool(hash, _material.getUseSpecularGlossiness());

	mixFloat(hash, _material.opacity());
	mixFloat(hash, _material.alphaThreshold());
	mixFloat(hash, _material.metalness());
	mixFloat(hash, _material.roughness());
	mixFloat(hash, _material.normalScale());
	mixFloat(hash, _material.occlusionStrength());
	mixFloat(hash, _material.transmission());
	mixFloat(hash, _material.ior());
	mixFloat(hash, _material.clearcoat());
	mixFloat(hash, _material.clearcoatRoughness());
	mixFloat(hash, _material.sheenRoughness());
	mixFloat(hash, _material.shininess());
	mixFloat(hash, _material.specularFactor());
	mixFloat(hash, _material.glossinessFactor());
	mixFloat(hash, _material.anisotropyStrength());
	mixFloat(hash, _material.anisotropyRotation());
	mixFloat(hash, _material.iridescenceFactor());
	mixFloat(hash, _material.iridescenceIor());
	mixFloat(hash, _material.iridescenceThicknessMin());
	mixFloat(hash, _material.iridescenceThicknessMax());
	mixFloat(hash, _material.thicknessFactor());
	mixFloat(hash, _material.attenuationDistance());
	mixFloat(hash, _material.dispersion());
	mixFloat(hash, _material.emissiveStrength());
	mixFloat(hash, _material.diffuseTransmissionFactor());

	mixVec3(hash, _material.albedoColor());
	mixVec3(hash, _material.emissive());
	mixVec3(hash, _material.diffuseColor());
	mixVec3(hash, _material.specularColor());
	mixVec3(hash, _material.specularColorFactor());
	mixVec3(hash, _material.sheenColor());
	mixVec3(hash, _material.attenuationColor());
	mixVec3(hash, _material.multiScatterColor());
	mixVec3(hash, _material.diffuseTransmissionColorFactor());

	mixBool(hash, _material.hasThicknessAlpha());
	mixBool(hash, _material.hasVolumeScattering());
	mixBool(hash, _material.scatterThin());
	mixFloat(hash, _material.scatterStrength());
	mixFloat(hash, _material.scatterAnisotropy());
	mixBool(hash, _material.isGLTFMaterial());
	mixBool(hash, _material.isOpacityMapInverted());

	auto mixTextureState = [&](bool hasMap, unsigned int textureId, int texCoord,
		const QVector2D& offset, const QVector2D& scale, float rotation)
	{
		mixBool(hash, hasMap);
		mixInt(hash, static_cast<int>(textureId));
		mixInt(hash, texCoord);
		mixFloat(hash, offset.x());
		mixFloat(hash, offset.y());
		mixFloat(hash, scale.x());
		mixFloat(hash, scale.y());
		mixFloat(hash, rotation);
	};

	mixTextureState(_material.hasAlbedoMap(), _material.albedoTextureId(), _material.albedoTexCoord(),
		_material.albedoTexOffset(), _material.albedoTexScale(), _material.albedoTexRotation());
	mixTextureState(_material.hasMetallicMap(), _material.metallicTextureId(), _material.metallicTexCoord(),
		_material.metallicTexOffset(), _material.metallicTexScale(), _material.metallicTexRotation());
	mixTextureState(_material.hasRoughnessMap(), _material.roughnessTextureId(), _material.roughnessTexCoord(),
		_material.roughnessTexOffset(), _material.roughnessTexScale(), _material.roughnessTexRotation());
	mixTextureState(_material.hasNormalMap(), _material.normalTextureId(), _material.normalTexCoord(),
		_material.normalTexOffset(), _material.normalTexScale(), _material.normalTexRotation());
	mixTextureState(_material.hasAOMap(), _material.occlusionTextureId(), _material.occlusionTexCoord(),
		_material.occlusionTexOffset(), _material.occlusionTexScale(), _material.occlusionTexRotation());
	mixTextureState(_material.hasEmissiveMap(), _material.emissiveTextureId(), _material.emissiveTexCoord(),
		_material.emissiveTexOffset(), _material.emissiveTexScale(), _material.emissiveTexRotation());
	mixTextureState(_material.hasHeightMap(), _material.heightTextureId(), _material.heightTexCoord(),
		_material.heightTexOffset(), _material.heightTexScale(), _material.heightTexRotation());
	mixTextureState(_material.hasOpacityMap(), _material.opacityTextureId(), _material.opacityTexCoord(),
		_material.opacityTexOffset(), _material.opacityTexScale(), _material.opacityTexRotation());
	mixTextureState(_material.hasTransmissionMap(), _material.transmissionTextureId(), _material.transmissionTexCoord(),
		_material.transmissionTexOffset(), _material.transmissionTexScale(), _material.transmissionTexRotation());
	mixTextureState(_material.hasIORMap(), _material.iorTextureId(), _material.iorTexCoord(),
		_material.iorTexOffset(), _material.iorTexScale(), _material.iorTexRotation());
	mixTextureState(_material.hasSheenColorMap(), _material.sheenColorTextureId(), _material.sheenColorTexCoord(),
		_material.sheenColorTexOffset(), _material.sheenColorTexScale(), _material.sheenColorTexRotation());
	mixTextureState(_material.hasSheenRoughnessMap(), _material.sheenRoughnessTextureId(), _material.sheenRoughnessTexCoord(),
		_material.sheenRoughnessTexOffset(), _material.sheenRoughnessTexScale(), _material.sheenRoughnessTexRotation());
	mixTextureState(_material.hasClearcoatColorMap(), _material.clearcoatColorTextureId(), _material.clearcoatColorTexCoord(),
		_material.clearcoatColorTexOffset(), _material.clearcoatColorTexScale(), _material.clearcoatColorTexRotation());
	mixTextureState(_material.hasClearcoatRoughnessMap(), _material.clearcoatRoughnessTextureId(), _material.clearcoatRoughnessTexCoord(),
		_material.clearcoatRoughnessTexOffset(), _material.clearcoatRoughnessTexScale(), _material.clearcoatRoughnessTexRotation());
	mixTextureState(_material.hasClearcoatNormalMap(), _material.clearcoatNormalTextureId(), _material.clearcoatNormalTexCoord(),
		_material.clearcoatNormalTexOffset(), _material.clearcoatNormalTexScale(), _material.clearcoatNormalTexRotation());
	mixTextureState(_material.hasSpecularFactorMap(), _material.specularFactorTextureId(), _material.specularFactorTexCoord(),
		_material.specularFactorTexOffset(), _material.specularFactorTexScale(), _material.specularFactorTexRotation());
	mixTextureState(_material.hasSpecularColorMap(), _material.specularColorTextureId(), _material.specularColorTexCoord(),
		_material.specularColorTexOffset(), _material.specularColorTexScale(), _material.specularColorTexRotation());
	mixTextureState(_material.hasDiffuseMap(), _material.diffuseTextureId(), _material.diffuseTexCoord(),
		_material.diffuseTexOffset(), _material.diffuseTexScale(), _material.diffuseTexRotation());
	mixTextureState(_material.hasSpecularGlossinessMap(), _material.specularGlossinessTextureId(), _material.specularGlossinessTexCoord(),
		_material.specularGlossinessTexOffset(), _material.specularGlossinessTexScale(), _material.specularGlossinessTexRotation());
	mixTextureState(_material.hasAnisotropyMap(), _material.anisotropyTextureId(), _material.anisotropyTexCoord(),
		_material.anisotropyTexOffset(), _material.anisotropyTexScale(), _material.anisotropyTexRotation());
	mixTextureState(_material.hasIridescenceMap(), _material.iridescenceTextureId(), _material.iridescenceTexCoord(),
		_material.iridescenceTexOffset(), _material.iridescenceTexScale(), _material.iridescenceTexRotation());
	mixTextureState(_material.hasIridescenceThicknessMap(), _material.iridescenceThicknessTextureId(), _material.iridescenceThicknessTexCoord(),
		_material.iridescenceThicknessTexOffset(), _material.iridescenceThicknessTexScale(), _material.iridescenceThicknessTexRotation());
	mixTextureState(_material.hasThicknessMap(), _material.thicknessTextureId(), _material.thicknessTexCoord(),
		_material.thicknessTexOffset(), _material.thicknessTexScale(), _material.thicknessTexRotation());
	mixTextureState(_material.hasDiffuseTransmissionMap(), _material.diffuseTransmissionTextureId(), _material.diffuseTransmissionTexCoord(),
		_material.diffuseTransmissionTexOffset(), _material.diffuseTransmissionTexScale(), _material.diffuseTransmissionTexRotation());
	mixTextureState(_material.hasDiffuseTransmissionColorMap(), _material.diffuseTransmissionColorTextureId(), _material.diffuseTransmissionColorTexCoord(),
		_material.diffuseTransmissionColorTexOffset(), _material.diffuseTransmissionColorTexScale(), _material.diffuseTransmissionColorTexRotation());

	const auto metallicPacking = _material.packingFor(QStringLiteral("metallic"));
	const auto roughnessPacking = _material.packingFor(QStringLiteral("roughness"));
	const auto aoPacking = _material.packingFor(QStringLiteral("ao"));
	const auto opacityPacking = _material.packingFor(QStringLiteral("opacity"));
	mixInt(hash, metallicPacking.channel);
	mixBool(hash, metallicPacking.invert);
	mixFloat(hash, metallicPacking.scale);
	mixFloat(hash, metallicPacking.bias);
	mixInt(hash, roughnessPacking.channel);
	mixBool(hash, roughnessPacking.invert);
	mixFloat(hash, roughnessPacking.scale);
	mixFloat(hash, roughnessPacking.bias);
	mixInt(hash, aoPacking.channel);
	mixBool(hash, aoPacking.invert);
	mixFloat(hash, aoPacking.scale);
	mixFloat(hash, aoPacking.bias);
	mixInt(hash, opacityPacking.channel);
	mixBool(hash, opacityPacking.invert);
	mixFloat(hash, opacityPacking.scale);
	mixFloat(hash, opacityPacking.bias);

	return hash;
}

namespace
{
	// Interaction-time LOD1 tuning - both are judgment calls (this is the
	// first use of meshopt_simplify in this codebase, unlike the cache/
	// overdraw/fetch passes below which had an established precedent to
	// anchor to) and should be retuned after visually validating against
	// real large assemblies. kLod1TriangleRatio: target fraction of LOD0's
	// triangle count: 22% keeps a coarse tier recognizable while still
	// meaningfully cutting draw cost. kLod1TargetError: meshopt_simplify's
	// error is expressed relative to mesh extent, so 0.02 (2%) is a ceiling
	// meant to stop simplification going visibly mushy before it reaches the
	// triangle-count target.
	constexpr float  kLod1TriangleRatio = 0.22f;
	constexpr float  kLod1TargetError = 0.02f;
	// Below this triangle count, a mesh is cheap enough that generating and
	// drawing a second tier for it isn't worth the simplification cost paid
	// once at load time - small parts (fasteners, brackets) that appear by
	// the hundreds in mechanical assemblies dominate mesh COUNT but not
	// triangle cost.
	// Default only: QSettings "lodMinTriangles" overrides it (read once per session, see lodMinTriangleCount()).
	constexpr size_t kLodMinTriangleCountDefault = 2000;

	// Smallest mesh that gets an interaction-time LOD1 tier. 5000 left the typical part of a 40,000-part assembly (a few
	// thousand triangles) at full cost while the model was being orbited, so the default is lower; a part this small costs
	// about a millisecond to simplify once at load.
	size_t lodMinTriangleCount()
	{
		static const size_t value = static_cast<size_t>(
			qBound(300, QSettings().value(QStringLiteral("lodMinTriangles"), static_cast<int>(kLodMinTriangleCountDefault)).toInt(), 1000000));
		return value;
	}
}

bool SceneMesh::optimizeGeometry(std::vector<Vertex>& vertices, std::vector<unsigned int>& indices, bool allowLod,
	std::vector<unsigned int>& outLod1Indices, std::vector<unsigned int>& outRemap)
{
	outLod1Indices.clear();
	outRemap.clear();
	if (!(indices.size() > 300 && vertices.size() > 100))
		return false;

	const size_t vertexCount = vertices.size();

	// Extract positions temporarily for overdraw optimization
	std::vector<float> tempPositions(vertexCount * 3);
	for (size_t i = 0; i < vertexCount; i++)
	{
		tempPositions[i * 3 + 0] = vertices[i].Position.x;
		tempPositions[i * 3 + 1] = vertices[i].Position.y;
		tempPositions[i * 3 + 2] = vertices[i].Position.z;
	}

	// Step 1: Vertex Cache Optimization
	meshopt_optimizeVertexCache(indices.data(), indices.data(), indices.size(), vertexCount);

	// Step 2: Overdraw Optimization
	meshopt_optimizeOverdraw(indices.data(), indices.data(), indices.size(), tempPositions.data(), vertexCount, sizeof(float) * 3, 1.05f);

	// Step 3: interaction-time LOD1 (coarse) tier - generated BEFORE vertex-fetch reordering below, since meshopt_simplify needs
	// an index array still referencing the CURRENT (pre-reorder) vertex layout, and the vertex-fetch remap computed after this
	// must be applied to both LOD0 and LOD1 consistently (see Step 4). The caller decides eligibility (rigid meshes only:
	// skinning/morph data isn't remapped by this pass, and a simplified skinned mesh's weights would no longer correspond to the
	// simplified topology).
	std::vector<unsigned int> lod1Indices;
	if (allowLod && indices.size() >= lodMinTriangleCount() * 3)
	{
		const size_t targetIndexCount = (static_cast<size_t>(indices.size() * kLod1TriangleRatio) / 3) * 3;
		float resultError = 0.0f;
		lod1Indices.resize(indices.size());
		size_t lod1Count = meshopt_simplify(
			lod1Indices.data(),
			indices.data(),
			indices.size(),
			tempPositions.data(),
			vertexCount,
			sizeof(float) * 3,
			targetIndexCount,
			kLod1TargetError,
			meshopt_SimplifyLockBorder,
			&resultError
		);
		lod1Indices.resize(lod1Count);

		// meshopt_simplify can stop early due to topology constraints and return close to the original count for some meshes -
		// only keep LOD1 if it's a meaningful reduction.
		if (lod1Count > 0 && lod1Count < indices.size() * 0.9)
		{
			meshopt_optimizeVertexCache(lod1Indices.data(), lod1Indices.data(), lod1Indices.size(), vertexCount);
			meshopt_optimizeOverdraw(lod1Indices.data(), lod1Indices.data(), lod1Indices.size(),
				tempPositions.data(), vertexCount, sizeof(float) * 3, 1.05f);
		}
		else
		{
			lod1Indices.clear();
		}
	}

	// Step 4: Vertex Fetch Optimization - ONE shared remap computed from LOD0's access pattern (it's the tier drawn almost always),
	// then applied to the vertex buffer AND to every index array that references it (LOD0 always, LOD1 if generated above).
	std::vector<unsigned int> remap(vertexCount);
	const size_t uniqueVertexCount = meshopt_optimizeVertexFetchRemap(remap.data(), indices.data(), indices.size(), vertexCount);

	// meshopt_optimizeVertexFetchRemap only assigns a destination slot to vertices actually referenced by the indices - orphaned
	// vertices are left as the ~0u sentinel, which meshopt_remapVertexBuffer would silently skip, leaving a default-constructed
	// (zero/origin) Vertex in that slot. CAD-tessellated STEP/IGES/BREP meshes genuinely have orphaned vertices
	// (convertFaceGroupToMesh() keeps a face's vertices even when some of its triangles are filtered out as degenerate), so each
	// orphan gets a real tail slot instead of rotting into a phantom (0,0,0) vertex that corrupts the bounding box.
	unsigned int nextOrphanSlot = static_cast<unsigned int>(uniqueVertexCount);
	for (size_t i = 0; i < vertexCount; ++i)
	{
		if (remap[i] == ~0u)
			remap[i] = nextOrphanSlot++;
	}

	// Build every result first and only then commit, so a failed allocation leaves the caller's arrays exactly as they were.
	std::vector<Vertex> remappedVertices(vertexCount);
	meshopt_remapVertexBuffer(remappedVertices.data(), vertices.data(), vertexCount, sizeof(Vertex), remap.data());

	std::vector<unsigned int> remappedLod0(indices.size());
	meshopt_remapIndexBuffer(remappedLod0.data(), indices.data(), indices.size(), remap.data());

	std::vector<unsigned int> remappedLod1;
	if (!lod1Indices.empty())
	{
		remappedLod1.resize(lod1Indices.size());
		meshopt_remapIndexBuffer(remappedLod1.data(), lod1Indices.data(), lod1Indices.size(), remap.data());
	}

	vertices = std::move(remappedVertices);
	indices = std::move(remappedLod0);
	outLod1Indices = std::move(remappedLod1);
	outRemap = std::move(remap);
	return true;
}

void SceneMesh::optimizeMesh()
{
	// ============================================
	// MESH OPTIMIZATION (before splitting arrays)
	// ============================================
	if (_importState.skipOptimization())
		return;

	// Check if this is a valid triangle mesh. A line mesh whose index count happens to be a multiple of 3
	// must not be reordered as triangles: that scrambles its segment pairs.
	if (_indices.empty() || (_indices.size() % 3 != 0) || _primitiveMode != GL_TRIANGLES)
	{
		// Not a triangle mesh - skip meshoptimizer
		return;
	}

	// False positive: this runs from optimizeMesh(), called from SceneMesh's own constructor (not a base class ctor), so
	// SceneMesh's own vtable is already active here - SceneMesh has no further subclass, so its own hasSkinning()/
	// hasMorphTargets() overrides ARE what's being called, not a "wrong" base version.
	const bool eligibleForLod = !hasSkinning() && !hasMorphTargets() // NOLINT(clang-analyzer-optin.cplusplus.VirtualCall)
		&& _primitiveMode == GL_TRIANGLES
		&& _indices.size() >= lodMinTriangleCount() * 3;

	const size_t vertexCount = _vertices.size();
	std::vector<unsigned int> lod1Indices, remap;
	if (!optimizeGeometry(_vertices, _indices, eligibleForLod, lod1Indices, remap))
		return;

	if (!lod1Indices.empty())
		_pendingLod1Indices = std::move(lod1Indices);

	// Same reorder applied to source-mesh provenance (if any was passed into the constructor) - exact same `remap` permutation as
	// _vertices, so getSourceMeshIds()[i] stays aligned with vertices()[i] after this reorder. No orphan-slot special-casing
	// needed: remap[] already has a valid destination for every ORIGINAL vertex index, and _sourceMeshIds is exactly vertexCount
	// long (constructor guarantees this or leaves it empty) - see MeshImportAdaptor::sourceMeshIds().
	if (_importState.hasSourceMeshIds())
	{
		const std::vector<quint64>& srcIds = _importState.sourceMeshIds();
		std::vector<quint64> remappedIds(vertexCount, 0);
		for (size_t i = 0; i < vertexCount; ++i)
			remappedIds[remap[i]] = srcIds[i];
		_importState.setSourceMeshIds(std::move(remappedIds));
	}

	// Morph target position/normal/tangent deltas (MorphTargetData) are separate parallel arrays indexed the same way as
	// _vertices, NOT part of the Vertex struct the remap above just reordered - each delta[i] must land at the SAME destination
	// slot remap[i] its corresponding _vertices[i] did, or morph displacement ends up applied to the wrong vertex entirely
	// (found via a glTF-Sample-Assets regression sweep: MorphPrimitivesTest). eligibleForLod already excludes morph-targeted
	// meshes from the topology-changing simplification; this vertex-FETCH remap only reorders, so it was never gated on them.
	for (MorphTargetData& target : _morphTargets)
	{
		auto remapDeltas = [&remap, vertexCount](std::vector<glm::vec3>& deltas)
		{
			if (deltas.size() != vertexCount)
				return;
			std::vector<glm::vec3> remappedDeltas(vertexCount);
			meshopt_remapVertexBuffer(remappedDeltas.data(), deltas.data(), vertexCount, sizeof(glm::vec3), remap.data());
			deltas = std::move(remappedDeltas);
		};
		remapDeltas(target.positionDeltas);
		remapDeltas(target.normalDeltas);
		remapDeltas(target.tangentDeltas);
	}
}

/*  Functions    */
// Initializes all the buffer objects/arrays
void SceneMesh::setupMesh()
{
	restoreVertexStructs(); // a repeat setup (setMeshData(), texture changes) works from the structs
	MeshBuildProfile::Lap arraysLap(MeshBuildProfile::SetupArrays);
	// ============================================
	// Extract to separate arrays
	// ============================================
	std::vector<float> points;
	std::vector<float> normals;
	std::vector<float> colors;
	std::vector<float> texCoords;
	std::vector<float> tangents;
	std::vector<float> bitangents;
	std::vector<float> jointIndices;
	std::vector<float> jointWeights;

	// Sized up front: growing eight arrays push_back by push_back reallocates them over and over for a large mesh.
	const size_t vertexTotal = _vertices.size();
	points.reserve(vertexTotal * 3);
	normals.reserve(vertexTotal * 3);
	colors.reserve(vertexTotal * 4);

	// Texture coordinates and skinning data that are all zero are not uploaded: a disabled vertex attribute reads as zero
	// in the shader, which is what the zeros would have been, and a mesh that is later given a UV set or skinned goes
	// through setMeshData() and this function again. For a CAD part (no UVs, no skin) that is 64 of the 128 bytes a
	// vertex took in each of the CPU copy and the GPU buffers. MODELVIEWER_FULL_VERTEX_ATTRIBUTES=1 uploads everything.
	static const bool fullAttributes = qEnvironmentVariableIntValue("MODELVIEWER_FULL_VERTEX_ATTRIBUTES") != 0;
	// A mesh that has textures always gets its UV and tangent buffers, zero or not: the NVIDIA driver (RTX 4060 Ti, 617.42) aborted at the
	// next buffer swap or readback after a textured material, with a normal or height map, was applied to a mesh whose UV and tangent
	// buffers had been left out (crashes of 2026-11-08; gone with MODELVIEWER_FULL_VERTEX_ATTRIBUTES=1). Texture-less meshes, the CAD
	// parts this saving is for, are unaffected.
	bool hasUvs = fullAttributes || !_textures.empty(), hasSkin = fullAttributes;
	if (!fullAttributes)
	{
		for (const Vertex& v : _vertices)
		{
			for (int i = 0; i < 4 && !hasUvs; ++i)
				hasUvs = v.TexCoords[i].x != 0.0f || v.TexCoords[i].y != 0.0f;
			hasSkin = hasSkin || v.JointWeights != glm::vec4(0.0f) || v.JointIndices != glm::vec4(0.0f);
			if (hasUvs && hasSkin)
				break;
		}
	}
	// Tangents and bitangents only matter to normal, height and anisotropy sampling, none of which can happen without a UV
	// set, and the shader already treats a (zero) tangent shorter than 0.01 as absent. Another 24 bytes a vertex saved.
	if (hasUvs)
	{
		texCoords.reserve(vertexTotal * 8);
		tangents.reserve(vertexTotal * 3);
		bitangents.reserve(vertexTotal * 3);
	}
	if (hasSkin)
	{
		jointIndices.reserve(vertexTotal * 4);
		jointWeights.reserve(vertexTotal * 4);
	}

	for (const Vertex& v : _vertices)
	{
		points.push_back(v.Position.x);
		points.push_back(v.Position.y);
		points.push_back(v.Position.z);

		normals.push_back(v.Normal.x);
		normals.push_back(v.Normal.y);
		normals.push_back(v.Normal.z);
				
		colors.reserve(_vertices.size() * 4);
		colors.push_back(v.Color.r);
		colors.push_back(v.Color.g);
		colors.push_back(v.Color.b);
		colors.push_back(v.Color.a);
		
		// Extract all 4 texCoord sets
		if (hasUvs)
			for (int i = 0; i < 4; i++)
			{
				texCoords.push_back(v.TexCoords[i].x);
				texCoords.push_back(v.TexCoords[i].y);
			}

		if (hasUvs)
		{
			tangents.push_back(v.Tangent.x);
			tangents.push_back(v.Tangent.y);
			tangents.push_back(v.Tangent.z);

			bitangents.push_back(v.Bitangent.x);
			bitangents.push_back(v.Bitangent.y);
			bitangents.push_back(v.Bitangent.z);
		}

		if (hasSkin)
		{
			jointIndices.push_back(v.JointIndices.x);
			jointIndices.push_back(v.JointIndices.y);
			jointIndices.push_back(v.JointIndices.z);
			jointIndices.push_back(v.JointIndices.w);

			jointWeights.push_back(v.JointWeights.x);
			jointWeights.push_back(v.JointWeights.y);
			jointWeights.push_back(v.JointWeights.z);
			jointWeights.push_back(v.JointWeights.w);
		}
	}

	ImportDiagnostics::checkpoint("mesh.setup-arrays-end", -1, _vertices.size(), _indices.size());
	arraysLap.stop();
	MeshBuildProfile::Lap glLap(MeshBuildProfile::GlUpload);
	initBuffers(&_indices, &points, &normals, &colors, hasUvs ? &texCoords : nullptr, &tangents, &bitangents, hasSkin ? &jointIndices : nullptr,
		hasSkin ? &jointWeights : nullptr);
	ImportDiagnostics::checkpoint("mesh.setup-gl-upload-end");
	glLap.stop();
	MeshBuildProfile::Lap boundsLap(MeshBuildProfile::LodAndBounds);
	uploadLodTier();
	computeBounds();
	ImportDiagnostics::checkpoint("mesh.setup-bounds-end");
	boundsLap.stop();
	MeshBuildProfile::Lap edgesLap(MeshBuildProfile::FeatureEdges);
	if (wireframeFeaturesEnabled())
		buildAndUploadFeatureEdges(15.0f);
	ImportDiagnostics::checkpoint("mesh.setup-edges-end");
	dropVertexStructsIfLarge();
}

void SceneMesh::uploadLodTier()
{
	_hasLod1 = false;
	if (_pendingLod1Indices.empty())
		return;

	if (!_lodIndexBuffer.isCreated())
		_lodIndexBuffer.create();
	_lodIndexBuffer.bind();
	_lodIndexBuffer.setUsagePattern(FastGlBuffer::StaticDraw);
	const std::vector<unsigned int>& lodIndices =
		_pendingLod1Indices.empty() ? _lod1Indices : _pendingLod1Indices;
	_lodIndexBuffer.allocate(lodIndices.data(),
		static_cast<int>(lodIndices.size() * sizeof(unsigned int)));
	_lodIndexBuffer.release();

	_nVertsLod1 = static_cast<unsigned int>(lodIndices.size());
	_hasLod1 = true;
	if (!_pendingLod1Indices.empty())
		_lod1Indices = _pendingLod1Indices;
	_pendingLod1Indices.clear();
}

std::vector<uint32_t> SceneMesh::buildPositionWeldMapFor(const std::vector<Vertex>& vertices)
{
	const uint32_t vertCount = static_cast<uint32_t>(vertices.size());
	std::vector<uint32_t> weld(vertCount);
	if (vertCount == 0)
		return weld;

	// Vertices at UV seams or hard-edge splits share the same 3D position but have
	// different indices. Quantizing by a small epsilon groups them so adjacency is
	// correctly detected across the seam.
	const float eps = 1e-4f;
	struct QPos { int32_t x, y, z;
		bool operator==(const QPos& o) const { return x==o.x && y==o.y && z==o.z; } };
	struct QPosHash {
		size_t operator()(const QPos& p) const {
			size_t h = std::hash<int32_t>()(p.x) * 2654435761u;
			h ^= std::hash<int32_t>()(p.y) * 805459861u;
			h ^= std::hash<int32_t>()(p.z) * 1234567891u;
			return h;
		}
	};
	std::unordered_map<QPos, uint32_t, QPosHash> posMap;
	posMap.reserve(vertCount);
	for (uint32_t i = 0; i < vertCount; ++i)
	{
		const glm::vec3& p = vertices[i].Position;
		QPos q{ static_cast<int32_t>(std::round(p.x / eps)),
		        static_cast<int32_t>(std::round(p.y / eps)),
		        static_cast<int32_t>(std::round(p.z / eps)) };
		auto [it, inserted] = posMap.emplace(q, static_cast<uint32_t>(posMap.size()));
		weld[i] = it->second;
	}
	return weld;
}

std::vector<uint32_t> SceneMesh::buildPositionWeldMap() const
{
	if (_vertexStructsDropped)
		return buildPositionWeldMapFor(rebuildVertexStructs());
	return buildPositionWeldMapFor(_vertices);
}

std::vector<uint32_t> SceneMesh::computeFeatureEdges(const std::vector<Vertex>& vertices, const std::vector<unsigned int>& indices, float thresholdDegrees)
{
	// Only valid for indexed triangle lists.
	if (vertices.empty() || indices.size() % 3 != 0)
		return {};

	const uint32_t vertCount = static_cast<uint32_t>(vertices.size());
	const uint32_t triCount  = static_cast<uint32_t>(indices.size() / 3);

	// --- Step 1: Position weld ---
	// Vertices at UV seams or hard-edge splits share the same 3D position but have
	// different indices. Quantizing by a small epsilon groups them so adjacency is
	// correctly detected across the seam.
	const std::vector<uint32_t> weld = buildPositionWeldMapFor(vertices);

	// --- Step 2: Build edge adjacency storing vertex normals at each endpoint ---
	// Key: packed sorted pair of welded vertex indices.
	// For each adjacent triangle we store the vertex normal at the min-weld endpoint
	// and the max-weld endpoint so we can compare them across the two triangles.
	// When no vertex normals are present we fall back to face normals stored in nAtMin.
	//
	// Classifying by vertex-normal discontinuity (not face dihedral angle) eliminates
	// two common false-positive categories:
	//   • Fan-triangulation of flat/nearly-flat polygons — shared vertices carry
	//     identical normals, so fan-diagonal edges are always suppressed.
	//   • UV-seam splits on smooth surfaces — both sides carry the same shading normal,
	//     so the seam itself is not shown unless it is also a geometric hard edge.
	// Genuine hard edges in OBJ are encoded as split vertices with different normals,
	// and appear in the adjacency map as edges with triCount == 2 whose endpoint normals
	// differ across the two triangles.

	// Check whether the mesh carries meaningful vertex normals.
	bool useVertexNormals = false;
	for (uint32_t i = 0; i < std::min(vertCount, 16u); ++i)
	{
		const glm::vec3& vn = vertices[i].Normal;
		if (glm::dot(vn, vn) > 1e-6f)
		{ useVertexNormals = true; break; }
	}

	struct EdgeData {
		uint32_t  orig0      = 0;     // original index at min-weld endpoint (first triangle)
		uint32_t  orig1      = 0;     // original index at max-weld endpoint (first triangle)
		glm::vec3 vNormMin[2] = {};   // vertex normals at min-weld endpoint per adjacent tri
		glm::vec3 vNormMax[2] = {};   // vertex normals at max-weld endpoint per adjacent tri
		glm::vec3 faceN[2]   = {};    // face normals per adjacent tri
		bool      hasSplit   = false; // true when two tris share this edge via split vertices
		uint8_t   triCount   = 0;
	};
	std::unordered_map<uint64_t, EdgeData> edgeMap;
	edgeMap.reserve(indices.size());

	for (uint32_t t = 0; t < triCount; ++t)
	{
		const uint32_t oi[3] = { indices[t*3], indices[t*3+1], indices[t*3+2] };
		const uint32_t wi[3] = { weld[oi[0]], weld[oi[1]], weld[oi[2]] };

		const glm::vec3& p0 = vertices[oi[0]].Position;
		const glm::vec3& p1 = vertices[oi[1]].Position;
		const glm::vec3& p2 = vertices[oi[2]].Position;
		glm::vec3 fn = glm::cross(p1 - p0, p2 - p0);
		float fnLen = glm::length(fn);
		const glm::vec3 faceNorm = fnLen > 1e-12f ? fn / fnLen : glm::vec3(0.f, 0.f, 1.f);

		for (int e = 0; e < 3; ++e)
		{
			uint32_t oA = oi[e], oB = oi[(e + 1) % 3];
			uint32_t wA = wi[e], wB = wi[(e + 1) % 3];
			if (wA == wB) continue; // degenerate

			if (wA > wB) { std::swap(wA, wB); std::swap(oA, oB); }
			uint64_t key = (uint64_t)wA << 32 | wB;

			auto& ed = edgeMap[key];
			if (ed.triCount == 0) { ed.orig0 = oA; ed.orig1 = oB; }

			if (ed.triCount < 2)
			{
				const uint8_t slot = ed.triCount;
				ed.faceN[slot] = faceNorm;
				if (useVertexNormals)
				{
					ed.vNormMin[slot] = vertices[oA].Normal;
					ed.vNormMax[slot] = vertices[oB].Normal;
				}
			}
			// When the second triangle arrives, detect split-vertex seams.
			// A split vertex means two tris share the welded edge via different original
			// indices — this happens at UV seams, normal seams, or patch boundaries.
			if (ed.triCount == 1)
				ed.hasSplit = (oA != ed.orig0) || (oB != ed.orig1);

			++ed.triCount;
		}
	}

	// --- Step 3: Classify and collect feature edges ---
	//
	//  Split edge (hasSplit) — two triangles reach this welded edge via different original
	//    vertex indices (UV seam, normal seam, patch boundary).  Two independent tests:
	//      A) Vertex-normal divergence > 5°: catches OBJ/glTF hard edges whose smooth-group
	//         boundary gives split vertices with genuinely different averaged normals.
	//         UV seams within the SAME smooth group produce 0° divergence → suppressed.
	//      B) Face dihedral > 3°: catches curved-surface seams on smooth groups where vertex
	//         normals match but the surface has measurable curvature.  3° excludes truly-flat
	//         tessellation (≈0°) while showing any visible surface curve (≥3°).
	//
	//  Shared edge (!hasSplit) — both triangles use the same original vertices.  Feature only
	//    for sharp creases ≥ max(2×threshold, 30°) to suppress fan-triangulation noise on
	//    slightly non-planar polygon meshes while keeping sharp manufactured corners.
	const float pi = 3.14159265358979f;
	const float cosVtxSplitThresh   = std::cos(5.0f * pi / 180.0f);
	const float cosCurvedSeamThresh = std::cos(3.0f * pi / 180.0f);
	const float cosFaceThresh       = std::cos(std::max(thresholdDegrees * 2.0f, 30.0f) * pi / 180.0f);

	// Collected as (orig0, orig1, sortKey) then sorted below - edgeMap is an unordered_map, whose
	// iteration order is not guaranteed reproducible across separate builds of the same map (the
	// standard makes no such promise) even for bit-identical input. Since this function reruns on
	// every setMeshData() call (i.e. every UV generation), an unsorted order let a SeamEdgeMark's
	// stored edgeIndex silently start pointing at a DIFFERENT edge after Generate - confirmed real
	// bug: the seam overlay stopped drawing (or could draw the wrong edge) right after a
	// successful Generate, even though the mesh's actual topology hadn't changed at all.
	struct FeatureEdgeEntry { uint32_t orig0, orig1; uint64_t sortKey; };
	std::vector<FeatureEdgeEntry> featureEdgeEntries;
	featureEdgeEntries.reserve(edgeMap.size());

	for (auto& [key, ed] : edgeMap)
	{
		bool isFeature = false;
		if (ed.triCount == 1)
		{
			isFeature = true; // boundary
		}
		else if (ed.triCount == 2)
		{
			if (ed.hasSplit)
			{
				// Test A: vertex-normal divergence (hard-edge detection).
				if (useVertexNormals)
				{
					const float d0 = glm::dot(ed.vNormMin[0], ed.vNormMin[1]);
					const float d1 = glm::dot(ed.vNormMax[0], ed.vNormMax[1]);
					isFeature = (d0 < cosVtxSplitThresh) || (d1 < cosVtxSplitThresh);
				}
				// Test B: face dihedral — curved-surface seam on same smooth group.
				if (!isFeature)
					isFeature = glm::dot(ed.faceN[0], ed.faceN[1]) < cosCurvedSeamThresh;
			}
			else
			{
				// Shared vertex: sharp geometric crease only.
				isFeature = glm::dot(ed.faceN[0], ed.faceN[1]) < cosFaceThresh;
			}
		}
		else
		{
			isFeature = true; // non-manifold
		}

		if (isFeature)
			featureEdgeEntries.push_back({ ed.orig0, ed.orig1, key });
	}

	// key is already the canonical, position-welded (wA<wB) pair used to build edgeMap - sorting
	// by it (not by orig0/orig1, which are UN-welded and only meaningful within one triangle's own
	// winding) gives a deterministic order driven purely by mesh topology, reproducible across
	// rebuilds regardless of edgeMap's unordered_map iteration order.
	std::sort(featureEdgeEntries.begin(), featureEdgeEntries.end(),
		[](const FeatureEdgeEntry& a, const FeatureEdgeEntry& b) { return a.sortKey < b.sortKey; });

	std::vector<uint32_t> featureEdges;
	featureEdges.reserve(featureEdgeEntries.size() * 2);
	for (const FeatureEdgeEntry& entry : featureEdgeEntries)
	{
		featureEdges.push_back(entry.orig0);
		featureEdges.push_back(entry.orig1);
	}

	return featureEdges;
}

void SceneMesh::buildAndUploadFeatureEdges(float thresholdDegrees)
{
	// Only valid for indexed triangle meshes.
	if (vertexCount() == 0 || _indices.size() % 3 != 0 || _primitiveMode != GL_TRIANGLES)
		return;

	// An importer may already have computed the edges on a worker thread, against these very arrays (first build only).
	if (_featureEdgesPrepared)
	{
		_featureEdgeIndices = std::move(_preparedFeatureEdges);
		_preparedFeatureEdges.clear();
		_featureEdgesPrepared = false;
	}
	else
	{
		_featureEdgeIndices = _vertexStructsDropped ? computeFeatureEdges(rebuildVertexStructs(), _indices, thresholdDegrees)
			: computeFeatureEdges(_vertices, _indices, thresholdDegrees);
	}

	_featureEdgeCount = static_cast<GLsizei>(_featureEdgeIndices.size());
	if (_featureEdgeCount == 0)
		return;

	// The GPU objects are created by the first draw that needs them (ensureFeatureEdgesOnGpu()).
	_featureEdgesGpuPending = true;
}

void SceneMesh::ensureFeatureEdgesOnGpu()
{
	if (!_featureEdgesGpuPending)
		return;
	_featureEdgesGpuPending = false;
	if (_featureEdgeIndices.empty())
		return;

	// --- Upload index buffer ---
	if (!_featureEdgeIndexBuffer.isCreated())
		_featureEdgeIndexBuffer.create();
	_featureEdgeIndexBuffer.bind();
	_featureEdgeIndexBuffer.setUsagePattern(FastGlBuffer::StaticDraw);
	_featureEdgeIndexBuffer.allocate(_featureEdgeIndices.data(),
	                                 static_cast<int>(_featureEdgeIndices.size() * sizeof(uint32_t)));
	_featureEdgeIndexBuffer.release();

	// --- Create feature edge VAO ---
	// Reuses the same vertex VBOs as the main VAO; only the index buffer differs.
	// Attribute locations (0=pos, 1=norm, 2=color, 9=jointIdx, 10=jointWgt) are
	// fixed by layout(location=N) in wireframe.vert, so _prog's locations match.
	bindFeatureEdgeVertexState();
}

void SceneMesh::suggestShrinkWrapTolerance(const QVector<SceneMesh*>& meshes, double& outAlpha, double& outOffset)
{
	outAlpha = 0.0;
	outOffset = 0.0;

	glm::vec3 bboxMin, bboxMax;
	bool haveBounds = false;

	for (SceneMesh* mesh : meshes)
	{
		if (!mesh)
			continue;

		const std::vector<float>& pts = mesh->getTrsfPoints();
		for (std::size_t i = 0; i + 2 < pts.size(); i += 3)
		{
			const glm::vec3 p(pts[i], pts[i + 1], pts[i + 2]);
			if (!haveBounds)
			{
				bboxMin = bboxMax = p;
				haveBounds = true;
			}
			else
			{
				bboxMin = glm::min(bboxMin, p);
				bboxMax = glm::max(bboxMax, p);
			}
		}
	}

	if (!haveBounds)
		return;

	// alpha/offset per CGAL's own documented guidance (alpha as 1/50 to
	// 1/300 of the bbox diagonal, offset a small fraction of alpha) -
	// middle of that range as a starting point; callers (the Shrink Wrap
	// dialog) let the user override either value from here.
	const double diagonal = glm::length(glm::dvec3(bboxMax) - glm::dvec3(bboxMin));
	outAlpha = diagonal / 100.0;
	outOffset = outAlpha / 30.0;
}

SceneMesh* SceneMesh::shrinkWrapMeshes(const QVector<SceneMesh*>& meshes, const QString& newName,
                                        double alpha, double offset)
{
	if (meshes.isEmpty() || !std::isfinite(alpha) || !std::isfinite(offset)
		|| alpha <= 0.0 || offset <= 0.0)
		return nullptr;

	using Kernel  = CGAL::Exact_predicates_inexact_constructions_kernel;
	using Point_3 = Kernel::Point_3;
	using Mesh    = CGAL::Surface_mesh<Point_3>;

	// Build the combined world-space input soup - same baked-geometry
	// accessors and vertexOffset-concatenation pattern as mergeMeshes(),
	// but only positions/connectivity are needed (alpha_wrap_3 only cares
	// about the shape, not colors/UVs/skinning).
	std::vector<Point_3> points;
	std::vector<std::array<std::size_t, 3>> faces;
	SceneMesh* firstMesh = nullptr;

	for (SceneMesh* mesh : meshes)
	{
		if (!mesh)
			continue;
		if (!firstMesh)
			firstMesh = mesh;

		const std::vector<float>& pts = mesh->getTrsfPoints();
		const std::vector<unsigned int> srcIndices = mesh->indices();

		if (!appendValidatedCgalTriangleSoup(pts, srcIndices, points, faces))
			return nullptr;
	}

	if (points.empty() || faces.empty())
		return nullptr;

	Mesh wrapMesh;
	CGAL::alpha_wrap_3(points, faces, alpha, offset, wrapMesh);

	if (wrapMesh.number_of_vertices() == 0 || wrapMesh.number_of_faces() == 0)
		return nullptr;

	// Wrapped output is brand-new geometry with no source UVs/skinning to
	// carry over - only positions and computed normals populate the new
	// Vertex list, everything else stays default-constructed.
	auto vnormals = wrapMesh.add_property_map<Mesh::Vertex_index, Kernel::Vector_3>(
		"v:normal", CGAL::NULL_VECTOR).first;
	CGAL::Polygon_mesh_processing::compute_vertex_normals(wrapMesh, vnormals);

	std::vector<Vertex> wrappedVertices;
	wrappedVertices.reserve(wrapMesh.number_of_vertices());
	std::unordered_map<Mesh::Vertex_index, unsigned int> vertexIndex;
	vertexIndex.reserve(wrapMesh.number_of_vertices());
	for (Mesh::Vertex_index v : wrapMesh.vertices())
	{
		const Point_3& p = wrapMesh.point(v);
		const Kernel::Vector_3& n = vnormals[v];

		Vertex vert{};
		vert.Color = glm::vec4(1.0f);
		vert.Tangent = glm::vec3(0.0f);
		vert.Bitangent = glm::vec3(0.0f);
		for (glm::vec2& uv : vert.TexCoords)
			uv = glm::vec2(0.0f);
		vert.Position = glm::vec3(static_cast<float>(CGAL::to_double(p.x())),
		                           static_cast<float>(CGAL::to_double(p.y())),
		                           static_cast<float>(CGAL::to_double(p.z())));
		vert.Normal = glm::vec3(static_cast<float>(CGAL::to_double(n.x())),
		                         static_cast<float>(CGAL::to_double(n.y())),
		                         static_cast<float>(CGAL::to_double(n.z())));

		vertexIndex.emplace(v, static_cast<unsigned int>(wrappedVertices.size()));
		wrappedVertices.push_back(vert);
	}

	std::vector<unsigned int> wrappedIndices;
	wrappedIndices.reserve(wrapMesh.number_of_faces() * 3);
	for (Mesh::Face_index f : wrapMesh.faces())
	{
		for (Mesh::Vertex_index v : CGAL::vertices_around_face(wrapMesh.halfedge(f), wrapMesh))
			wrappedIndices.push_back(vertexIndex[v]);
	}

	if (!firstMesh)
		return nullptr;
	SceneMesh* result = new SceneMesh(firstMesh->_prog, newName, wrappedVertices, wrappedIndices,
	                                   firstMesh->_textures, firstMesh->_material,
	                                   firstMesh->_importState.skipOptimization(), firstMesh->getPrimitiveMode());

	// Identity transform - the vertex data above is already world-space.
	result->setTranslationFast(QVector3D(0.0f, 0.0f, 0.0f));
	result->setRotationQuaternionFast(QQuaternion(), QVector3D(0.0f, 0.0f, 0.0f));
	result->setScalingFast(QVector3D(1.0f, 1.0f, 1.0f));
	result->setHasNegativeScale(false);
	result->setSceneRenderTransformFast(QMatrix4x4());

	result->fullUpdateRuntimeBounds();

	return result;
}

SceneMesh* SceneMesh::subdivideMesh(SceneMesh* mesh, SubdivisionMethod method,
                                     unsigned int iterations, const QString& newName,
                                     bool preserveSharpFeatures,
                                     bool regularizeBeforeSubdividing)
{
	if (!mesh)
		return nullptr;

	using Kernel  = CGAL::Exact_predicates_inexact_constructions_kernel;
	using Point_3 = Kernel::Point_3;
	using Mesh    = CGAL::Surface_mesh<Point_3>;
	namespace PMP = CGAL::Polygon_mesh_processing;

	// Build the world-space input soup - same baked-geometry accessors as
	// shrinkWrapMeshes()/booleanUnionMeshes(), but for a single mesh (no
	// vertexOffset concatenation needed - subdivision is topology-preserving
	// per-mesh refinement, not a combine).
	const std::vector<float>& pts = mesh->getTrsfPoints();
	const std::vector<unsigned int> srcIndices = mesh->indices();

	std::vector<Point_3> points;
	std::vector<std::array<std::size_t, 3>> faces;

	if (!appendValidatedCgalTriangleSoup(pts, srcIndices, points, faces))
		return nullptr;

	// Same repair MeshRepair::repairSoupToMesh() (see MeshRepair.h) uses to turn an arbitrary
	// imported soup into a valid polygon mesh, without the closed/watertight/self-intersection-
	// free checks booleanUnionMeshes() additionally needs for corefinement - subdivision's
	// refinement hosts handle open borders fine (they have their own boundary stencils), so
	// there's nothing further to establish here.
	Mesh workingMesh;
	if (!MeshRepair::repairSoupToMesh(std::move(points), std::move(faces), workingMesh)
		|| workingMesh.number_of_vertices() == 0 || workingMesh.number_of_faces() == 0)
		return nullptr;

	// Loop/Catmull-Clark subdivision's stencil weights are derived for low,
	// regular vertex valence (6 for an interior triangle-mesh vertex) -
	// this app's flat circular caps are fan-triangulated from one center
	// vertex with valence equal to the cylinder's angular segment count, a
	// known worst case that visibly pinches/crumples after subdivision
	// (confirmed via direct testing on this app's own cylinder-with-hole
	// test asset). Regularize the control mesh's triangle shape/valence
	// distribution first via isotropic remeshing, targeting the mesh's OWN
	// average edge length (so this redistributes triangle quality without
	// materially changing overall resolution) - 3 iterations rather than
	// the 1 default, per CGAL's own manual guidance that one pass is
	// rarely enough to converge.
	//
	// This exact function was tried in a different context earlier this
	// session (Boolean Union seam cleanup) and produced a "chaotic
	// fan-from-center-vertex" result when applied without careful
	// parameterization - real risk of a similar failure here even with
	// more deliberate tuning, so before/after vertex/face-count
	// diagnostics are logged to make that failure mode visible immediately
	// rather than only showing up as a bad screenshot again.
	// kSharpFeatureAngleDegrees/cosSharpFeatureThreshold stay unconditional - reused below by the
	// crease-aware Loop/Catmull-Clark masks and the final crease-aware normal writeback
	// regardless of whether the regularizing remesh pass (targetEdgeLength/edgeLengthSum, both
	// scoped to that pass alone) runs at all.
	constexpr double kSharpFeatureAngleDegrees = 30.0;
	const double cosSharpFeatureThreshold = std::cos(kSharpFeatureAngleDegrees * 3.14159265358979 / 180.0);

	if (regularizeBeforeSubdividing)
	{
	double edgeLengthSum = 0.0;
	for (Mesh::Edge_index e : workingMesh.edges())
		edgeLengthSum += CGAL::to_double(PMP::edge_length(e, workingMesh));
	const double targetEdgeLength = workingMesh.number_of_edges() > 0
		? edgeLengthSum / static_cast<double>(workingMesh.number_of_edges()) : 0.0;

	qDebug() << "[Subdivision] pre-remesh: verts" << workingMesh.number_of_vertices()
	         << "faces" << workingMesh.number_of_faces()
	         << "target edge length" << targetEdgeLength;

	if (targetEdgeLength > 0.0)
	{
		if (preserveSharpFeatures)
		{
			auto edgeIsConstrained = workingMesh.add_property_map<Mesh::Edge_index, bool>(
				"e:subdivision_sharp_feature", false).first;
			double maxConstrainedEdgeLength = 0.0;
			for (Mesh::Edge_index e : workingMesh.edges())
			{
				const Mesh::Halfedge_index h = workingMesh.halfedge(e);
				if (workingMesh.is_border(e))
				{
					// isotropic_remeshing()'s own precondition check
					// (internal::constraints_are_short_enough(), read
					// directly from remesh_impl.h) treats EVERY border edge
					// (only one incident face - a real hole/unstitched seam
					// in the mesh) as implicitly constrained for the
					// too-long check, completely independent of
					// edgeIsConstrained below. A genuinely long border edge
					// (e.g. from an incompletely stitched CAD-tessellation
					// seam, the same class of defect found elsewhere this
					// session) must factor into the target-edge-length
					// floor too, or raising it based on edgeIsConstrained
					// alone silently fails to prevent the crash - confirmed
					// happening on this exact bearing model.
					maxConstrainedEdgeLength = std::max(maxConstrainedEdgeLength,
						CGAL::to_double(PMP::edge_length(e, workingMesh)));
					continue;
				}

				const Kernel::Vector_3 n0 = PMP::compute_face_normal(workingMesh.face(h), workingMesh);
				const Kernel::Vector_3 n1 = PMP::compute_face_normal(workingMesh.face(workingMesh.opposite(h)), workingMesh);
				const double n0LengthSquared = CGAL::to_double(n0.squared_length());
				const double n1LengthSquared = CGAL::to_double(n1.squared_length());
				if (n0LengthSquared > 1.0e-24 && n1LengthSquared > 1.0e-24)
				{
					const double dot = CGAL::to_double(n0.x()) * CGAL::to_double(n1.x())
						+ CGAL::to_double(n0.y()) * CGAL::to_double(n1.y())
						+ CGAL::to_double(n0.z()) * CGAL::to_double(n1.z());
					edgeIsConstrained[e] = dot / std::sqrt(n0LengthSquared * n1LengthSquared)
						< cosSharpFeatureThreshold;
					if (edgeIsConstrained[e])
					{
						maxConstrainedEdgeLength = std::max(maxConstrainedEdgeLength,
							CGAL::to_double(PMP::edge_length(e, workingMesh)));
					}
				}
			}

			// isotropic_remeshing() has a HARD precondition when
			// protect_constraints(true) is used: no constrained edge (per
			// internal::constraints_are_short_enough() in remesh_impl.h -
			// this includes every BORDER edge too, see the loop above) may
			// be longer than 4/3 * target_edge_length, or it's a
			// CGAL_precondition abort. First two fix attempts both tried
			// raising target_edge_length to satisfy this - WRONG approach,
			// confirmed via a real bearing model: target_edge_length is a
			// GLOBAL uniform sizing target for the whole remesh, so forcing
			// it up to accommodate one long edge made isotropic_remeshing
			// collapse the ENTIRE mesh down to that one edge's scale,
			// destroying all fine detail (a distorted, blocky result, not
			// just a locally-coarser one).
			//
			// Correct fix: leave target_edge_length at its natural,
			// mesh-derived value, and only request the STRICT
			// protect_constraints(true) behavior when it's actually safe to
			// do so for that value. When a constrained/border edge would
			// violate the precondition, fall back to protect_constraints(false)
			// while STILL passing edge_is_constrained_map - a constrained
			// edge is never flipped or tangentially smoothed either way
			// (that part of "constrained" isn't gated by protect_constraints
			// at all, per CGAL's own docs), it just becomes allowed to be
			// split/collapsed into properly-sized pieces instead of
			// aborting - the sharp-edge PRESERVATION intent survives even
			// when protect_constraints can't safely be true.
			constexpr double kProtectConstraintsMaxRatio = 4.0 / 3.0;
			constexpr double kProtectConstraintsSafetyMargin = 0.95; // stay under the ratio, not razor-thin against it
			const bool canProtectConstraints = maxConstrainedEdgeLength <=
				targetEdgeLength * kProtectConstraintsMaxRatio * kProtectConstraintsSafetyMargin;
			if (!canProtectConstraints)
			{
				qDebug() << "[Subdivision] longest sharp/border edge" << maxConstrainedEdgeLength
				         << "would violate protect_constraints()'s 4/3 * target_edge_length" << targetEdgeLength
				         << "precondition - falling back to protect_constraints(false) rather than "
				            "inflating target_edge_length (which would coarsen the whole mesh)";
			}

			PMP::isotropic_remeshing(workingMesh.faces(), targetEdgeLength, workingMesh,
				CGAL::parameters::number_of_iterations(3)
					.edge_is_constrained_map(edgeIsConstrained)
					.protect_constraints(canProtectConstraints));
		}
		else
		{
			PMP::isotropic_remeshing(workingMesh.faces(), targetEdgeLength, workingMesh,
				CGAL::parameters::number_of_iterations(3));
		}
	}

	qDebug() << "[Subdivision] post-remesh: verts" << workingMesh.number_of_vertices()
	         << "faces" << workingMesh.number_of_faces();
	}
	else
	{
		qDebug() << "[Subdivision] regularizeBeforeSubdividing=false - subdividing the mesh's own "
		            "topology directly, verts" << workingMesh.number_of_vertices()
		         << "faces" << workingMesh.number_of_faces();
	}

	switch (method)
	{
	case SubdivisionMethod::Loop:
		if (preserveSharpFeatures)
		{
			CGAL::Subdivision_method_3::PTQ(
				workingMesh, CreaseAwareLoopMask<Mesh>(&workingMesh, cosSharpFeatureThreshold),
				CGAL::parameters::number_of_iterations(iterations));
		}
		else
		{
			CGAL::Subdivision_method_3::Loop_subdivision(
				workingMesh, CGAL::parameters::number_of_iterations(iterations));
		}
		break;
	case SubdivisionMethod::CatmullClark:
		if (preserveSharpFeatures)
		{
			CGAL::Subdivision_method_3::PQQ(
				workingMesh, CreaseAwareCatmullClarkMask<Mesh>(&workingMesh, cosSharpFeatureThreshold),
				CGAL::parameters::number_of_iterations(iterations));
		}
		else
		{
			CGAL::Subdivision_method_3::CatmullClark_subdivision(
				workingMesh, CGAL::parameters::number_of_iterations(iterations));
		}
		// Catmull-Clark's PQQ refinement host always produces quads, even
		// from an all-triangle input - triangulate back down to fit this
		// app's triangle-only Vertex/index-buffer convention.
		for (Mesh::Face_index f : workingMesh.faces())
		{
			std::vector<Mesh::Vertex_index> faceVertices;
			for (Mesh::Vertex_index v : CGAL::vertices_around_face(workingMesh.halfedge(f), workingMesh))
				faceVertices.push_back(v);
			if (faceVertices.size() < 3)
				return nullptr;

			const Point_3 origin = workingMesh.point(faceVertices.front());
			Kernel::Vector_3 twiceArea = CGAL::NULL_VECTOR;
			for (std::size_t i = 1; i + 1 < faceVertices.size(); ++i)
			{
				twiceArea = twiceArea + CGAL::cross_product(
					workingMesh.point(faceVertices[i]) - origin,
					workingMesh.point(faceVertices[i + 1]) - origin);
			}
			if (twiceArea.squared_length() == 0)
				return nullptr;
		}
		if (!PMP::triangulate_faces(workingMesh))
			return nullptr;
		break;
	}

	if (workingMesh.number_of_vertices() == 0 || workingMesh.number_of_faces() == 0)
		return nullptr;

	// Same degenerate-face defense booleanUnionMeshes() uses (see its doc
	// comment): a handful of near-zero-area sliver triangles can survive
	// repair_polygon_soup/stitch_borders even on an otherwise clean,
	// already-closed input (confirmed happening on this app's own test
	// cylinder asset during the Boolean Union work), and subdivision has no
	// way to know to discount them - a degenerate seed triangle's near-
	// arbitrary normal poisons compute_vertex_normals()'s average at every
	// vertex it touches, and the same sliver keeps propagating through
	// every refinement iteration. Compute each face's area once, and
	// IGNORE (not remove - no topology changes) any face below a tiny
	// relative-to-average threshold, both when accumulating normals and
	// when writing the final index buffer.
	auto faceArea = workingMesh.add_property_map<Mesh::Face_index, double>("f:area_tmp", 0.0).first;
	double areaSum = 0.0;
	for (Mesh::Face_index f : workingMesh.faces())
	{
		const double area = CGAL::to_double(PMP::face_area(f, workingMesh));
		faceArea[f] = area;
		areaSum += area;
	}
	const double avgFaceArea = workingMesh.number_of_faces() > 0
		? areaSum / static_cast<double>(workingMesh.number_of_faces()) : 0.0;
	constexpr double kDegenerateAreaRatio = 1.0e-6;
	const double degenerateAreaThreshold = avgFaceArea * kDegenerateAreaRatio;

	// Brand-new geometry with no source UVs/skinning to carry over. When
	// feature preservation is selected, a sharp geometric crease must also
	// be a hard shading crease: sharing one averaged normal would still make
	// the correctly-preserved geometry look rounded under lighting.
	std::vector<Vertex> resultVertices;
	resultVertices.reserve(workingMesh.number_of_vertices());
	std::unordered_map<Mesh::Halfedge_index, unsigned int> halfedgeVertexIndex;
	halfedgeVertexIndex.reserve(workingMesh.number_of_halfedges());
	for (Mesh::Vertex_index v : workingMesh.vertices())
	{
		struct FanEntry
		{
			Mesh::Halfedge_index halfedge{};
			glm::vec3 normal{0.0f};
			double area = 0.0;
			bool valid = false;
		};
		std::vector<FanEntry> fan;
		for (Mesh::Halfedge_index h : CGAL::halfedges_around_target(v, workingMesh))
		{
			FanEntry entry;
			entry.halfedge = h;
			if (!workingMesh.is_border(h))
			{
				const Mesh::Face_index f = workingMesh.face(h);
				entry.area = faceArea[f];
				entry.valid = entry.area >= degenerateAreaThreshold;
				if (entry.valid)
				{
					const Kernel::Vector_3 fn = PMP::compute_face_normal(f, workingMesh);
					entry.normal = glm::vec3(static_cast<float>(CGAL::to_double(fn.x())),
					                         static_cast<float>(CGAL::to_double(fn.y())),
					                         static_cast<float>(CGAL::to_double(fn.z())));
				}
			}
			fan.push_back(entry);
		}

		const int fanSize = static_cast<int>(fan.size());
		if (fanSize == 0)
			continue;
		std::vector<bool> sameGroup(fanSize, false);
		for (int i = 0; i < fanSize; ++i)
		{
			const int next = (i + 1) % fanSize;
			sameGroup[i] = fan[i].valid && fan[next].valid
				&& (!preserveSharpFeatures
					|| glm::dot(fan[i].normal, fan[next].normal) >= static_cast<float>(cosSharpFeatureThreshold));
		}
		int breakIndex = -1;
		for (int i = 0; i < fanSize; ++i)
			if (!sameGroup[i]) { breakIndex = i; break; }
		std::vector<int> groupId(fanSize, 0);
		const int start = (breakIndex < 0) ? 0 : (breakIndex + 1) % fanSize;
		int groupCount = 1;
		int current = start;
		for (int step = 1; step < fanSize; ++step)
		{
			const int previous = current;
			current = (current + 1) % fanSize;
			if (!sameGroup[previous])
				++groupCount;
			groupId[current] = groupCount - 1;
		}
		const Point_3& p = workingMesh.point(v);
		const glm::vec3 position(static_cast<float>(CGAL::to_double(p.x())),
		                         static_cast<float>(CGAL::to_double(p.y())),
		                         static_cast<float>(CGAL::to_double(p.z())));
		for (int group = 0; group < groupCount; ++group)
		{
			glm::vec3 sum(0.0f);
			for (int i = 0; i < fanSize; ++i)
				if (groupId[i] == group && fan[i].valid)
					sum += static_cast<float>(fan[i].area) * fan[i].normal;
			if (glm::dot(sum, sum) > 1.0e-12f)
				sum = glm::normalize(sum);
			else
				for (const FanEntry& entry : fan)
					if (entry.valid) { sum = entry.normal; break; }

			Vertex vert{};
			vert.Color = glm::vec4(1.0f);
			vert.Position = position;
			vert.Normal = sum;
			const unsigned int index = static_cast<unsigned int>(resultVertices.size());
			resultVertices.push_back(vert);
			for (int i = 0; i < fanSize; ++i)
				if (groupId[i] == group && fan[i].valid)
					halfedgeVertexIndex.emplace(fan[i].halfedge, index);
		}
	}

	// Skip degenerate (near-zero-area) faces here too, same threshold as
	// above - a sliver contributes no meaningfully visible area, so
	// omitting it from the rendered index buffer entirely is imperceptible.
	std::vector<unsigned int> resultIndices;
	resultIndices.reserve(workingMesh.number_of_faces() * 3);
	for (Mesh::Face_index f : workingMesh.faces())
	{
		if (faceArea[f] < degenerateAreaThreshold)
			continue;
		for (Mesh::Halfedge_index h : CGAL::halfedges_around_face(workingMesh.halfedge(f), workingMesh))
			resultIndices.push_back(halfedgeVertexIndex.at(h));
	}

	SceneMesh* result = new SceneMesh(mesh->_prog, newName, resultVertices, resultIndices,
	                                   mesh->_textures, mesh->_material,
	                                   mesh->_importState.skipOptimization(), mesh->getPrimitiveMode());

	// Identity transform - the vertex data above is already world-space.
	result->setTranslationFast(QVector3D(0.0f, 0.0f, 0.0f));
	result->setRotationQuaternionFast(QQuaternion(), QVector3D(0.0f, 0.0f, 0.0f));
	result->setScalingFast(QVector3D(1.0f, 1.0f, 1.0f));
	result->setHasNegativeScale(false);
	result->setSceneRenderTransformFast(QMatrix4x4());

	result->fullUpdateRuntimeBounds();

	return result;
}

namespace
{
	// Diagnostic for the Repair Mesh dialog - flip to true, rebuild, run Tools > Repair Mesh on a
	// test mesh, and check the log for the per-mesh MeshRepairReport. Same kXXXVerbose convention
	// as UVGenerator.cpp's flags. Verified against RepairMeshTest.obj/TwoTrianglesSharingVertex.obj/
	// ThreeTrianglesSharingVertex.obj - confirmed nonManifoldVerticesFixed and
	// selfIntersectionLikelyFromNonManifoldFix both report correctly, so this defaults false again.
	constexpr bool kRepairVerbose = false;
}

SceneMesh* SceneMesh::repairMesh(SceneMesh* mesh, const QString& newName, MeshRepairReport* outReport,
                                  int maxSelfIntersectionSteps, bool trySmoothingForSelfIntersections)
{
	if (outReport)
		*outReport = MeshRepairReport{};

	if (!mesh)
		return nullptr;

	using Point_3 = MeshRepair::Point_3;
	using Mesh    = MeshRepair::Mesh;

	// Same baked-geometry accessors as subdivideMesh() - single mesh in, no vertexOffset
	// concatenation needed.
	const std::vector<float>& pts = mesh->getTrsfPoints();
	const std::vector<unsigned int> srcIndices = mesh->indices();

	std::vector<Point_3> points;
	std::vector<std::array<std::size_t, 3>> faces;
	if (!appendValidatedCgalTriangleSoup(pts, srcIndices, points, faces))
		return nullptr;

	Mesh repairedMesh;
	MeshRepairReport localReport;
	MeshRepairReport& report = outReport ? *outReport : localReport;
	const bool soupToMeshOk = MeshRepair::repairSoupToMesh(std::move(points), std::move(faces), repairedMesh, &report,
	                                                        maxSelfIntersectionSteps, trySmoothingForSelfIntersections);

	if (kRepairVerbose)
	{
		qDebug() << "[Repair]" << mesh->getName() << "- succeeded=" << report.succeeded
		         << "wasAlreadyValid=" << report.wasAlreadyValid
		         << "soupPointsRemoved=" << report.soupPointsRemoved
		         << "soupFacesRemoved=" << report.soupFacesRemoved
		         << "nonManifoldVerticesFixed=" << report.nonManifoldVerticesFixed
		         << "hadSelfIntersections=" << report.hadSelfIntersections
		         << "selfIntersectionsResolved=" << report.selfIntersectionsResolved
		         << "selfIntersectionLikelyFromNonManifoldFix=" << report.selfIntersectionLikelyFromNonManifoldFix
		         << "resultVertices=" << repairedMesh.number_of_vertices()
		         << "resultFaces=" << repairedMesh.number_of_faces();
	}

	if (!soupToMeshOk || repairedMesh.number_of_vertices() == 0 || repairedMesh.number_of_faces() == 0)
	{
		report.succeeded = false;
		return nullptr;
	}

	if (report.wasAlreadyValid)
		return nullptr; // nothing to fix - caller (RepairMeshDialog) skips creating a result node

	// No source UVs/skinning to carry over - repair operates purely on the position/connectivity
	// soup. Normals use MeshRepair::buildCreaseAwareVertexBuffers() rather than a plain
	// compute_vertex_normals()-style average (what shrinkWrapMeshes() uses, fine there since
	// alpha_wrap_3's output is inherently rounded/approximating): repair is meant to PRESERVE the
	// mesh's actual shape, including any genuinely sharp edges the source mesh already had, so a
	// single smoothed normal per vertex would make correctly-preserved geometry look wrong under
	// lighting - confirmed as the same real issue booleanUnionMeshes() had to fix (see its doc
	// comment in this file for the investigation that arrived at a 15-degree crease threshold).
	std::vector<Vertex> repairedVertices;
	std::vector<unsigned int> repairedIndices;
	MeshRepair::buildCreaseAwareVertexBuffers(repairedMesh, repairedVertices, repairedIndices);

	SceneMesh* result = new SceneMesh(mesh->_prog, newName, repairedVertices, repairedIndices,
	                                   mesh->_textures, mesh->_material,
	                                   mesh->_importState.skipOptimization(), mesh->getPrimitiveMode());

	// Identity transform - the vertex data above is already world-space.
	result->setTranslationFast(QVector3D(0.0f, 0.0f, 0.0f));
	result->setRotationQuaternionFast(QQuaternion(), QVector3D(0.0f, 0.0f, 0.0f));
	result->setScalingFast(QVector3D(1.0f, 1.0f, 1.0f));
	result->setHasNegativeScale(false);
	result->setSceneRenderTransformFast(QMatrix4x4());

	result->fullUpdateRuntimeBounds();

	// Repair split non-manifold vertices - mark it so strict analysis tools know those coincident
	// vertices are intentional (see SceneMesh::topologyRepaired()).
	result->setTopologyRepaired(report.nonManifoldVerticesFixed > 0);

	return result;
}

namespace
{
	// Shared by detectHoles()/fillHoles() - builds the same defect-cleaned CGAL Mesh
	// repairMesh() itself produces (see its own doc comment above), so hole detection never
	// confuses a genuine gap with an unwelded duplicate-vertex seam or winding defect. Returns
	// false (outMesh left empty/cleared) on any failure - callers treat that as "no holes /
	// can't fill", matching repairMesh()'s own null-on-failure contract.
	bool buildRepairedMeshForHoles(SceneMesh* mesh, MeshRepair::Mesh& outMesh, MeshRepairReport* outReport,
	                                int maxSelfIntersectionSteps, bool trySmoothingForSelfIntersections)
	{
		using Point_3 = MeshRepair::Point_3;

		if (!mesh)
			return false;

		const std::vector<float>& pts = mesh->getTrsfPoints();
		const std::vector<unsigned int> srcIndices = mesh->indices();

		std::vector<Point_3> points;
		std::vector<std::array<std::size_t, 3>> faces;
		if (!appendValidatedCgalTriangleSoup(pts, srcIndices, points, faces))
			return false;

		MeshRepairReport localReport;
		MeshRepairReport& report = outReport ? *outReport : localReport;
		const bool ok = MeshRepair::repairSoupToMesh(std::move(points), std::move(faces), outMesh, &report,
		                                              maxSelfIntersectionSteps, trySmoothingForSelfIntersections);
		return ok && outMesh.number_of_vertices() > 0 && outMesh.number_of_faces() > 0;
	}

	// Describes one CGAL::extract_boundary_cycles() loop starting at borderHalfedge -
	// halfedges_around_face() works on a border halfedge exactly like a real face's cycle
	// (confirmed against CGAL's own PMP_Mesh_repair test helper, triangulate_hole_with_cdt_2_
	// test.cpp's detect_borders()).
	DetectedHole describeBoundaryLoop(const MeshRepair::Mesh& mesh,
		MeshRepair::Mesh::Halfedge_index borderHalfedge, const QUuid& meshUuid, int loopId)
	{
		DetectedHole hole;
		hole.meshUuid = meshUuid;
		hole.loopId = loopId;
		for (MeshRepair::Mesh::Halfedge_index h : CGAL::halfedges_around_face(borderHalfedge, mesh))
		{
			const MeshRepair::Point_3& p = mesh.point(mesh.target(h));
			hole.loopPoints.emplace_back(static_cast<float>(CGAL::to_double(p.x())),
			                              static_cast<float>(CGAL::to_double(p.y())),
			                              static_cast<float>(CGAL::to_double(p.z())));
			++hole.edgeCount;
		}
		return hole;
	}
}

std::vector<DetectedHole> SceneMesh::detectHoles(SceneMesh* mesh)
{
	std::vector<DetectedHole> holes;
	if (!mesh)
		return holes;

	MeshRepair::Mesh repairedMesh;
	if (!buildRepairedMeshForHoles(mesh, repairedMesh, nullptr, 7, false)) // CGAL's own defaults - detection doesn't need tuning
		return holes;

	std::vector<MeshRepair::Mesh::Halfedge_index> borderHalfedges;
	CGAL::extract_boundary_cycles(repairedMesh, std::back_inserter(borderHalfedges));

	holes.reserve(borderHalfedges.size());
	const QUuid meshUuid = mesh->uuid();
	for (std::size_t i = 0; i < borderHalfedges.size(); ++i)
		holes.push_back(describeBoundaryLoop(repairedMesh, borderHalfedges[i], meshUuid, static_cast<int>(i)));

	return holes;
}

SceneMesh* SceneMesh::fillHoles(SceneMesh* mesh, const QSet<int>& loopIdsToFill,
                                  const QString& newName, MeshRepairReport* outReport,
                                  int maxSelfIntersectionSteps, bool trySmoothingForSelfIntersections,
                                  double patchDensityFactor)
{
	if (outReport)
		*outReport = MeshRepairReport{};

	if (!mesh || loopIdsToFill.isEmpty())
		return nullptr;

	namespace PMP = CGAL::Polygon_mesh_processing;

	MeshRepair::Mesh repairedMesh;
	MeshRepairReport localReport;
	MeshRepairReport& report = outReport ? *outReport : localReport;
	if (!buildRepairedMeshForHoles(mesh, repairedMesh, &report,
	                                maxSelfIntersectionSteps, trySmoothingForSelfIntersections))
	{
		report.succeeded = false;
		return nullptr;
	}

	// Re-detects on THIS freshly-repaired mesh rather than trusting handles from a prior
	// detectHoles() call (see fillHoles()'s doc comment, SceneMesh.h) - loopIdsToFill are just
	// indices into this fresh list, in the same deterministic order detectHoles() itself
	// produces for the same input soup.
	std::vector<MeshRepair::Mesh::Halfedge_index> borderHalfedges;
	CGAL::extract_boundary_cycles(repairedMesh, std::back_inserter(borderHalfedges));

	bool anyFilled = false;
	for (int loopId : loopIdsToFill)
	{
		if (loopId < 0 || static_cast<std::size_t>(loopId) >= borderHalfedges.size())
			continue;
		// Only ADDS faces/vertices/halfedges - never removes or renumbers existing ones, so the
		// other entries in borderHalfedges collected above stay valid across this loop.
		PMP::triangulate_and_refine_hole(repairedMesh, borderHalfedges[static_cast<std::size_t>(loopId)],
			CGAL::parameters::density_control_factor(patchDensityFactor));
		anyFilled = true;
	}

	if (!anyFilled)
		return nullptr; // stale loopIds - nothing in the current mesh matched, no-op

	// Same crease-aware rebuild + identity-transform closing steps as repairMesh() above - the
	// new patch faces get correct normals blended with the surrounding mesh via the same shared
	// helper, no special-casing needed for "faces that used to be a hole".
	std::vector<Vertex> filledVertices;
	std::vector<unsigned int> filledIndices;
	MeshRepair::buildCreaseAwareVertexBuffers(repairedMesh, filledVertices, filledIndices);

	SceneMesh* result = new SceneMesh(mesh->_prog, newName, filledVertices, filledIndices,
	                                   mesh->_textures, mesh->_material,
	                                   mesh->_importState.skipOptimization(), mesh->getPrimitiveMode());

	result->setTranslationFast(QVector3D(0.0f, 0.0f, 0.0f));
	result->setRotationQuaternionFast(QQuaternion(), QVector3D(0.0f, 0.0f, 0.0f));
	result->setScalingFast(QVector3D(1.0f, 1.0f, 1.0f));
	result->setHasNegativeScale(false);
	result->setSceneRenderTransformFast(QMatrix4x4());

	result->fullUpdateRuntimeBounds();

	return result;
}

void SceneMesh::suggestReconstructionSpacing(const QVector<SceneMesh*>& meshes, double& outSpacing)
{
	outSpacing = 0.0;

	glm::vec3 bboxMin, bboxMax;
	bool haveBounds = false;

	for (SceneMesh* mesh : meshes)
	{
		if (!mesh)
			continue;

		const std::vector<float>& pts = mesh->getTrsfPoints();
		for (std::size_t i = 0; i + 2 < pts.size(); i += 3)
		{
			const glm::vec3 p(pts[i], pts[i + 1], pts[i + 2]);
			if (!haveBounds)
			{
				bboxMin = bboxMax = p;
				haveBounds = true;
			}
			else
			{
				bboxMin = glm::min(bboxMin, p);
				bboxMax = glm::max(bboxMax, p);
			}
		}
	}

	if (!haveBounds)
		return;

	const double diagonal = glm::length(glm::dvec3(bboxMax) - glm::dvec3(bboxMin));
	outSpacing = diagonal / 500.0;
}

SceneMesh* SceneMesh::reconstructSurfaceFromPoints(const QVector<SceneMesh*>& meshes,
                                                    const QString& newName,
                                                    double radiusRatioBound, double beta,
                                                    double simplifySpacing)
{
	if (meshes.isEmpty() || !std::isfinite(radiusRatioBound) || !std::isfinite(beta)
		|| radiusRatioBound <= 0.0 || beta <= 0.0)
		return nullptr;

	using Kernel  = CGAL::Exact_predicates_inexact_constructions_kernel;
	using Point_3 = Kernel::Point_3;
	using Mesh    = CGAL::Surface_mesh<Point_3>;
	namespace PMP = CGAL::Polygon_mesh_processing;

	// Position-keyed lookup so each reconstructed vertex can recover the
	// source point's own color (e.g. real per-point RGB from a photogrammetry/
	// laser-scan PLY) after going through grid_simplify_point_set() below and
	// MeshRepair::repairSoupToMesh()'s pipeline - repair_polygon_soup/orient_polygon_soup/
	// stitch_borders/duplicate_non_manifold_vertices only copy, reorder, drop, or
	// exactly-duplicate existing points (no coordinate arithmetic), so an exact-match hash on the
	// original coordinates reliably survives them. The one exception is the best-effort
	// remove_self_intersections() step, which CAN involve smoothing and so could in principle
	// perturb a vertex enough to miss this lookup - harmless if it happens (the fallback below is
	// a plain default color, not a crash), and only reachable at all when self-intersections were
	// actually detected in the reconstructed mesh, uncommon for a fresh point-cloud result.
	struct Point3Hash
	{
		std::size_t operator()(const Point_3& p) const
		{
			std::size_t h = std::hash<double>()(CGAL::to_double(p.x()));
			h ^= std::hash<double>()(CGAL::to_double(p.y())) + 0x9e3779b9 + (h << 6) + (h >> 2);
			h ^= std::hash<double>()(CGAL::to_double(p.z())) + 0x9e3779b9 + (h << 6) + (h >> 2);
			return h;
		}
	};
	std::unordered_map<Point_3, glm::vec4, Point3Hash> colorByPosition;

	// Only POSITIONS feed the reconstruction algorithm itself - unlike every
	// other CGAL tool in this file, there are no indices/faces on the input
	// side at all (the source meshes are typically point clouds with none),
	// so this is a plain concatenation of world-space points, not a
	// triangle-soup build. Colors are carried alongside for the lookup above,
	// not used by advancing_front_surface_reconstruction itself.
	std::vector<Point_3> points;
	SceneMesh* firstMesh = nullptr;
	for (SceneMesh* mesh : meshes)
	{
		if (!mesh)
			continue;
		if (!firstMesh)
			firstMesh = mesh;

		const std::vector<float>& pts = mesh->getTrsfPoints();
		const std::vector<Vertex>& srcVertices = mesh->vertices();
		if (pts.size() % 3 != 0)
			return nullptr;
		for (std::size_t i = 0; i < pts.size(); i += 3)
		{
			if (!std::isfinite(pts[i]) || !std::isfinite(pts[i + 1]) || !std::isfinite(pts[i + 2]))
				return nullptr;
			points.emplace_back(pts[i], pts[i + 1], pts[i + 2]);

			const std::size_t vIdx = i / 3;
			if (vIdx < srcVertices.size())
				colorByPosition[points.back()] = srcVertices[vIdx].Color;
		}
	}

	if (!firstMesh || points.size() < 4)
		return nullptr;  // advancing_front needs a non-degenerate 3D Delaunay triangulation

	// Optional pre-simplify - CGAL::grid_simplify_point_set() merges points
	// closer together than simplifySpacing, returning an iterator to the new
	// logical end of the (unmodified-size) container; erase the tail it
	// leaves behind. Directly mitigates advancing_front's worst-case cost
	// (a full Delaunay triangulation of every input point) on large/noisy
	// real scans.
	if (simplifySpacing > 0.0)
	{
		points.erase(CGAL::grid_simplify_point_set(points, simplifySpacing), points.end());
		if (points.size() < 4)
			return nullptr;
	}

	// advancing_front_surface_reconstruction is a local greedy heuristic
	// over the point set's own Delaunay triangulation - no normals needed
	// as input (unlike Poisson reconstruction, not used here specifically
	// to avoid needing a separate normal-estimation+orientation pre-pass -
	// see this function's doc comment in SceneMesh.h), but also no
	// manifoldness/watertightness guarantee on the output, unlike
	// alpha_wrap_3's shell construction. Output face index k refers
	// directly to points[k] - no remapping needed, the input range IS the
	// vertex array the output indices are defined against.
	std::vector<std::array<std::size_t, 3>> faces;
	CGAL::advancing_front_surface_reconstruction(points.begin(), points.end(),
		std::back_inserter(faces), radiusRatioBound, beta);
	if (faces.empty())
		return nullptr;

	// Same repair MeshRepair::repairSoupToMesh() uses (see MeshRepair.h) - not
	// booleanUnionMeshes()'s additional closed/watertight/self-intersection checks, this result
	// isn't required to be watertight, same reasoning as subdivision's open-border tolerance -
	// necessary here specifically because, unlike every other CGAL tool in this file,
	// advancing_front's heuristic selection gives no manifoldness guarantee on its own.
	Mesh reconMesh;
	if (!MeshRepair::repairSoupToMesh(std::move(points), std::move(faces), reconMesh)
		|| reconMesh.number_of_vertices() == 0 || reconMesh.number_of_faces() == 0)
		return nullptr;

	// Brand-new geometry, no source UVs/skinning to carry over - same
	// convention as shrinkWrapMeshes()'s result.
	auto vnormals = reconMesh.add_property_map<Mesh::Vertex_index, Kernel::Vector_3>(
		"v:normal", CGAL::NULL_VECTOR).first;
	PMP::compute_vertex_normals(reconMesh, vnormals);

	std::vector<Vertex> reconVertices;
	reconVertices.reserve(reconMesh.number_of_vertices());
	std::unordered_map<Mesh::Vertex_index, unsigned int> vertexIndex;
	vertexIndex.reserve(reconMesh.number_of_vertices());
	for (Mesh::Vertex_index v : reconMesh.vertices())
	{
		const Point_3& p = reconMesh.point(v);
		const Kernel::Vector_3& n = vnormals[v];

		Vertex vert{};
		const auto colorIt = colorByPosition.find(p);
		vert.Color = (colorIt != colorByPosition.end()) ? colorIt->second : glm::vec4(1.0f);
		vert.Tangent = glm::vec3(0.0f);
		vert.Bitangent = glm::vec3(0.0f);
		for (glm::vec2& uv : vert.TexCoords)
			uv = glm::vec2(0.0f);
		vert.Position = glm::vec3(static_cast<float>(CGAL::to_double(p.x())),
		                           static_cast<float>(CGAL::to_double(p.y())),
		                           static_cast<float>(CGAL::to_double(p.z())));
		vert.Normal = glm::vec3(static_cast<float>(CGAL::to_double(n.x())),
		                         static_cast<float>(CGAL::to_double(n.y())),
		                         static_cast<float>(CGAL::to_double(n.z())));

		vertexIndex.emplace(v, static_cast<unsigned int>(reconVertices.size()));
		reconVertices.push_back(vert);
	}

	std::vector<unsigned int> reconIndices;
	reconIndices.reserve(reconMesh.number_of_faces() * 3);
	for (Mesh::Face_index f : reconMesh.faces())
	{
		for (Mesh::Vertex_index v : CGAL::vertices_around_face(reconMesh.halfedge(f), reconMesh))
			reconIndices.push_back(vertexIndex[v]);
	}

	// Input is typically GL_POINTS (a point cloud) but the result is always
	// a real triangulated surface - hardcode GL_TRIANGLES here rather than
	// forwarding firstMesh->getPrimitiveMode() the way shrinkWrapMeshes()/
	// subdivideMesh() do (both of those are triangle-mesh-in, triangle-
	// mesh-out, so forwarding is correct there; it would be a real bug here).
	SceneMesh* result = new SceneMesh(firstMesh->_prog, newName, reconVertices, reconIndices,
	                                   firstMesh->_textures, firstMesh->_material,
	                                   firstMesh->_importState.skipOptimization(), GL_TRIANGLES);

	// Identity transform - the vertex data above is already world-space.
	result->setTranslationFast(QVector3D(0.0f, 0.0f, 0.0f));
	result->setRotationQuaternionFast(QQuaternion(), QVector3D(0.0f, 0.0f, 0.0f));
	result->setScalingFast(QVector3D(1.0f, 1.0f, 1.0f));
	result->setHasNegativeScale(false);
	result->setSceneRenderTransformFast(QMatrix4x4());

	result->fullUpdateRuntimeBounds();

	return result;
}

const std::vector<std::array<int, 3>>& SceneMesh::getTriangleAdjacency() const
{
	if (!_triangleAdjacencyCacheBuilt)
		buildTriangleAdjacency();
	return _triangleAdjacencyCache;
}

const std::vector<DetectedCircularLoop>& SceneMesh::getDetectedCircularLoops() const
{
	if (!_detectedCircularLoopsCacheBuilt)
		buildDetectedCircularLoops();
	return _detectedCircularLoopsCache;
}

bool SceneMesh::resolveEdgeMarkWorldEndpoints(int edgeIndex, QVector3D& outStart, QVector3D& outEnd) const
{
	if (edgeIndex < 0)
		return false;

	const std::vector<int>& occBounds = getOccEdgeBoundaries();
	if (!occBounds.empty())
	{
		// CAD mesh - same dual-branch shape as MeasurementController::
		// resolveMeasurementEdgeGeometry(), just without the length summing (only the two
		// topological endpoints are needed for seam welding/overlay, not the full polyline).
		if (edgeIndex + 1 >= static_cast<int>(occBounds.size()))
			return false;

		const std::vector<float>& segments = getOccEdgeSegments();
		const int startVec3 = occBounds[edgeIndex];
		const int endVec3 = occBounds[edgeIndex + 1];
		if (startVec3 < 0 || endVec3 <= startVec3 || static_cast<size_t>(endVec3) * 3 > segments.size())
			return false;

		const QMatrix4x4 combined = combinedRenderTransform();
		auto worldPointAt = [&](int v) -> QVector3D {
			const size_t p = static_cast<size_t>(v) * 3;
			return combined.map(QVector3D(segments[p], segments[p + 1], segments[p + 2]));
		};

		outStart = worldPointAt(startVec3);
		outEnd = worldPointAt(endVec3 - 1);
		return true;
	}

	// Non-CAD mesh - a single straight feature edge (see getFeatureEdgeIndices()'s doc comment).
	const std::vector<uint32_t>& featureEdges = getFeatureEdgeIndices();
	const size_t base = static_cast<size_t>(edgeIndex) * 2;
	if (base + 1 >= featureEdges.size())
		return false;

	const std::vector<float>& trsfPoints = getTrsfPoints();
	auto vertexPos = [&trsfPoints](uint32_t vIdx) -> QVector3D {
		const size_t p = static_cast<size_t>(vIdx) * 3;
		if (p + 2 >= trsfPoints.size())
			return QVector3D();
		return QVector3D(trsfPoints[p], trsfPoints[p + 1], trsfPoints[p + 2]);
	};

	outStart = vertexPos(featureEdges[base]);
	outEnd = vertexPos(featureEdges[base + 1]);
	return true;
}

bool SceneMesh::resolveEdgeMarkLocalEndpoints(int edgeIndex, glm::vec3& outStart, glm::vec3& outEnd) const
{
	if (edgeIndex < 0)
		return false;

	const std::vector<int>& occBounds = getOccEdgeBoundaries();
	if (!occBounds.empty())
	{
		// CAD mesh - getOccEdgeSegments() is already local-space (resolveEdgeMarkWorldEndpoints()
		// applies combinedRenderTransform() to it explicitly, confirming the raw values are not
		// pre-transformed) - no map()/inverse needed at all here.
		if (edgeIndex + 1 >= static_cast<int>(occBounds.size()))
			return false;

		const std::vector<float>& segments = getOccEdgeSegments();
		const int startVec3 = occBounds[edgeIndex];
		const int endVec3 = occBounds[edgeIndex + 1];
		if (startVec3 < 0 || endVec3 <= startVec3 || static_cast<size_t>(endVec3) * 3 > segments.size())
			return false;

		auto localPointAt = [&](int v) -> glm::vec3 {
			const size_t p = static_cast<size_t>(v) * 3;
			return glm::vec3(segments[p], segments[p + 1], segments[p + 2]);
		};

		outStart = localPointAt(startVec3);
		outEnd = localPointAt(endVec3 - 1);
		return true;
	}

	// Non-CAD mesh - straight from THIS mesh's own local vertex array (same one getMeshData()/
	// UVGenerator operate on) - bit-exact by construction, no transform round trip to lose
	// precision through (see this method's header doc comment for why that matters here).
	const std::vector<uint32_t>& featureEdges = getFeatureEdgeIndices();
	const size_t base = static_cast<size_t>(edgeIndex) * 2;
	if (base + 1 >= featureEdges.size())
		return false;
	if (featureEdges[base] >= vertexCount() || featureEdges[base + 1] >= vertexCount())
		return false;

	outStart = positionAt(featureEdges[base]);
	outEnd = positionAt(featureEdges[base + 1]);
	return true;
}

void SceneMesh::buildDetectedCircularLoops() const
{
	_detectedCircularLoopsCacheBuilt = true;  // set even on early-returns, same convention as buildTriangleAdjacency()
	_detectedCircularLoopsCache.clear();

	if (_featureEdgeIndices.size() < 2)
		return;

	// Vertex -> feature-edge-neighbor adjacency. A vertex with exactly 2
	// neighbors can sit on a simple closed loop; any other degree (a
	// junction, or an open chain's endpoint) breaks the walk.
	std::unordered_map<uint32_t, std::vector<uint32_t>> neighbors;
	neighbors.reserve(_featureEdgeIndices.size());
	for (size_t i = 0; i + 1 < _featureEdgeIndices.size(); i += 2)
	{
		const uint32_t a = _featureEdgeIndices[i];
		const uint32_t b = _featureEdgeIndices[i + 1];
		neighbors[a].push_back(b);
		neighbors[b].push_back(a);
	}

	std::unordered_map<uint32_t, bool> visited;
	visited.reserve(neighbors.size());

	for (const auto& entry : neighbors)
	{
		const uint32_t start = entry.first;
		if (visited[start])
			continue;
		if (neighbors[start].size() != 2)
		{
			visited[start] = true;  // junction/branch point - never part of a simple loop
			continue;
		}

		// Walk one direction from start until either back to start (closed
		// loop) or a non-degree-2 vertex is hit (abandon - not a simple loop).
		std::vector<uint32_t> loop;
		loop.push_back(start);
		uint32_t prev = start;
		uint32_t cur = neighbors[start][0];
		bool closed = false;

		while (true)
		{
			if (cur == start)
			{
				closed = true;
				break;
			}
			const auto curNeighborsIt = neighbors.find(cur);
			if (curNeighborsIt == neighbors.end() || curNeighborsIt->second.size() != 2)
				break;  // junction - abandon

			loop.push_back(cur);
			const uint32_t n0 = curNeighborsIt->second[0];
			const uint32_t n1 = curNeighborsIt->second[1];
			const uint32_t next = (n0 == prev) ? n1 : n0;
			prev = cur;
			cur = next;

			// Safety bound - a real loop can never exceed the total edge
			// count, guards against any adjacency-graph bug turning this
			// into an infinite walk.
			if (loop.size() > _featureEdgeIndices.size() / 2 + 1)
				break;
		}

		for (uint32_t v : loop)
			visited[v] = true;

		// Need enough points for a meaningful, stable circle fit - a
		// triangle/quad-shaped "loop" of only 3-4 feature edges is never a
		// real circular boss/hole rim in practice.
		constexpr size_t kMinLoopSize = 5;
		if (!closed || loop.size() < kMinLoopSize)
			continue;

		QVector<QVector3D> restPosePoints;
		restPosePoints.reserve(static_cast<int>(loop.size()));
		for (uint32_t v : loop)
		{
			if (v >= vertexCount())
				continue;
			const glm::vec3 p = positionAt(v);
			restPosePoints.append(QVector3D(p.x, p.y, p.z));
		}
		if (restPosePoints.size() < static_cast<int>(kMinLoopSize))
			continue;

		// Reuses the Pitch Circle tool's own plane+circle least-squares fit -
		// same math, different caller.
		const MeasurementGeometry::PitchCircleResult fit = MeasurementGeometry::fitPitchCircle(restPosePoints);
		if (!fit.valid || fit.radius <= 1.0e-6f)
			continue;

		// Roundness check - reject a fit whose points don't actually sit
		// close to the fitted circle (a rectangular cutout, a hex-bolt-head
		// outline, ...) rather than reporting a fabricated radius for a
		// non-circular loop. Tolerance is relative to the fitted radius so
		// it scales sensibly across wildly different part sizes.
		constexpr float kMaxRadialResidualRatio = 0.08f;  // 8% of radius - may need tuning against real models
		float maxResidual = 0.0f;
		for (const QVector3D& p : restPosePoints)
		{
			const float d = std::abs((p - fit.center).length() - fit.radius);
			maxResidual = std::max(maxResidual, d);
		}
		if (maxResidual > fit.radius * kMaxRadialResidualRatio)
			continue;

		DetectedCircularLoop detected;
		detected.vertexIndices = std::move(loop);
		_detectedCircularLoopsCache.push_back(std::move(detected));
	}
}

std::vector<std::vector<int>> SceneMesh::findConnectedTriangleGroups() const
{
	const std::vector<std::array<int, 3>>& adjacency = getTriangleAdjacency();
	const int triangleCount = static_cast<int>(adjacency.size());

	std::vector<std::vector<int>> groups;
	std::vector<int> groupId(triangleCount, -1);
	std::vector<int> stack;

	for (int seed = 0; seed < triangleCount; ++seed)
	{
		if (groupId[seed] != -1)
			continue;

		const int id = static_cast<int>(groups.size());
		groups.emplace_back();
		groupId[seed] = id;
		stack.push_back(seed);

		while (!stack.empty())
		{
			const int t = stack.back();
			stack.pop_back();
			groups[id].push_back(t);

			for (int neighbor : adjacency[t])
			{
				if (neighbor >= 0 && groupId[neighbor] == -1)
				{
					groupId[neighbor] = id;
					stack.push_back(neighbor);
				}
			}
		}
	}

	return groups;
}

namespace
{
struct UnionFind
{
	std::vector<int> parent;
	explicit UnionFind(size_t n) : parent(n)
	{
		for (size_t i = 0; i < n; ++i)
			parent[i] = static_cast<int>(i);
	}
	int find(int x)
	{
		while (parent[static_cast<size_t>(x)] != x)
		{
			parent[static_cast<size_t>(x)] = parent[static_cast<size_t>(parent[static_cast<size_t>(x)])];
			x = parent[static_cast<size_t>(x)];
		}
		return x;
	}
	void unite(int a, int b)
	{
		a = find(a);
		b = find(b);
		if (a != b)
			parent[static_cast<size_t>(std::max(a, b))] = std::min(a, b);
	}
};

// Groups items 0..count-1 by the union-find roots, in order of first appearance.
std::vector<std::vector<int>> groupsFromUnionFind(UnionFind& uf, int count)
{
	std::vector<std::vector<int>> groups;
	std::unordered_map<int, size_t> groupOfRoot;
	for (int i = 0; i < count; ++i)
	{
		const int root = uf.find(i);
		auto it = groupOfRoot.find(root);
		if (it == groupOfRoot.end())
		{
			it = groupOfRoot.emplace(root, groups.size()).first;
			groups.emplace_back();
		}
		groups[it->second].push_back(i);
	}
	return groups;
}
}

std::vector<std::vector<int>> SceneMesh::findConnectedPrimitiveGroups() const
{
	const unsigned int mode = getPrimitiveMode();
	if (mode != GL_POINTS && mode != GL_LINES)
		return findConnectedTriangleGroups();

	const std::vector<float> points = getPoints();
	const size_t vertexCount = points.size() / 3;
	const auto vertexOf = [this](size_t slot) -> size_t { return _indices.empty() ? slot : static_cast<size_t>(_indices[slot]); };

	if (mode == GL_LINES)
	{
		const size_t indexCount = _indices.empty() ? vertexCount : _indices.size(); // not "slots": a Qt keyword macro
		const int segmentCount = static_cast<int>(indexCount / 2);
		if (segmentCount <= 0)
			return {};
		UnionFind uf(static_cast<size_t>(segmentCount));
		// A vertex joins the segments that use it; vertices at the same position (exactly) join them too.
		std::unordered_map<size_t, int> firstSegmentOfVertex;
		std::map<std::array<float, 3>, int> firstSegmentAtPosition;
		for (int s = 0; s < segmentCount; ++s)
		{
			for (size_t k = 0; k < 2; ++k)
			{
				const size_t v = vertexOf(static_cast<size_t>(s) * 2 + k);
				if (v >= vertexCount)
					continue;
				const auto byVertex = firstSegmentOfVertex.emplace(v, s);
				if (!byVertex.second)
					uf.unite(byVertex.first->second, s);
				const std::array<float, 3> position = { points[v * 3], points[v * 3 + 1], points[v * 3 + 2] };
				const auto byPosition = firstSegmentAtPosition.emplace(position, s);
				if (!byPosition.second)
					uf.unite(byPosition.first->second, s);
			}
		}
		return groupsFromUnionFind(uf, segmentCount);
	}

	// Points have no connectivity: every point is its own group.
	const int pointCount = static_cast<int>(_indices.empty() ? vertexCount : _indices.size());
	std::vector<std::vector<int>> groups;
	groups.reserve(static_cast<size_t>(std::max(pointCount, 0)));
	for (int i = 0; i < pointCount; ++i)
		groups.push_back({ i });
	return groups;
}

int SceneMesh::getOccTriangleFaceIndex(int triangleIndex) const
{
	if (!_occTriangleFaceLookupBuilt)
	{
		const std::vector<int>& tris = _importState.occFaceTriangleIndices();
		const std::vector<int>& faces = _importState.occFaceIndexPerTriangle();
		_occTriangleFaceLookup.reserve(tris.size());
		for (size_t i = 0; i < tris.size() && i < faces.size(); ++i)
			_occTriangleFaceLookup[tris[i]] = faces[i];
		_occTriangleFaceLookupBuilt = true;
	}
	const auto it = _occTriangleFaceLookup.find(triangleIndex);
	return (it != _occTriangleFaceLookup.end()) ? it->second : -1;
}

void SceneMesh::remapOccFaceTriangleIndicesByPosition(
	const std::vector<Vertex>& srcVertices, const std::vector<unsigned int>& srcIndices,
	const std::vector<int>& srcTriangleIndices, const std::vector<int>& srcFaceIndices,
	SceneMesh* dst, std::vector<int>& outTriangleIndices, std::vector<int>& outFaceIndices)
{
	outTriangleIndices.clear();
	outFaceIndices.clear();
	if (!dst || srcTriangleIndices.empty())
		return;

	// Quantized-position triangle signature - see this function's doc
	// comment (SceneMesh.h) for why exact position matching is safe here
	// (optimizeMesh() only permutes/relabels, never recomputes, vertex
	// positions). Sorted so the signature doesn't depend on the triangle's
	// own winding/vertex order, only which 3 positions it spans - the same
	// "quantize then hash" spirit as buildPositionWeldMap(), just per-
	// triangle (3 positions) instead of per-vertex (1).
	auto quantize = [](float v) -> int64_t { return static_cast<int64_t>(std::lround(v * 100000.0f)); };
	auto triangleKey = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) -> uint64_t {
		std::array<std::array<int64_t, 3>, 3> pts = { {
			{ quantize(a.x), quantize(a.y), quantize(a.z) },
			{ quantize(b.x), quantize(b.y), quantize(b.z) },
			{ quantize(c.x), quantize(c.y), quantize(c.z) }
		} };
		std::sort(pts.begin(), pts.end());
		uint64_t h = 1469598103934665603ull;  // FNV-1a offset basis
		for (const auto& p : pts)
		{
			for (int64_t v : p)
			{
				h ^= static_cast<uint64_t>(v);
				h *= 1099511628211ull;  // FNV-1a prime
			}
		}
		return h;
	};

	std::unordered_map<uint64_t, int> signatureToFace;
	signatureToFace.reserve(srcTriangleIndices.size());
	for (size_t i = 0; i < srcTriangleIndices.size(); ++i)
	{
		const size_t base = static_cast<size_t>(srcTriangleIndices[i]) * 3;
		if (base + 2 >= srcIndices.size())
			continue;
		const glm::vec3& p0 = srcVertices[srcIndices[base]].Position;
		const glm::vec3& p1 = srcVertices[srcIndices[base + 1]].Position;
		const glm::vec3& p2 = srcVertices[srcIndices[base + 2]].Position;
		signatureToFace[triangleKey(p0, p1, p2)] = srcFaceIndices[i];
	}

	std::vector<Vertex> dstVertices;
	std::vector<unsigned int> dstIndices;
	dst->getMeshData(dstVertices, dstIndices);

	const size_t dstTriCount = dstIndices.size() / 3;
	outTriangleIndices.reserve(signatureToFace.size());
	outFaceIndices.reserve(signatureToFace.size());
	for (size_t t = 0; t < dstTriCount; ++t)
	{
		const size_t base = t * 3;
		const glm::vec3& p0 = dstVertices[dstIndices[base]].Position;
		const glm::vec3& p1 = dstVertices[dstIndices[base + 1]].Position;
		const glm::vec3& p2 = dstVertices[dstIndices[base + 2]].Position;
		const auto it = signatureToFace.find(triangleKey(p0, p1, p2));
		if (it != signatureToFace.end())
		{
			outTriangleIndices.push_back(static_cast<int>(t));
			outFaceIndices.push_back(it->second);
		}
	}
}

void SceneMesh::remapOccFaceTriangleIndicesFromArrays(
	const std::vector<glm::vec3>& srcPositions, const std::vector<unsigned int>& srcIndices,
	const std::vector<int>& srcTriangleIndices, const std::vector<int>& srcFaceIndices,
	const std::vector<Vertex>& dstVertices, const std::vector<unsigned int>& dstIndices,
	std::vector<int>& outTriangleIndices, std::vector<int>& outFaceIndices)
{
	outTriangleIndices.clear();
	outFaceIndices.clear();
	if (srcTriangleIndices.empty())
		return;

	// Same quantized, winding-independent triangle signature as remapOccFaceTriangleIndicesByPosition().
	auto quantize = [](float v) -> int64_t { return static_cast<int64_t>(std::lround(v * 100000.0f)); };
	auto triangleKey = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) -> uint64_t {
		std::array<std::array<int64_t, 3>, 3> pts = { {
			{ quantize(a.x), quantize(a.y), quantize(a.z) },
			{ quantize(b.x), quantize(b.y), quantize(b.z) },
			{ quantize(c.x), quantize(c.y), quantize(c.z) }
		} };
		std::sort(pts.begin(), pts.end());
		uint64_t h = 1469598103934665603ull;  // FNV-1a offset basis
		for (const auto& p : pts)
		{
			for (int64_t v : p)
			{
				h ^= static_cast<uint64_t>(v);
				h *= 1099511628211ull;  // FNV-1a prime
			}
		}
		return h;
	};

	std::unordered_map<uint64_t, int> signatureToFace;
	signatureToFace.reserve(srcTriangleIndices.size());
	for (size_t i = 0; i < srcTriangleIndices.size(); ++i)
	{
		const size_t base = static_cast<size_t>(srcTriangleIndices[i]) * 3;
		if (base + 2 >= srcIndices.size())
			continue;
		signatureToFace[triangleKey(srcPositions[srcIndices[base]], srcPositions[srcIndices[base + 1]], srcPositions[srcIndices[base + 2]])] = srcFaceIndices[i];
	}

	const size_t dstTriCount = dstIndices.size() / 3;
	outTriangleIndices.reserve(signatureToFace.size());
	outFaceIndices.reserve(signatureToFace.size());
	for (size_t t = 0; t < dstTriCount; ++t)
	{
		const size_t base = t * 3;
		const auto it = signatureToFace.find(triangleKey(dstVertices[dstIndices[base]].Position, dstVertices[dstIndices[base + 1]].Position, dstVertices[dstIndices[base + 2]].Position));
		if (it != signatureToFace.end())
		{
			outTriangleIndices.push_back(static_cast<int>(t));
			outFaceIndices.push_back(it->second);
		}
	}
}

void SceneMesh::buildTriangleAdjacency() const
{
	_triangleAdjacencyCacheBuilt = true;  // set even below's early-returns, so an invalid mesh isn't retried on every call
	_triangleAdjacencyCache.clear();

	// Only valid for indexed triangle meshes - same guard as
	// buildAndUploadFeatureEdges().
	if (vertexCount() == 0 || _indices.size() % 3 != 0 || _primitiveMode != GL_TRIANGLES)
		return;

	const uint32_t triCount = static_cast<uint32_t>(_indices.size() / 3);
	const std::vector<uint32_t> weld = buildPositionWeldMap();

	_triangleAdjacencyCache.assign(triCount, std::array<int, 3>{ -1, -1, -1 });

	// Key: packed sorted pair of welded vertex indices, same packing as
	// buildAndUploadFeatureEdges(). Value: which triangle(s) and which
	// local edge index (0/1/2, edge e running from local vertex e to
	// (e+1)%3) touch this edge - up to 2 for a manifold mesh; a 3rd+
	// touch (non-manifold) is ignored, same tolerance-of-imperfect-input
	// spirit as the feature-edge classifier.
	struct EdgeSide { int triangle = -1; int localEdge = -1; };
	struct EdgeTouch { EdgeSide sides[2]; uint8_t count = 0; };
	std::unordered_map<uint64_t, EdgeTouch> edgeMap;
	edgeMap.reserve(_indices.size());

	for (uint32_t t = 0; t < triCount; ++t)
	{
		const uint32_t oi[3] = { _indices[t*3], _indices[t*3+1], _indices[t*3+2] };
		const uint32_t wi[3] = { weld[oi[0]], weld[oi[1]], weld[oi[2]] };

		for (int e = 0; e < 3; ++e)
		{
			uint32_t wA = wi[e], wB = wi[(e + 1) % 3];
			if (wA == wB)
				continue;  // degenerate
			if (wA > wB)
				std::swap(wA, wB);
			const uint64_t key = (uint64_t)wA << 32 | wB;

			EdgeTouch& touch = edgeMap[key];
			if (touch.count < 2)
			{
				touch.sides[touch.count] = { static_cast<int>(t), e };
				++touch.count;
			}
		}
	}

	for (const auto& entry : edgeMap)
	{
		const EdgeTouch& touch = entry.second;
		if (touch.count != 2)
			continue;  // a mesh boundary (count == 1) leaves the -1 default
		const EdgeSide& a = touch.sides[0];
		const EdgeSide& b = touch.sides[1];
		_triangleAdjacencyCache[a.triangle][a.localEdge] = b.triangle;
		_triangleAdjacencyCache[b.triangle][b.localEdge] = a.triangle;
	}
}

void SceneMesh::setPrecomputedOccEdges(const std::vector<float>& edgeVerts,
                                        const std::vector<int>& bounds,
                                        const std::vector<OccEdgeCircleInfo>& circles,
                                        double vertexTolerance)
{
	if (!wireframeFeaturesEnabled())
		return;
	if (edgeVerts.empty()) return;

	_importState.setOccEdgeData(edgeVerts, bounds, circles, vertexTolerance);
	_occEdgeCount = static_cast<GLsizei>(edgeVerts.size() / 3);

	if (!_occEdgeVertexBuffer.isCreated())
		_occEdgeVertexBuffer.create();
	_occEdgeVertexBuffer.bind();
	_occEdgeVertexBuffer.setUsagePattern(FastGlBuffer::StaticDraw);
	_occEdgeVertexBuffer.allocate(edgeVerts.data(),
	                              static_cast<int>(edgeVerts.size() * sizeof(float)));
	_occEdgeVertexBuffer.release();

	if (!_occEdgeVAO.isCreated())
		_occEdgeVAO.create();
	_occEdgeVAO.bind();
	_occEdgeVertexBuffer.bind();
	_prog->enableAttributeArray("vertexPosition");
	_prog->setAttributeBuffer("vertexPosition", GL_FLOAT, 0, 3, 3 * sizeof(float));
	_occEdgeVAO.release();
	_occEdgeVertexBuffer.release();
}

// The feature-edge VAO points at the mesh's position/normal/colour buffers; a restore gives those new GL names.
void SceneMesh::afterGpuBuffersRestored()
{
	if (_featureEdgeVAO.isCreated() && _featureEdgeCount > 0)
		bindFeatureEdgeVertexState();
}

void SceneMesh::bindFeatureEdgeVertexState()
{
	ensureResident(); // shares the position, normal and colour buffers
	if (!_featureEdgeVAO.isCreated())
		_featureEdgeVAO.create();
	_featureEdgeVAO.bind();

	_featureEdgeIndexBuffer.bind();

	_positionBuffer.bind();
	_prog->enableAttributeArray("vertexPosition");
	_prog->setAttributeBuffer("vertexPosition", GL_FLOAT, 0, 3);

	_normalBuffer.bind();
	_prog->enableAttributeArray("vertexNormal");
	_prog->setAttributeBuffer("vertexNormal", GL_FLOAT, 0, 3);

	if (_hasVertexColors && _colorBuffer.isCreated())
	{
		_colorBuffer.bind();
		_prog->enableAttributeArray("vertexColor");
		_prog->setAttributeBuffer("vertexColor", GL_FLOAT, 0, 4);
	}

	if (!_jointIndices.empty() && _jointIndexBuffer.isCreated())
	{
		_jointIndexBuffer.bind();
		_prog->enableAttributeArray("jointIndices");
		_prog->setAttributeBuffer("jointIndices", GL_FLOAT, 0, 4);

		_jointWeightBuffer.bind();
		_prog->enableAttributeArray("jointWeights");
		_prog->setAttributeBuffer("jointWeights", GL_FLOAT, 0, 4);
	}

	_featureEdgeVAO.release();
}

QVector3D SceneMesh::occEdgeBaseColor() const
{
	const QVector3D albedo = _material.albedoColor();
	const std::vector<float>& colors = cpuColors();
	if (!_hasVertexColors || colors.size() < 4)
		return albedo;
	// The B-rep edge lines carry no colour of their own, and the wire shader only multiplies vertex colours it finds in the
	// mesh's vertex buffer. A part whose colour lives in per-vertex colours (per-face colours of an Inventor part) would draw
	// grey lines next to coloured faces. Tint the lines with the average vertex colour, found once per colour buffer
	// (at most about 4,000 samples), and multiplied by the albedo exactly as the shaded base colour is.
	if (_occEdgeTintSource != colors.data() || _occEdgeTintSize != colors.size())
	{
		const size_t vertexCount = colors.size() / 4;
		const size_t step = std::max<size_t>(1, vertexCount / 4000);
		double r = 0.0, g = 0.0, b = 0.0;
		size_t samples = 0;
		for (size_t i = 0; i < vertexCount; i += step, ++samples)
		{
			r += colors[i * 4];
			g += colors[i * 4 + 1];
			b += colors[i * 4 + 2];
		}
		_occEdgeVertexTint = samples ? QVector3D(float(r / samples), float(g / samples), float(b / samples)) : QVector3D(1.0f, 1.0f, 1.0f);
		_occEdgeTintSource = colors.data();
		_occEdgeTintSize = colors.size();
	}
	return QVector3D(albedo.x() * _occEdgeVertexTint.x(), albedo.y() * _occEdgeVertexTint.y(), albedo.z() * _occEdgeVertexTint.z());
}

void SceneMesh::renderFeatureEdgesFast(QOpenGLShaderProgram* wireProg)
{
	if (!wireProg) return;

	// Common per-mesh uniforms for both OCC and heuristic paths.
	const QMatrix4x4 modelMatrix = currentGlobalModelMatrix() * combinedRenderTransform();
	wireProg->setUniformValue("modelMatrix", modelMatrix);
	wireProg->setUniformValue("baseColor",   _material.albedoColor());

	// OCC B-Rep edges take priority — exact analytical wireframe from STEP/IGES/BREP.
	if (_occEdgeVAO.isCreated() && _occEdgeCount > 0)
	{
		// The edge lines have no vertex colours; use the mesh's average vertex colour so they match the faces.
		wireProg->setUniformValue("baseColor", occEdgeBaseColor());
		_occEdgeVAO.bind();
		glDrawArrays(GL_LINES, 0, _occEdgeCount);
		_occEdgeVAO.release();
		return;
	}

	if (_featureEdgeCount == 0)
		return;
	ensureFeatureEdgesOnGpu();
	if (!_featureEdgeVAO.isCreated())
		return;
	ScopedWireVertexAlpha vertexAlpha(wireProg,
		_hasVertexColors && _material.blendMode() == Material::BlendMode::Alpha);

	// Feature edges never use albedo textures — the edge line colour is the material
	// base colour, potentially modulated by vertex colour if present.
	if (_hasVertexColors)
		wireProg->setUniformValue("hasVertexColors", true);

	const bool skinned = hasSkinning() && !jointPalette().isEmpty();
	if (skinned)
	{
		const int count = std::min(static_cast<int>(jointPalette().size()), 128);
		wireProg->setUniformValue("hasSkinning", true);
		wireProg->setUniformValue("jointCount",  count);
		const int baseLoc = wireProg->uniformLocation("jointMatrices[0]");
		if (baseLoc >= 0)
			for (int i = 0; i < count; ++i)
				glUniformMatrix4fv(baseLoc + i, 1, GL_FALSE, jointPalette()[i].constData());
	}

	ensureResident(); // the feature-edge VAO reads the mesh's position and normal buffers
	_featureEdgeVAO.bind();
	glDrawElements(GL_LINES, _featureEdgeCount, GL_UNSIGNED_INT, nullptr);
	_featureEdgeVAO.release();

	if (_hasVertexColors)
		wireProg->setUniformValue("hasVertexColors", false);
	if (skinned)
	{
		wireProg->setUniformValue("hasSkinning", false);
		wireProg->setUniformValue("jointCount",  0);
	}
}

void SceneMesh::cacheTextureBindings()
{
	if (!_textureBindingsDirty) return;

	_textureBindings.clear();
	_textureBindings.reserve(_textures.size() * 2); // Account for duplicates

	// Counters for numbering
	int diffuseNr = 1, specularNr = 1, emissiveNr = 1, normalNr = 1;
	int heightNr = 1, opacityNr = 1, albedoNr = 1, metallicNr = 1;
	int roughnessNr = 1, normalPBRNr = 1, aoNr = 1;
	int transmissionNr = 1, iorNr = 1;
	int sheenColorNr = 1, sheenRoughnessNr = 1;
	int clearcoatNr = 1, clearcoatRoughnessNr = 1, clearcoatNormalNr = 1;
	// New glTF extension counters
	int specularFactorNr = 1, specularColorNr = 1;
	int anisotropyNr = 1;
	int iridescenceNr = 1, iridescenceThicknessNr = 1;
	int thicknessNr = 1;
	int diffuseSpecGlossNr = 1, specularGlossinessNr = 1;

	for (size_t i = 0; i < _textures.size(); ++i)
	{
		const auto& texture = _textures[i];

		// Helper lambda to add binding
		auto addBinding = [&](const std::string& uniformName, GLuint unit) {
			PrecomputedTexture binding;
			binding.textureId = texture.id;
			binding.textureUnit = unit;
			binding.uniformLocation = uniformLocationCached(uniformName.c_str());
			binding.isValid = (binding.uniformLocation != -1);
			if (binding.isValid)
			{
				_textureBindings.push_back(binding);
			}
			};

		// Handle different texture types
		if (texture.type == "texture_diffuse")
		{
			addBinding("texture_diffuse" /*+ std::to_string(diffuseNr)*/, GL_TEXTURE10);
			addBinding("albedoMap" /*+ std::to_string(diffuseNr)*/, GL_TEXTURE10); // PBR duplicate
			diffuseNr++;
			_materialState.setHasTextureAlpha(texture.hasAlpha);
		}
		else if (texture.type == "albedoMap")
		{
			addBinding("texture_diffuse" /*+ std::to_string(diffuseNr)*/, GL_TEXTURE10);
			addBinding("albedoMap" /*+ std::to_string(albedoNr)*/, GL_TEXTURE10);
			albedoNr++;
			_materialState.setHasTextureAlpha(texture.hasAlpha);
		}
		else if (texture.type == "texture_specular")
		{
			addBinding("texture_specular" /*+ std::to_string(specularNr)*/, GL_TEXTURE11);
			addBinding("metallicMap" /*+ std::to_string(specularNr)*/, GL_TEXTURE11);
			specularNr++;
		}
		else if (texture.type == "metallicMap")
		{
			addBinding("texture_specular" /*+ std::to_string(specularNr)*/, GL_TEXTURE11);
			addBinding("metallicMap" /*+ std::to_string(metallicNr)*/, GL_TEXTURE11);
			metallicNr++;
		}
		else if (texture.type == "texture_emissive")
		{
			addBinding("texture_emissive" /*+ std::to_string(emissiveNr)*/, GL_TEXTURE12);
			addBinding("emissiveMap" /*+ std::to_string(emissiveNr)*/, GL_TEXTURE12);
			emissiveNr++;
		}
		else if (texture.type == "emissiveMap")
		{
			addBinding("texture_emissive" /*+ std::to_string(emissiveNr)*/, GL_TEXTURE12);
			addBinding("emissiveMap" /*+ std::to_string(emissiveNr)*/, GL_TEXTURE12);
			emissiveNr++;
		}
		else if (texture.type == "texture_normal")
		{
			addBinding("texture_normal" /*+ std::to_string(normalNr)*/, GL_TEXTURE13);
			addBinding("normalMap" /*+ std::to_string(normalNr)*/, GL_TEXTURE13);
			normalNr++;
		}
		else if (texture.type == "normalMap")
		{
			addBinding("normalMap" /*+ std::to_string(normalNr)*/, GL_TEXTURE13);
			normalNr++;
		}
		else if (texture.type == "texture_height")
		{
			addBinding("texture_height" /*+ std::to_string(heightNr)*/, GL_TEXTURE14);
			addBinding("heightMap" /*+ std::to_string(heightNr)*/, GL_TEXTURE14);
			heightNr++;
		}
		else if (texture.type == "heightMap")
		{
			addBinding("texture_height" /*+ std::to_string(heightNr)*/, GL_TEXTURE14);
			addBinding("heightMap" /*+ std::to_string(heightNr)*/, GL_TEXTURE14);
			heightNr++;
		}
		else if (texture.type == "texture_opacity")
		{
			addBinding("texture_opacity" /*+ std::to_string(opacityNr)*/, GL_TEXTURE15);
			addBinding("opacityMap" /*+ std::to_string(opacityNr)*/, GL_TEXTURE15);
			opacityNr++;
		}
		else if (texture.type == "opacityMap")
		{
			addBinding("texture_opacity" /*+ std::to_string(opacityNr)*/, GL_TEXTURE15);
			addBinding("opacityMap" /*+ std::to_string(opacityNr)*/, GL_TEXTURE15);
			opacityNr++;
		}
		else if (texture.type == "roughnessMap")
		{
			addBinding("roughnessMap" /*+ std::to_string(roughnessNr)*/, GL_TEXTURE16);
			roughnessNr++;
		}
		else if (texture.type == "aoMap" || texture.type == "occlusionMap")
		{
			addBinding("aoMap" /*+ std::to_string(aoNr)*/, GL_TEXTURE17);
			aoNr++;
		}
		else if (texture.type == "transmissionMap")
		{
			addBinding("transmissionMap" /*+ std::to_string(transmissionNr)*/, GL_TEXTURE28);
			transmissionNr++;
		}
		else if (texture.type == "iorMap")
		{
			addBinding("iorMap" /*+ std::to_string(iorNr)*/, GL_TEXTURE29);
			iorNr++;
		}
		else if (texture.type == "sheenColorMap")
		{
			addBinding("sheenColorMap" /*+ std::to_string(sheenColorNr)*/, GL_TEXTURE26);
			sheenColorNr++;
		}
		else if (texture.type == "sheenRoughnessMap")
		{
			addBinding("sheenRoughnessMap" /*+ std::to_string(sheenRoughnessNr)*/, GL_TEXTURE27);
			sheenRoughnessNr++;
		}
		else if (texture.type == "clearcoatColorMap")
		{
			addBinding("clearcoatColorMap" /*+ std::to_string(clearcoatNr)*/, GL_TEXTURE18);
			clearcoatNr++;
		}
		else if (texture.type == "clearcoatRoughnessMap")
		{
			addBinding("clearcoatRoughnessMap" /*+ std::to_string(clearcoatRoughnessNr)*/, GL_TEXTURE19);
			clearcoatRoughnessNr++;
		}
		else if (texture.type == "clearcoatNormalMap")
		{
			addBinding("clearcoatNormalMap" /*+ std::to_string(clearcoatNormalNr)*/, GL_TEXTURE20);
			clearcoatNormalNr++;
		}
		// === NEW GLTF EXTENSION TEXTURES ===
		else if (texture.type == "specularFactorMap")
		{
			addBinding("specularFactorMap" /*+ std::to_string(specularFactorNr)*/, GL_TEXTURE21);
			specularFactorNr++;
		}
		else if (texture.type == "specularColorMap")
		{
			addBinding("specularColorMap" /*+ std::to_string(specularColorNr)*/, GL_TEXTURE22);
			specularColorNr++;
		}		
		else if (texture.type == "diffuseMap") // === KHR_materials_pbrSpecularGlossiness ===
		{
			addBinding("diffuseMap" /*+ std::to_string(diffuseSpecGlossNr)*/, GL_TEXTURE10);
			diffuseSpecGlossNr++;
			_materialState.setHasTextureAlpha(texture.hasAlpha);
		}
		else if (texture.type == "specularGlossinessMap")
		{
			// GL_TEXTURE21 is reused (mutually exclusive with specularFactorMap)
			// The shader checks hasSpecularGlossinessMap to determine which to use
			addBinding("specularGlossinessMap" /*+ std::to_string(specularGlossinessNr)*/, GL_TEXTURE21);
			specularGlossinessNr++;
		}
		else if (texture.type == "anisotropyMap")
		{
			addBinding("anisotropyMap" /*+ std::to_string(anisotropyNr)*/, GL_TEXTURE23);
			anisotropyNr++;
		}
		else if (texture.type == "iridescenceMap")
		{
			addBinding("iridescenceMap" /*+ std::to_string(iridescenceNr)*/, GL_TEXTURE24);
			iridescenceNr++;
		}
		else if (texture.type == "iridescenceThicknessMap")
		{
			addBinding("iridescenceThicknessMap" /*+ std::to_string(iridescenceThicknessNr)*/, GL_TEXTURE25);
			iridescenceThicknessNr++;
		}
		else if (texture.type == "thicknessMap")
		{
			addBinding("thicknessMap" /*+ std::to_string(thicknessNr)*/, GL_TEXTURE30);
			thicknessNr++;
		}
		else if (texture.type == "diffuseTransmissionMap")
		{
			addBinding("diffuseTransmissionMap", GL_TEXTURE0 + 34);
		}
		else if (texture.type == "diffuseTransmissionColorMap")
		{
			addBinding("diffuseTransmissionColorMap", GL_TEXTURE0 + 35);
		}
	}

	_textureBindingsDirty = false;
}


void SceneMesh::bindTexturesOptimized()
{
	for (const auto& binding : _textureBindings)
	{
		if (binding.isValid)
		{
			bindTextureUnitCached(binding.textureUnit, binding.textureId);
			glUniform1i(binding.uniformLocation, binding.textureUnit - GL_TEXTURE0);
		}
	}
}

void SceneMesh::setRenderStateOptimized()
{
	const bool shouldBlend =
		_material.opacity() < 1.0f ||
		_material.hasOpacityMap() ||
		_material.hasTransmissionMap() ||
		_material.transmission() > 0.0f ||
		_material.blendMode() == Material::BlendMode::Alpha ||
		_material.alphaThreshold() > 0.0f ||
		_materialState.hasTextureAlpha();

	if (shouldBlend != _currentBlendEnabled)
	{
		if (shouldBlend)
		{
			glEnable(GL_BLEND);
			// main_scene.frag premultiplies complete coverage, including
			// vertex alpha. Keep the viewport's premultiplied blend contract
			// when a mesh changes blend state after an opaque draw.
			glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA,
				GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
			glEnable(GL_LINE_SMOOTH);
			// GL_POLYGON_SMOOTH deliberately not enabled: it antialiases every triangle's edges by coverage, so with blending
			// on, the shared edges between neighbouring triangles let the background show through as faint seams (visible
			// as a wireframe overlay whenever MSAA is off; the driver ignores it with MSAA on).
		}
		else
		{
			glDisable(GL_BLEND);
			glDisable(GL_LINE_SMOOTH);
			glDisable(GL_POLYGON_SMOOTH);
		}
		_currentBlendEnabled = shouldBlend;
	}

	// Front face correction
	GLenum frontFace = GL_CCW;
	const QVector3D scale = getScaling();
	const int neg = (scale.x() < 0) + (scale.y() < 0) + (scale.z() < 0);
	if (neg == 1 || neg == 3) frontFace = GL_CW;
	if (frontFace != _currentFrontFace)
	{
		glFrontFace(frontFace);
		_currentFrontFace = frontFace;
	}
}


void SceneMesh::setupUniformsOptimized()
{
	if (!_uniformsDirty) return;

	// Only call the expensive setupUniforms when actually needed
	setupUniforms();
	_uniformsDirty = false;
}


void SceneMesh::syncTexturesFromMaterialIfNeeded()
{
	// If mesh already has explicit paths for textures, do nothing
	bool hasAnyPath = false;
	for (const Material::Texture& t : _textures)
	{
		if (!QString::fromUtf8(t.path).isEmpty()) { hasAnyPath = true; break; }
	}
	if (hasAnyPath) return;

	// Use material->toVariantMap() so we don't need private-member access.
	QVariantMap vm = _material.toVariantMap();

	// Helper lambda to add a texture entry if path exists and file seems plausible.
	auto pushIfPresent = [&](const QString& matKey, const std::string& outType) {
		QVariant v = vm.value(matKey);
		if (!v.isValid()) return;
		QString path = v.toString().trimmed();
		if (path.isEmpty()) return;

		// make path absolute attempt is caller's responsibility; we just store what material had.
		Material::Texture t;
		t.id = 0;
		t.type = outType;
		t.path = path.toStdString();

		// CRITICAL: Copy sampler values from material's texture array
		// Find the matching texture type in material and copy its sampler settings
		auto matTexType = Material::stringToTextureType(QString::fromStdString(outType));
		if (matTexType != Material::TextureType::Count)
		{
			const auto& matTex = _material.texture(matTexType);
			t.wrapS = matTex.wrapS;
			t.wrapT = matTex.wrapT;
			t.magFilter = matTex.magFilter;
			t.minFilter = matTex.minFilter;
			t.texCoordIndex = matTex.texCoordIndex;
			t.scale = matTex.scale;
			t.offset = matTex.offset;
			t.rotation = matTex.rotation;
		}

		// Optionally detect alpha channel (light-weight check)
		bool hasAlpha = false;
		QImage image;
		GLuint id = createGLTextureFromFile(path, hasAlpha, image);
		t.id = id;
		t.hasAlpha = hasAlpha;
		t.imageData = image; // so CPU-side consumers (e.g. the path tracer) can read
		                     // pixel data for user-applied textures too, not just imported ones

		_textures.push_back(t);
		};

	// Map Material variant keys -> mesh texture type strings used throughout SceneMesh
	// (these type strings match the checks in setupMesh()/cacheTextureBindings)
	pushIfPresent("albedoMapPath", "albedoMap");        // PBR albedo
	pushIfPresent("normalMapPath", "normalMap");        // normal
	pushIfPresent("metallicMapPath", "metallicMap");      // metallic
	pushIfPresent("roughnessMapPath", "roughnessMap");     // roughness
	pushIfPresent("aoMapPath", "aoMap");            // ao / lightmap
	pushIfPresent("occlusionMapPath", "aoMap");            // ao / lightmap
	pushIfPresent("emissiveMapPath", "emissiveMap");      // emissive
	pushIfPresent("opacityMapPath", "opacityMap");       // opacity/alpha
	pushIfPresent("heightMapPath", "heightMap");        // height
	pushIfPresent("transmissionMapPath", "transmissionMap");  // transmission
	pushIfPresent("iorMapPath", "iorMap");
	pushIfPresent("sheenColorMapPath", "sheenColorMap");
	pushIfPresent("sheenRoughnessMapPath", "sheenRoughnessMap");
	pushIfPresent("clearcoatColorMapPath", "clearcoatColorMap");
	pushIfPresent("clearcoatRoughnessMapPath", "clearcoatRoughnessMap");
	pushIfPresent("clearcoatNormalMapPath", "clearcoatNormalMap");
	// New glTF extension textures
	pushIfPresent("specularFactorMapPath", "specularFactorMap");
	pushIfPresent("specularColorMapPath", "specularColorMap");
	pushIfPresent("anisotropyMapPath", "anisotropyMap");
	pushIfPresent("iridescenceMapPath", "iridescenceMap");
	pushIfPresent("iridescenceThicknessMapPath", "iridescenceThicknessMap");
	pushIfPresent("thicknessMapPath", "thicknessMap");
	pushIfPresent("diffuseTransmissionMapPath", "diffuseTransmissionMap");
	pushIfPresent("diffuseTransmissionColorMapPath", "diffuseTransmissionColorMap");


	// Also add common legacy ADS keys (in case materials were saved using legacy names)
	pushIfPresent("albedoMap", "albedoMap");
	pushIfPresent("diffuse", "texture_diffuse");
	pushIfPresent("specular", "texture_specular");
	pushIfPresent("emissive", "texture_emissive");
	pushIfPresent("normal", "texture_normal");
	pushIfPresent("opacity", "texture_opacity");

	// If we added anything, rebuild mesh flags and buffers
	if (!_textures.empty())
	{
		// Recompute _hasXXX flags and buffers
		setupMesh();

		// Ensure the next render refresh uses new textures/uniforms
		markTexturesDirty();
		markUniformsDirty();
	}
}


GLuint SceneMesh::createGLTextureFromFile(const QString& fullPath, bool& outHasAlpha, QImage& outImage)
{
	outHasAlpha = false;
	outImage = QImage();
	if (fullPath.isEmpty()) return 0;
	if (!QFileInfo::exists(fullPath))
	{
			qWarning() << "createGLTextureFromFile: file not found:" << fullPath;
			return 0;
		}

	QImage img;
	if (!img.load(fullPath))
	{
		qWarning() << "createGLTextureFromFile: QImage failed to load:" << fullPath;
		return 0;
	}

	// Detect alpha before any conversion
	outHasAlpha = img.hasAlphaChannel();

	// Original, unflipped image (matching MaterialProcessor.cpp's convention -
	// see convertToGLFormat() in Utils.h) for CPU-side consumers.
	outImage = img.convertToFormat(QImage::Format_RGBA8888);

	// Convert to a known format and flip vertically to match GL origin (bottom-left)
	QImage glimg = img.convertToFormat(QImage::Format_ARGB32);
	glimg = glimg.flipped(Qt::Vertical);

	// Ensure GL context is present (caller must be on GL thread)
	if (!QOpenGLContext::currentContext())
	{
		qWarning() << "createGLTextureFromFile: no GL context; cannot create texture now for" << fullPath;
		return 0;
	}

	GLuint tex = 0;
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);

	// Defensive: ensure unpack alignment won't cause row padding problems
	GLint prevAlign = 0;
	glGetIntegerv(GL_UNPACK_ALIGNMENT, &prevAlign);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

	// Upload: QImage::Format_ARGB32 corresponds to BGRA ordering on many platforms.
	glTexImage2D(GL_TEXTURE_2D,
		0,
		GL_RGBA,
		glimg.width(),
		glimg.height(),
		0,
		GL_BGRA,
		GL_UNSIGNED_BYTE,
		glimg.bits());

	// Restore previous alignment
	glPixelStorei(GL_UNPACK_ALIGNMENT, prevAlign);

	glGenerateMipmap(GL_TEXTURE_2D);

	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

	// Optional: set wrap modes if needed (repeat/clamp)
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

	glBindTexture(GL_TEXTURE_2D, 0);
	return tex;
}


vector<Vertex> SceneMesh::vertices() const
{
    if (_vertexStructsDropped)
        return rebuildVertexStructs();
    return _vertices;
}

vector<Vertex> SceneMesh::baseVertices() const
{
    std::vector<Vertex> scratch;
    const std::vector<Vertex>& rest = restPoseVertices(scratch);
    if (&rest == &scratch)
        return scratch;
    return rest;
}

const std::vector<Vertex>& SceneMesh::restPoseVertices(std::vector<Vertex>& scratch) const
{
	if (!_baseVertices.empty())
		return _baseVertices;
	if (!_vertexStructsDropped)
		return _vertices;
	scratch = rebuildVertexStructs();
	return scratch;
}

// Rebuilds the interleaved structs from the separate CPU arrays setupMesh() filled them into. Lossless: texture coordinates
// and skinning data that were all zero were never stored, and read back as zero here.
std::vector<Vertex> SceneMesh::rebuildVertexStructs() const
{
	const std::vector<float>& points = cpuPoints();
	const std::vector<float>& normals = cpuNormals();
	const std::vector<float>& colors = cpuColors();
	const std::vector<float>& texCoords = cpuTexCoords();
	const std::vector<float>& tangents = cpuTangents();
	const std::vector<float>& bitangents = cpuBitangents();
	const std::vector<float>& jointIndices = cpuJointIndices();
	const std::vector<float>& jointWeights = cpuJointWeights();
	const size_t count = points.size() / 3;
	const bool hasUvs = texCoords.size() == count * 8;
	const bool hasJoints = jointIndices.size() == count * 4 && jointWeights.size() == count * 4;

	std::vector<Vertex> out(count);
	for (size_t i = 0; i < count; ++i)
	{
		Vertex& v = out[i];
		v.Position = glm::vec3(points[i * 3], points[i * 3 + 1], points[i * 3 + 2]);
		if (normals.size() == count * 3)
			v.Normal = glm::vec3(normals[i * 3], normals[i * 3 + 1], normals[i * 3 + 2]);
		if (colors.size() == count * 4)
			v.Color = glm::vec4(colors[i * 4], colors[i * 4 + 1], colors[i * 4 + 2], colors[i * 4 + 3]);
		if (tangents.size() == count * 3)
			v.Tangent = glm::vec3(tangents[i * 3], tangents[i * 3 + 1], tangents[i * 3 + 2]);
		if (bitangents.size() == count * 3)
			v.Bitangent = glm::vec3(bitangents[i * 3], bitangents[i * 3 + 1], bitangents[i * 3 + 2]);
		for (int k = 0; k < 4; ++k)
			v.TexCoords[k] = hasUvs ? glm::vec2(texCoords[i * 8 + k * 2], texCoords[i * 8 + k * 2 + 1]) : glm::vec2(0.0f);
		if (hasJoints)
		{
			v.JointIndices = glm::vec4(jointIndices[i * 4], jointIndices[i * 4 + 1], jointIndices[i * 4 + 2], jointIndices[i * 4 + 3]);
			v.JointWeights = glm::vec4(jointWeights[i * 4], jointWeights[i * 4 + 1], jointWeights[i * 4 + 2], jointWeights[i * 4 + 3]);
		}
	}
	return out;
}

void SceneMesh::restoreVertexStructs()
{
	if (!_vertexStructsDropped)
		return;
	_vertices = rebuildVertexStructs();
	_vertexStructsDropped = false;
	trackVertexStructBytes();
}

namespace
{
std::atomic<qint64> s_liveVertexStructBytes{0};

qint64 compactVertexStorageBudgetBytes()
{
	static const qint64 bytes = static_cast<qint64>(qBound(0, QSettings().value(QStringLiteral("compactVertexStorageMB"), 1024).toInt(), 1048576)) * 1024 * 1024;
	return bytes;
}
}

void SceneMesh::trackVertexStructBytes()
{
	const qint64 now = static_cast<qint64>(_vertices.capacity() * sizeof(Vertex));
	s_liveVertexStructBytes += now - _vertexStructBytesCounted;
	_vertexStructBytesCounted = now;
}

// Called at the end of setupMesh(), when the separate arrays hold everything the structs do.
void SceneMesh::dropVertexStructsIfLarge()
{
	trackVertexStructBytes();
	const qint64 budget = compactVertexStorageBudgetBytes();
	if (budget <= 0 || s_liveVertexStructBytes.load() <= budget || _vertices.empty())
		return;
	// Skinned and morph-target meshes keep their structs: their update paths work on them.
	if (hasSkinning() || hasMorphTargets() || !_baseVertices.empty()) // NOLINT(clang-analyzer-optin.cplusplus.VirtualCall)
		return;
	const size_t n = _vertices.size();
	if (cpuPoints().size() != n * 3 || cpuNormals().size() != n * 3 || cpuColors().size() != n * 4
		|| cpuTangents().size() != n * 3 || cpuBitangents().size() != n * 3)
		return;
	// MODELVIEWER_VERIFY_VERTEX_DROP=1: prove the rebuild is bit-exact before the originals are freed (logged once per mesh on a miss).
	static const bool verify = qEnvironmentVariableIntValue("MODELVIEWER_VERIFY_VERTEX_DROP") != 0;
	if (verify)
	{
		const std::vector<Vertex> rebuilt = rebuildVertexStructs();
		if (rebuilt.size() != n || std::memcmp(rebuilt.data(), _vertices.data(), n * sizeof(Vertex)) != 0)
			Logger::instance().warning(QStringLiteral("[VertexDrop] rebuild differs from the original for mesh '%1' (%2 vertices)")
				.arg(_name).arg(n), QStringLiteral("Performance"));
	}
	std::vector<Vertex>().swap(_vertices);
	_vertexStructsDropped = true;
	trackVertexStructBytes();
}

const vector<unsigned int>& SceneMesh::indices() const
{
    return _indices;
}

vector<Material::Texture> SceneMesh::textures() const
{
    return _textures;
}

void SceneMesh::getMeshData(std::vector<Vertex>& vertices,
	std::vector<unsigned int>& indices) const
{
	vertices = _vertexStructsDropped ? rebuildVertexStructs() : _vertices;
	indices = _indices;
}

// Set new mesh data and upload to GPU (no optimization)
void SceneMesh::setMeshData(const std::vector<Vertex>& vertices,
	const std::vector<unsigned int>& indices,
	const std::vector<unsigned int>* sourceVertexMap)
{
	clearDrawRanges(); // the vertex layout is about to change
	QVector<MorphTargetData> remappedMorphTargets;
	if (!_morphTargets.isEmpty() &&
		sourceVertexMap &&
		sourceVertexMap->size() == vertices.size())
	{
		remappedMorphTargets = _morphTargets;
		for (MorphTargetData& morphTarget : remappedMorphTargets)
		{
			auto remapDeltas = [&](std::vector<glm::vec3>& deltas)
			{
				if (deltas.empty())
					return;

				std::vector<glm::vec3> remapped(vertices.size(), glm::vec3(0.0f));
				for (size_t i = 0; i < sourceVertexMap->size(); ++i)
				{
					const unsigned int sourceIndex = (*sourceVertexMap)[i];
					if (sourceIndex >= deltas.size())
					{
						deltas.clear();
						return;
					}

					remapped[i] = deltas[sourceIndex];
				}

				deltas = std::move(remapped);
			};

			remapDeltas(morphTarget.positionDeltas);
			remapDeltas(morphTarget.normalDeltas);
			remapDeltas(morphTarget.tangentDeltas);
		}
	}

	// Source-mesh provenance (see MeshImportAdaptor::sourceMeshIds()'s doc
	// comment) is keyed to THIS mesh's vertex array exactly like morph target
	// deltas above, and this function can replace that array wholesale (e.g.
	// UVGenerator/SetMeshUVsCommand splitting vertices at a seam) - so it
	// needs the exact same remap-or-drop treatment, not silent staleness.
	// sourceVertexMap[i] = the OLD index the NEW vertex i came from, same
	// convention remapDeltas() above already relies on.
	std::vector<quint64> remappedSourceIds;
	if (_importState.hasSourceMeshIds())
	{
		if (sourceVertexMap && sourceVertexMap->size() == vertices.size())
		{
			const std::vector<quint64>& oldIds = _importState.sourceMeshIds();
			remappedSourceIds.resize(vertices.size(), 0);
			for (size_t i = 0; i < sourceVertexMap->size(); ++i)
			{
				const unsigned int sourceIndex = (*sourceVertexMap)[i];
				if (sourceIndex >= oldIds.size())
				{
					// Can't reliably remap - drop rather than risk a stale/
					// misaligned array silently surviving.
					remappedSourceIds.clear();
					break;
				}
				remappedSourceIds[i] = oldIds[sourceIndex];
			}
		}
		// No usable sourceVertexMap (null, or size doesn't match the NEW
		// vertex count): there is no way to know which new vertex came from
		// which old one, so the old array is simply dropped (left empty)
		// rather than kept misaligned with the new vertices() order.
		_importState.setSourceMeshIds(std::move(remappedSourceIds));
	}

	_vertices = vertices;
	_vertexStructsDropped = false;
	trackVertexStructBytes();
	_indices = indices;
	noteRenderStateChanged(MeshInstanceState::SiteIndexRemap);
	if (!remappedMorphTargets.isEmpty())
		_morphTargets = std::move(remappedMorphTargets);
	if (!_morphTargets.isEmpty())
		_baseVertices = vertices;
	else
		std::vector<Vertex>().swap(_baseVertices);

	// Re-upload to GPU (no optimization)
	setupMesh();

	// Setup transformation again (in case bounds changed)
	setupTransformation();

	if (!_morphTargets.isEmpty())
	{
		const QVector<float> weightsToApply = !_currentMorphWeights.isEmpty()
			? _currentMorphWeights
			: _defaultMorphWeights;
		_currentMorphWeights.clear();
		if (!weightsToApply.isEmpty())
			applyMorphWeights(weightsToApply);
	}
}

void SceneMesh::setMorphTargets(const QVector<MorphTargetData>& targets,
	const QVector<float>& defaultWeights)
{
	_morphTargets = targets;
	noteRenderStateChanged(MeshInstanceState::SiteMorph);
	_defaultMorphWeights = defaultWeights;
	_currentMorphWeights.clear();
	if (_morphTargets.isEmpty())
	{
		std::vector<Vertex>().swap(_baseVertices);
		return;
	}
	restoreVertexStructs();
	if (_baseVertices.empty())
		_baseVertices = _vertices;

	bool hasNonZeroDefault = false;
	for (float weight : std::as_const(_defaultMorphWeights))
	{
		if (std::abs(weight) > 0.0001f)
		{
			hasNonZeroDefault = true;
			break;
		}
	}

	if (hasNonZeroDefault)
		applyMorphWeights(_defaultMorphWeights);
	else
		_currentMorphWeights = _defaultMorphWeights;
}

void SceneMesh::applyMorphWeights(const QVector<float>& weights)
{
	if (_morphTargets.isEmpty() || _baseVertices.empty())
		return;

	QVector<float> clampedWeights = weights;
	if (clampedWeights.size() < _morphTargets.size())
		clampedWeights.resize(_morphTargets.size());

	if (_currentMorphWeights == clampedWeights)
		return;

	_vertices = _baseVertices;
	_vertexStructsDropped = false;
	trackVertexStructBytes();
	for (size_t vertexIndex = 0; vertexIndex < _vertices.size(); ++vertexIndex)
	{
		glm::vec3 position = _baseVertices[vertexIndex].Position;
		glm::vec3 normal = _baseVertices[vertexIndex].Normal;
		glm::vec3 tangent = _baseVertices[vertexIndex].Tangent;
		bool normalChanged = false;
		bool tangentChanged = false;

		for (int targetIndex = 0; targetIndex < _morphTargets.size(); ++targetIndex)
		{
			const float weight = clampedWeights.value(targetIndex, 0.0f);
			if (std::abs(weight) <= 0.0001f)
				continue;

			const MorphTargetData& target = _morphTargets[targetIndex];
			if (target.positionDeltas.size() == _vertices.size())
				position += target.positionDeltas[vertexIndex] * weight;
			if (target.normalDeltas.size() == _vertices.size())
			{
				normal += target.normalDeltas[vertexIndex] * weight;
				normalChanged = true;
			}
			if (target.tangentDeltas.size() == _vertices.size())
			{
				tangent += target.tangentDeltas[vertexIndex] * weight;
				tangentChanged = true;
			}
		}

		_vertices[vertexIndex].Position = position;

		if (normalChanged && glm::length(normal) > 0.0001f)
			normal = glm::normalize(normal);
		if (tangentChanged && glm::length(tangent) > 0.0001f)
			tangent = glm::normalize(tangent);

		_vertices[vertexIndex].Normal = normal;
		_vertices[vertexIndex].Tangent = tangent;

		if ((normalChanged || tangentChanged) &&
			glm::length(normal) > 0.0001f &&
			glm::length(tangent) > 0.0001f)
		{
			glm::vec3 bitangent = glm::cross(normal, tangent);
			if (glm::length(bitangent) > 0.0001f)
				_vertices[vertexIndex].Bitangent = glm::normalize(bitangent);
		}
	}

	_currentMorphWeights = clampedWeights;
	setupMesh();
	setupTransformation();
}

void SceneMesh::resetMorphTargets()
{
	if (_morphTargets.isEmpty())
		return;

	applyMorphWeights(_defaultMorphWeights);
}

void SceneMesh::setAlbedoPBRMap(unsigned int albedoMap)
{
	_material.setAlbedoTextureId(albedoMap);
	replaceOrAppendTexture("albedoMap", albedoMap, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setMetallicPBRMap(unsigned int metallicMap)
{
	_material.setMetallicTextureId(metallicMap);
	replaceOrAppendTexture("metallicMap", metallicMap, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setEmissivePBRMap(unsigned int emissiveMap)
{
	_material.setEmissiveTextureId(emissiveMap);
	replaceOrAppendTexture("emissiveMap", emissiveMap, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setRoughnessPBRMap(unsigned int roughnessMap)
{
	_material.setRoughnessTextureId(roughnessMap);
	replaceOrAppendTexture("roughnessMap", roughnessMap, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setNormalPBRMap(unsigned int normalMap)
{
	_material.setNormalTextureId(normalMap);
	replaceOrAppendTexture("normalMap", normalMap, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setAOPBRMap(unsigned int aoMap)
{
	_material.setOcclusionTextureId(aoMap);
	replaceOrAppendTexture("aoMap", aoMap, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setHeightPBRMap(unsigned int heightMap)
{
	_material.setHeightTextureId(heightMap);
	replaceOrAppendTexture("heightMap", heightMap, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setOpacityPBRMap(unsigned int opacityMap)
{
	_material.setOpacityTextureId(opacityMap);
	_material.setBlendMode(Material::BlendMode::Alpha);
	replaceOrAppendTexture("opacityMap", opacityMap, true);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setIORPBRMap(unsigned int iorMap)
{
	_material.setIORTextureId(iorMap);
	replaceOrAppendTexture("iorMap", iorMap, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setClearcoatPBRMap(unsigned int clearcoatColorMap)
{
	_material.setClearcoatColorTextureId(clearcoatColorMap);
	replaceOrAppendTexture("clearcoatColorMap", clearcoatColorMap, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setClearcoatRoughnessPBRMap(unsigned int clearcoatRoughnessMap)
{
	_material.setClearcoatRoughnessTextureId(clearcoatRoughnessMap);
	replaceOrAppendTexture("clearcoatRoughnessMap", clearcoatRoughnessMap, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setClearcoatNormalPBRMap(unsigned int clearcoatNormalMap)
{
	_material.setClearcoatNormalTextureId(clearcoatNormalMap);
	replaceOrAppendTexture("clearcoatNormalMap", clearcoatNormalMap, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setSheenColorPBRMap(unsigned int sheenMap)
{
	_material.setSheenColorTextureId(sheenMap);
	replaceOrAppendTexture("sheenColorMap", sheenMap, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setSheenRoughnessPBRMap(unsigned int sheenRoughnessMap)
{
	_material.setSheenRoughnessTextureId(sheenRoughnessMap);
	replaceOrAppendTexture("sheenRoughnessMap", sheenRoughnessMap, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setTransmissionPBRMap(unsigned int transmissionMap)
{
	_material.setTransmissionTextureId(transmissionMap);
	replaceOrAppendTexture("transmissionMap", transmissionMap, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearAlbedoPBRMap()
{
	_material.setAlbedoTextureId(0);
	removeTexturesByType({ "albedoMap" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearMetallicPBRMap()
{
	_material.setMetallicTextureId(0);
	removeTexturesByType({ "metallicMap" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearRoughnessPBRMap()
{
	_material.setRoughnessTextureId(0);
	removeTexturesByType({ "roughnessMap" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearNormalPBRMap()
{
	_material.setNormalTextureId(0);
	removeTexturesByType({ "normalMap" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearAOPBRMap()
{
	_material.setOcclusionTextureId(0);
	removeTexturesByType({ "aoMap", "occlusionMap" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearHeightPBRMap()
{
	_material.setHeightTextureId(0);
	removeTexturesByType({ "heightMap" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearOpacityPBRMap()
{
	_material.setOpacityTextureId(0);
	removeTexturesByType({ "opacityMap" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearTransmissionPBRMap()
{
	_material.setTransmissionTextureId(0);
	removeTexturesByType({ "transmissionMap" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearIORPBRMap()
{
	_material.setIORTextureId(0);
	removeTexturesByType({ "iorMap" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearSheenColorPBRMap()
{
	_material.setSheenColorTextureId(0);
	removeTexturesByType({ "sheenColorMap" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearSheenRoughnessPBRMap()
{
	_material.setSheenRoughnessTextureId(0);
	removeTexturesByType({ "sheenRoughnessMap" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearClearcoatPBRMap()
{
	_material.setClearcoatColorTextureId(0);
	removeTexturesByType({ "clearcoatColorMap" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearClearcoatRoughnessPBRMap()
{
	_material.setClearcoatRoughnessTextureId(0);
	removeTexturesByType({ "clearcoatRoughnessMap" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearClearcoatNormalPBRMap()
{
	_material.setClearcoatNormalTextureId(0);
	removeTexturesByType({ "clearcoatNormalMap" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearAllPBRMaps()
{
	_material.setAlbedoTextureId(0);
	_material.setMetallicTextureId(0);
	_material.setEmissiveTextureId(0);
	_material.setRoughnessTextureId(0);
	_material.setNormalTextureId(0);
	_material.setOcclusionTextureId(0);
	_material.setHeightTextureId(0);
	_material.setOpacityTextureId(0);
	_material.setTransmissionTextureId(0);
	_material.setIORTextureId(0);
	_material.setSheenColorTextureId(0);
	_material.setSheenRoughnessTextureId(0);
	_material.setClearcoatColorTextureId(0);
	_material.setClearcoatRoughnessTextureId(0);
	_material.setClearcoatNormalTextureId(0);
	_material.setSpecularGlossinessTextureId(0);

	removeTexturesByType({
		"albedoMap",
		"metallicMap",
		"emissiveMap",
		"roughnessMap",
		"normalMap",
		"aoMap",
		"occlusionMap",
		"heightMap",
		"opacityMap",
		"transmissionMap",
		"iorMap",
		"sheenColorMap",
		"sheenRoughnessMap",
		"clearcoatColorMap",
		"clearcoatRoughnessMap",
		"clearcoatNormalMap",
		"specularGlossinessMap"
	});
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setDiffuseADSMap(unsigned int diffuseTex)
{
	_materialState.diffuseADSMap() = diffuseTex;
	replaceOrAppendTexture("texture_diffuse", diffuseTex, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setSpecularADSMap(unsigned int specularTex)
{
	_materialState.specularADSMap() = specularTex;
	replaceOrAppendTexture("texture_specular", specularTex, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setEmissiveADSMap(unsigned int emissiveTex)
{
	_materialState.emissiveADSMap() = emissiveTex;
	replaceOrAppendTexture("texture_emissive", emissiveTex, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setNormalADSMap(unsigned int normalTex)
{
	_materialState.normalADSMap() = normalTex;
	replaceOrAppendTexture("texture_normal", normalTex, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setHeightADSMap(unsigned int heightTex)
{
	_materialState.heightADSMap() = heightTex;
	replaceOrAppendTexture("texture_height", heightTex, false);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::setOpacityADSMap(unsigned int opacityTex)
{
	_materialState.opacityADSMap() = opacityTex;
	replaceOrAppendTexture("texture_opacity", opacityTex, true);
	_material.setBlendMode(Material::BlendMode::Alpha);
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearDiffuseADSMap()
{
	_materialState.diffuseADSMap() = 0;
	removeTexturesByType({ "texture_diffuse" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearSpecularADSMap()
{
	_materialState.specularADSMap() = 0;
	removeTexturesByType({ "texture_specular" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearEmissiveADSMap()
{
	_materialState.emissiveADSMap() = 0;
	removeTexturesByType({ "texture_emissive" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearNormalADSMap()
{
	_materialState.normalADSMap() = 0;
	removeTexturesByType({ "texture_normal" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearHeightADSMap()
{
	_materialState.heightADSMap() = 0;
	removeTexturesByType({ "texture_height" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearOpacityADSMap()
{
	_materialState.opacityADSMap() = 0;
	removeTexturesByType({ "texture_opacity" });
	markTexturesDirty();
	markUniformsDirty();
}

void SceneMesh::clearAllADSMaps()
{
	clearDiffuseADSMap();
	clearSpecularADSMap();
	clearEmissiveADSMap();
	clearNormalADSMap();
	clearHeightADSMap();
	clearOpacityADSMap();
}

void SceneMesh::setTextureMaps(const Material& material)
{
	// Runtime-resolved Material instances can point at shared textures from
	// ViewportWidget's cache. Sync to those ids without deleting or recreating them.
	_material = material;
	cacheBaseVolumeProperties();
	applyScaledVolumeProperties();

	_textures.clear();

	auto syncTexture = [this](bool present, const char* type, GLuint id, bool hasAlpha = false)
	{
		if (present)
			replaceOrAppendTexture(type, id, hasAlpha);
	};

	syncTexture(material.hasAlbedoMap(), "albedoMap", material.albedoTextureId());
	syncTexture(material.hasMetallicMap(), "metallicMap", material.metallicTextureId());
	syncTexture(material.hasEmissiveMap(), "emissiveMap", material.emissiveTextureId());
	syncTexture(material.hasRoughnessMap(), "roughnessMap", material.roughnessTextureId());
	syncTexture(material.hasNormalMap(), "normalMap", material.normalTextureId());
	syncTexture(material.hasAOMap(), "aoMap", material.occlusionTextureId());
	syncTexture(material.hasHeightMap(), "heightMap", material.heightTextureId());
	syncTexture(material.hasOpacityMap(), "opacityMap", material.opacityTextureId(), true);
	syncTexture(material.hasTransmissionMap(), "transmissionMap", material.transmissionTextureId());
	syncTexture(material.hasIORMap(), "iorMap", material.iorTextureId());
	syncTexture(material.hasSheenColorMap(), "sheenColorMap", material.sheenColorTextureId());
	syncTexture(material.hasSheenRoughnessMap(), "sheenRoughnessMap", material.sheenRoughnessTextureId());
	syncTexture(material.hasClearcoatColorMap(), "clearcoatColorMap", material.clearcoatColorTextureId());
	syncTexture(material.hasClearcoatRoughnessMap(), "clearcoatRoughnessMap", material.clearcoatRoughnessTextureId());
	syncTexture(material.hasClearcoatNormalMap(), "clearcoatNormalMap", material.clearcoatNormalTextureId());
	syncTexture(material.hasIridescenceMap(), "iridescenceMap", material.iridescenceTextureId());
	syncTexture(material.hasIridescenceThicknessMap(), "iridescenceThicknessMap", material.iridescenceThicknessTextureId());
	syncTexture(material.hasSpecularFactorMap(), "specularFactorMap", material.specularFactorTextureId());
	syncTexture(material.hasSpecularColorMap(), "specularColorMap", material.specularColorTextureId());
	syncTexture(material.hasAnisotropyMap(), "anisotropyMap", material.anisotropyTextureId());
	syncTexture(material.hasThicknessMap(), "thicknessMap", material.thicknessTextureId());
	syncTexture(material.hasDiffuseMap(), "diffuseMap", material.diffuseTextureId());
	syncTexture(material.hasDiffuseTransmissionMap(), "diffuseTransmissionMap", material.diffuseTransmissionTextureId());
	syncTexture(material.hasDiffuseTransmissionColorMap(), "diffuseTransmissionColorMap", material.diffuseTransmissionColorTextureId());
	syncTexture(material.hasSpecularGlossinessMap(), "specularGlossinessMap", material.specularGlossinessTextureId());

	_materialState.diffuseADSMap() = material.hasAlbedoMap()
		? material.albedoTextureId()
		: (material.hasDiffuseMap() ? material.diffuseTextureId() : 0U);
	_materialState.specularADSMap() = material.hasMetallicMap() ? material.metallicTextureId() : 0U;
	_materialState.emissiveADSMap() = material.hasEmissiveMap() ? material.emissiveTextureId() : 0U;
	_materialState.normalADSMap() = material.hasNormalMap() ? material.normalTextureId() : 0U;
	_materialState.heightADSMap() = material.hasHeightMap() ? material.heightTextureId() : 0U;
	_materialState.opacityADSMap() = material.hasOpacityMap() ? material.opacityTextureId() : 0U;

	syncTexture(_materialState.diffuseADSMap() != 0, "texture_diffuse", _materialState.diffuseADSMap());
	syncTexture(_materialState.specularADSMap() != 0, "texture_specular", _materialState.specularADSMap());
	syncTexture(_materialState.emissiveADSMap() != 0, "texture_emissive", _materialState.emissiveADSMap());
	syncTexture(_materialState.normalADSMap() != 0, "texture_normal", _materialState.normalADSMap());
	syncTexture(_materialState.heightADSMap() != 0, "texture_height", _materialState.heightADSMap());
	syncTexture(_materialState.opacityADSMap() != 0, "texture_opacity", _materialState.opacityADSMap(), true);

	markTexturesDirty();
	markUniformsDirty();
	// the textures are new: the vertex buffers must have what they are sampled with (a no-op without a GL context; the draw passes retry)
	ensureTextureVertexAttributes();
}

void SceneMesh::replaceOrAppendTexture(const std::string& type, GLuint id, bool hasAlpha)
{
	for (auto& t : _textures)
	{
		if (t.type == type)
		{
			t.id = id;
			t.hasAlpha = hasAlpha;
			return;
		}
	}
	Material::Texture t; t.id = id; t.type = type; t.hasAlpha = hasAlpha;
	_textures.push_back(t);
}

void SceneMesh::removeTexturesByType(std::initializer_list<std::string> types)
{
	_textures.erase(
		std::remove_if(_textures.begin(), _textures.end(),
			[&](const Material::Texture& texture)
			{
				return std::find(types.begin(), types.end(), texture.type) != types.end();
			}),
		_textures.end());
}

void SceneMesh::deleteTextures()
{
	glDeleteTextures(1, &_materialState.diffuseADSMap());
	glDeleteTextures(1, &_materialState.specularADSMap());
	glDeleteTextures(1, &_materialState.emissiveADSMap());
	glDeleteTextures(1, &_materialState.normalADSMap());
	glDeleteTextures(1, &_materialState.heightADSMap());
	glDeleteTextures(1, &_materialState.opacityADSMap());
	RenderableMesh::deleteTextures();
}

void SceneMesh::releaseContextBoundGpuResources()
{
	const bool shareContexts = IGpuContextResource::contextsAreShared();
	RenderableMesh::releaseContextBoundGpuResources();

	if (!shareContexts && _lodIndexBuffer.isCreated())
		_lodIndexBuffer.destroy();
	if (!shareContexts && _featureEdgeIndexBuffer.isCreated())
		_featureEdgeIndexBuffer.destroy();
	if (_featureEdgeVAO.isCreated())
		_featureEdgeVAO.destroy();
	if (!shareContexts && _occEdgeVertexBuffer.isCreated())
		_occEdgeVertexBuffer.destroy();
	if (_occEdgeVAO.isCreated())
		_occEdgeVAO.destroy();
}

void SceneMesh::restoreContextBoundGpuResources(QOpenGLShaderProgram* prog)
{
	const bool shareContexts = IGpuContextResource::contextsAreShared();
	RenderableMesh::restoreContextBoundGpuResources(prog);

	if (!shareContexts)
	{
		_lodIndexBuffer = FastGlBuffer(FastGlBuffer::IndexBuffer);
		_featureEdgeIndexBuffer = FastGlBuffer(FastGlBuffer::IndexBuffer);
		_occEdgeVertexBuffer = FastGlBuffer(FastGlBuffer::VertexBuffer);
	}
	if (_featureEdgeVAO.isCreated())
		_featureEdgeVAO.destroy();
	if (_occEdgeVAO.isCreated())
		_occEdgeVAO.destroy();

	if (shareContexts)
	{
		if (wireframeFeaturesEnabled())
		{
			if (_importState.hasOccEdges())
				setPrecomputedOccEdges(_importState.occEdgeSegments(), _importState.occEdgeBoundaries(), _importState.occEdgeCircles(), _importState.occEdgeVertexTolerance());
			else if (!_featureEdgeIndices.empty())
			{
				_featureEdgeCount = static_cast<GLsizei>(_featureEdgeIndices.size());
				bindFeatureEdgeVertexState();
			}
		}

		_textureBindingsDirty = true;
		_uniformsDirty = true;
		return;
	}

	if (!_lod1Indices.empty())
		uploadLodTier();
	if (wireframeFeaturesEnabled())
	{
		if (_importState.hasOccEdges())
			setPrecomputedOccEdges(_importState.occEdgeSegments(), _importState.occEdgeBoundaries(), _importState.occEdgeCircles(), _importState.occEdgeVertexTolerance());
		else if (!_featureEdgeIndices.empty())
		{
			_featureEdgeCount = static_cast<GLsizei>(_featureEdgeIndices.size());
			if (!_featureEdgeIndexBuffer.isCreated())
				_featureEdgeIndexBuffer.create();
			_featureEdgeIndexBuffer.bind();
			_featureEdgeIndexBuffer.setUsagePattern(FastGlBuffer::StaticDraw);
			_featureEdgeIndexBuffer.allocate(_featureEdgeIndices.data(),
				static_cast<int>(_featureEdgeIndices.size() * sizeof(uint32_t)));
			_featureEdgeIndexBuffer.release();

			bindFeatureEdgeVertexState();
		}
		else
			buildAndUploadFeatureEdges(15.0f);
	}

	_textureBindingsDirty = true;
	_uniformsDirty = true;
}
