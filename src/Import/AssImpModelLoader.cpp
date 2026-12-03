#include "AssImpModelLoader.h"
#include "Jt/JtLengthUnit.h"

#include "BRepToAssimpConverter.h"
#include "ImportDiagnostics.h"
#include "ImportMetadata.h"
#include <QElapsedTimer>
#include <QUuid>
#include "Logger.h"
#include <QSettings>
#include <algorithm>
#include <map>
#include <atomic>
#include <functional>
#include <chrono>
#include <thread>
#include <Standard_Failure.hxx>
#include <new>
#include "ThreeDXml/Importer.h"
#include "Usd/Importer.h"
#include "Usd/UsdRuntime.h"
#include "Inventor/AssemblyScene.h"
#include "Inventor/PartSolid.h"
#include "Parasolid/XtSceneImporter.h"
#include "Parasolid/XtImport.h"
#include "MeshImportAdaptor.h"
#include "SceneImportCounts.h"
#include "IXCAFDocProcessor.hxx"
#include "XCAFDocProcessorFactory.hxx"
#include "XCAFSTEPProcessor.hxx"
#include "XCAFIGESProcessor.hxx"
#include "XCAFBREPProcessor.hxx"

#include "MainWindow.h"
#include "ModelViewer.h"
#include "TangentGenerator.h"
#include "Utils.h"
#include "UVGenerator.h"
#include <QApplication>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QCheckBox>
#include <QLayout>
#include <Quantity_ColorRGBA.hxx>
#include <TDocStd_Document.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp_Explorer.hxx>
#include <cmath>
#include <limits>
#include <unordered_set>
#include <mutex>
#include <memory>
#include <unordered_map>

using namespace std;

namespace
{
QMatrix4x4 aiToQMatrix4x4(const aiMatrix4x4& matrix)
{
	QMatrix4x4 result;
	result.setRow(0, QVector4D(matrix.a1, matrix.a2, matrix.a3, matrix.a4));
	result.setRow(1, QVector4D(matrix.b1, matrix.b2, matrix.b3, matrix.b4));
	result.setRow(2, QVector4D(matrix.c1, matrix.c2, matrix.c3, matrix.c4));
	result.setRow(3, QVector4D(matrix.d1, matrix.d2, matrix.d3, matrix.d4));
	return result;
}

glm::vec3 computeFallbackTangent(const glm::vec3& normal)
{
	const glm::vec3 safeNormal = glm::length(normal) > 0.0001f
		? glm::normalize(normal)
		: glm::vec3(0.0f, 1.0f, 0.0f);

	glm::vec3 referenceAxis = std::abs(safeNormal.y) < 0.999f
		? glm::vec3(0.0f, 1.0f, 0.0f)
		: glm::vec3(1.0f, 0.0f, 0.0f);

	glm::vec3 tangent = glm::cross(referenceAxis, safeNormal);
	if (glm::length(tangent) <= 0.0001f)
	{
		referenceAxis = glm::vec3(0.0f, 0.0f, 1.0f);
		tangent = glm::cross(referenceAxis, safeNormal);
	}

	return glm::normalize(tangent);
}

void assignFallbackTexCoords(Vertex& vertex)
{
	for (glm::vec2& texCoord : vertex.TexCoords)
	{
		texCoord = glm::vec2(0.0f);
	}
}

void assignFallbackTangentBasis(Vertex& vertex)
{
	const glm::vec3 safeNormal = glm::length(vertex.Normal) > 0.0001f
		? glm::normalize(vertex.Normal)
		: glm::vec3(0.0f, 1.0f, 0.0f);

	vertex.Tangent = computeFallbackTangent(safeNormal);
	vertex.Bitangent = glm::normalize(glm::cross(safeNormal, vertex.Tangent));
}

struct GltfPrimitiveVertexBasis
{
	std::vector<glm::vec3> positions;
	std::vector<glm::vec3> normals;
	std::vector<glm::vec3> tangents;
};

struct GltfPrimitiveReference
{
	int meshIndex = -1;
	int primitiveIndex = -1;
};

QVector<GltfPrimitiveReference> parsePrimitiveReferencesFromMeshName(const QString& meshName)
{
	static const QRegularExpression primitiveRefPattern(
		QStringLiteral(R"(meshes\[(\d+)\]-(\d+))"));

	QVector<GltfPrimitiveReference> refs;
	QSet<QString> seenRefs;
	auto it = primitiveRefPattern.globalMatch(meshName);
	while (it.hasNext())
	{
		const QRegularExpressionMatch match = it.next();
		if (!match.hasMatch())
			continue;

		const QString key = match.captured(0);
		if (seenRefs.contains(key))
			continue;

		seenRefs.insert(key);
		refs.append({
			match.captured(1).toInt(),
			match.captured(2).toInt()
		});
	}

	return refs;
}

bool resolveSingleGltfMaterialFromPrimitiveRefs(const QVector<GltfPrimitiveReference>& refs,
	const QJsonArray& jsonMeshes,
	int& outMaterialIndex)
{
	bool materialAssigned = false;
	int resolvedMaterial = -1;

	for (const GltfPrimitiveReference& ref : refs)
	{
		if (ref.meshIndex < 0 || ref.meshIndex >= jsonMeshes.size())
			return false;

		const QJsonArray primitives =
			jsonMeshes.at(ref.meshIndex).toObject().value("primitives").toArray();
		if (ref.primitiveIndex < 0 || ref.primitiveIndex >= primitives.size())
			return false;

		const QJsonObject primObj = primitives.at(ref.primitiveIndex).toObject();
		const int materialIndex = primObj.contains("material")
			? primObj.value("material").toInt(-1)
			: -1;

		if (!materialAssigned)
		{
			resolvedMaterial = materialIndex;
			materialAssigned = true;
		}
		else if (resolvedMaterial != materialIndex)
		{
			return false;
		}
	}

	if (!materialAssigned)
		return false;

	outMaterialIndex = resolvedMaterial;
	return resolvedMaterial >= 0;
}

bool resolveSingleGltfMaterialFromMeshName(const QString& aiMeshName,
	const QJsonArray& jsonMeshes,
	const QMap<QString, int>& meshNameToUniqueIndex,
	int& outMaterialIndex)
{
	auto resolveFromMeshIndex = [&](int meshIndex, int primitiveIndex) -> bool
	{
		if (meshIndex < 0 || meshIndex >= jsonMeshes.size())
			return false;

		const QJsonArray primitives =
			jsonMeshes.at(meshIndex).toObject().value("primitives").toArray();
		if (primitives.isEmpty())
			return false;

		if (primitiveIndex >= 0)
		{
			if (primitiveIndex >= primitives.size())
				return false;

			const QJsonObject primObj = primitives.at(primitiveIndex).toObject();
			outMaterialIndex = primObj.contains("material")
				? primObj.value("material").toInt(-1)
				: -1;
			return outMaterialIndex >= 0;
		}

		int resolvedMaterial = -1;
		for (const QJsonValue& primVal : primitives)
		{
			const QJsonObject primObj = primVal.toObject();
			const int materialIndex = primObj.contains("material")
				? primObj.value("material").toInt(-1)
				: -1;

			if (resolvedMaterial < 0)
				resolvedMaterial = materialIndex;
			else if (resolvedMaterial != materialIndex)
				return false;
		}

		outMaterialIndex = resolvedMaterial;
		return resolvedMaterial >= 0;
	};

	const auto exactIt = meshNameToUniqueIndex.find(aiMeshName);
	if (exactIt != meshNameToUniqueIndex.end() &&
		resolveFromMeshIndex(exactIt.value(), -1))
	{
		return true;
	}

	static const QRegularExpression primitiveSuffixPattern(
		QStringLiteral(R"(^(.*)-(\d+)$)"));
	const QRegularExpressionMatch match = primitiveSuffixPattern.match(aiMeshName);
	if (!match.hasMatch())
		return false;

	const QString baseName = match.captured(1);
	const int primitiveIndex = match.captured(2).toInt();
	const auto baseIt = meshNameToUniqueIndex.find(baseName);
	if (baseIt == meshNameToUniqueIndex.end())
		return false;

	return resolveFromMeshIndex(baseIt.value(), primitiveIndex);
}

std::vector<unsigned int> buildMorphVertexRemap(const std::vector<Vertex>& importedVertices,
	const GltfPrimitiveVertexBasis& sourceBasis)
{
	auto squaredLength = [](const auto& value)
	{
		return glm::dot(value, value);
	};

	if (importedVertices.size() != sourceBasis.positions.size())
		return {};

	std::vector<unsigned int> remap(importedVertices.size(), 0);
	std::vector<bool> used(sourceBasis.positions.size(), false);

	for (size_t importedIndex = 0; importedIndex < importedVertices.size(); ++importedIndex)
	{
		const Vertex& imported = importedVertices[importedIndex];
		float bestScore = std::numeric_limits<float>::max();
		int bestIndex = -1;

		for (int sourceIndex = 0; sourceIndex < static_cast<int>(sourceBasis.positions.size()); ++sourceIndex)
		{
			if (used[sourceIndex])
				continue;

			const glm::vec3 sourcePosition = sourceBasis.positions[sourceIndex];
			const glm::vec3 sourceNormal = sourceIndex < static_cast<int>(sourceBasis.normals.size())
				? sourceBasis.normals[sourceIndex]
				: glm::vec3(0.0f);
			const glm::vec3 sourceTangent = sourceIndex < static_cast<int>(sourceBasis.tangents.size())
				? sourceBasis.tangents[sourceIndex]
				: glm::vec3(0.0f);

			const float positionScore = squaredLength(imported.Position - sourcePosition);
			const float normalScore = squaredLength(imported.Normal - sourceNormal);
			const float tangentScore = squaredLength(imported.Tangent - sourceTangent);
			const float texScore = squaredLength(imported.TexCoords[0]);
			const float score = positionScore * 1000.0f + normalScore * 100.0f + tangentScore * 10.0f + texScore;

			if (score < bestScore)
			{
				bestScore = score;
				bestIndex = sourceIndex;
			}
		}

		if (bestIndex < 0)
			return {};

		used[bestIndex] = true;
		remap[importedIndex] = static_cast<unsigned int>(bestIndex);
	}

	return remap;
}

void reorderMorphTargetsToImportedVertexOrder(QVector<MorphTargetData>& morphTargets,
	const std::vector<unsigned int>& remap)
{
	if (morphTargets.isEmpty() || remap.empty())
		return;

	for (MorphTargetData& morphTarget : morphTargets)
	{
		if (!morphTarget.positionDeltas.empty())
		{
			std::vector<glm::vec3> reordered(remap.size());
			for (size_t importedIndex = 0; importedIndex < remap.size(); ++importedIndex)
				reordered[importedIndex] = morphTarget.positionDeltas[remap[importedIndex]];
			morphTarget.positionDeltas = std::move(reordered);
		}

		if (!morphTarget.normalDeltas.empty())
		{
			std::vector<glm::vec3> reordered(remap.size());
			for (size_t importedIndex = 0; importedIndex < remap.size(); ++importedIndex)
				reordered[importedIndex] = morphTarget.normalDeltas[remap[importedIndex]];
			morphTarget.normalDeltas = std::move(reordered);
		}

		if (!morphTarget.tangentDeltas.empty())
		{
			std::vector<glm::vec3> reordered(remap.size());
			for (size_t importedIndex = 0; importedIndex < remap.size(); ++importedIndex)
				reordered[importedIndex] = morphTarget.tangentDeltas[remap[importedIndex]];
			morphTarget.tangentDeltas = std::move(reordered);
		}
	}
}

// gltfPath  – path to the .glb / .gltf file
// matProc   – optional pointer to the loader's MaterialProcessor instance; when
//             provided its per-instance GLB caches are checked first so the file
//             is not re-read on every mesh.  Pass nullptr to force a cold read
//             (used only when no loader context is available).
bool loadAnimationJsonAndBuffer(const QString& gltfPath, QJsonDocument& doc,
                                QVector<QByteArray>& bufferData,
                                MaterialProcessor* matProc = nullptr)
{
	const bool isGlb = gltfPath.endsWith(".glb", Qt::CaseInsensitive);
	if (isGlb)
	{
		// Use the per-loader-instance cache populated by updateAiSceneWithGltfMaterials
		// and processGltf2CoreAndExtensions to avoid re-reading large binaries per mesh.
		if (matProc && matProc->fillAnimDataFromCache(gltfPath, doc, bufferData))
			return true;

		std::vector<uint8_t> glbBinaryBuffer;
		const QString jsonString = MaterialProcessor::extractJsonFromGLB(gltfPath, glbBinaryBuffer);
		if (jsonString.isEmpty())
			return false;

		doc = QJsonDocument::fromJson(jsonString.toUtf8());
		if (!doc.isObject())
			return false;

		bufferData.clear();
		bufferData.append(QByteArray(reinterpret_cast<const char*>(glbBinaryBuffer.data()),
			static_cast<int>(glbBinaryBuffer.size())));
		qDebug() << "[ANIM-GLB-LOAD] loaded GLB binary buffer size=" << (int)glbBinaryBuffer.size()
		         << "path=" << gltfPath;
		return true;
	}

	QFile file(gltfPath);
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
		return false;

	doc = QJsonDocument::fromJson(file.readAll());
	file.close();
	if (!doc.isObject())
		return false;

	const QJsonArray buffers = doc.object().value("buffers").toArray();
	bufferData.clear();
	if (buffers.isEmpty())
		return true;

	for (const QJsonValue& bufferValue : buffers)
	{
		const QString uri = bufferValue.toObject().value("uri").toString();
		if (uri.isEmpty())
			return false;

		if (uri.startsWith("data:", Qt::CaseInsensitive))
		{
			const QString dataUriContent = uri.mid(5);
			const int commaIdx = dataUriContent.indexOf(',');
			if (commaIdx < 0)
				return false;

			const QString metadata = dataUriContent.left(commaIdx);
			if (!metadata.endsWith("base64", Qt::CaseInsensitive))
				return false;

			const QByteArray decoded = QByteArray::fromBase64(dataUriContent.mid(commaIdx + 1).toUtf8());
			if (decoded.isEmpty())
				return false;

			bufferData.append(decoded);
			continue;
		}

		QFile bufferFile(QFileInfo(gltfPath).dir().filePath(uri));
		if (!bufferFile.open(QIODevice::ReadOnly))
			return false;
		bufferData.append(bufferFile.readAll());
	}
	return true;
}

bool readFloatAccessorData(const QJsonArray& accessors,
	const QJsonArray& bufferViews,
	const QVector<QByteArray>& bufferData,
	int accessorIndex,
	int expectedComponents,
	QVector<float>& outValues,
	int* outElementCount = nullptr)
{
	if (accessorIndex < 0 || accessorIndex >= accessors.size())
		return false;

	const QJsonObject accessor = accessors.at(accessorIndex).toObject();
	if (accessor.value("componentType").toInt() != 5126 || accessor.contains("sparse"))
		return false;

	const QString type = accessor.value("type").toString();
	int components = 0;
	if (type == "SCALAR") components = 1;
	else if (type == "VEC2") components = 2;
	else if (type == "VEC3") components = 3;
	else if (type == "VEC4") components = 4;
	else return false;

	if (expectedComponents > 0 && components != expectedComponents)
		return false;

	const int bufferViewIndex = accessor.value("bufferView").toInt(-1);
	if (bufferViewIndex < 0 || bufferViewIndex >= bufferViews.size())
		return false;

	const QJsonObject bufferView = bufferViews.at(bufferViewIndex).toObject();
	const int bufferIndex = bufferView.value("buffer").toInt(0);
	if (bufferIndex < 0 || bufferIndex >= bufferData.size())
		return false;
	const QByteArray& activeBuffer = bufferData[bufferIndex];
	const int count = accessor.value("count").toInt(0);
	const int accessorByteOffset = accessor.value("byteOffset").toInt(0);
	const int bufferViewByteOffset = bufferView.value("byteOffset").toInt(0);
	const int byteStride = bufferView.value("byteStride").toInt(components * static_cast<int>(sizeof(float)));
	const int baseOffset = bufferViewByteOffset + accessorByteOffset;

	if (count <= 0 || byteStride < components * static_cast<int>(sizeof(float)))
		return false;

	outValues.resize(count * components);
	for (int elementIndex = 0; elementIndex < count; ++elementIndex)
	{
		const int offset = baseOffset + elementIndex * byteStride;
		const int requiredBytes = offset + components * static_cast<int>(sizeof(float));
		if (requiredBytes > activeBuffer.size())
			return false;

		const float* src = reinterpret_cast<const float*>(activeBuffer.constData() + offset);
		for (int componentIndex = 0; componentIndex < components; ++componentIndex)
			outValues[elementIndex * components + componentIndex] = src[componentIndex];
	}

	if (outElementCount)
		*outElementCount = count;
	return true;
}

bool readScalarAccessorDataAsFloats(const QJsonArray& accessors,
	const QJsonArray& bufferViews,
	const QVector<QByteArray>& bufferData,
	int accessorIndex,
	QVector<float>& outValues,
	int* outElementCount = nullptr)
{
	if (accessorIndex < 0 || accessorIndex >= accessors.size())
		return false;

	const QJsonObject accessor = accessors.at(accessorIndex).toObject();
	if (accessor.contains("sparse") || accessor.value("type").toString() != "SCALAR")
		return false;

	const int componentType = accessor.value("componentType").toInt();
	const int bufferViewIndex = accessor.value("bufferView").toInt(-1);
	if (bufferViewIndex < 0 || bufferViewIndex >= bufferViews.size())
		return false;

	int componentSize = 0;
	switch (componentType)
	{
	case 5120: componentSize = 1; break; // BYTE
	case 5121: componentSize = 1; break; // UNSIGNED_BYTE
	case 5122: componentSize = 2; break; // SHORT
	case 5123: componentSize = 2; break; // UNSIGNED_SHORT
	case 5125: componentSize = 4; break; // UNSIGNED_INT
	case 5126: componentSize = 4; break; // FLOAT
	default:
		return false;
	}

	const QJsonObject bufferView = bufferViews.at(bufferViewIndex).toObject();
	const int bufferIndex = bufferView.value("buffer").toInt(0);
	if (bufferIndex < 0 || bufferIndex >= bufferData.size())
		return false;
	const QByteArray& activeBuffer = bufferData[bufferIndex];
	const int count = accessor.value("count").toInt(0);
	const int accessorByteOffset = accessor.value("byteOffset").toInt(0);
	const int bufferViewByteOffset = bufferView.value("byteOffset").toInt(0);
	const int byteStride = bufferView.value("byteStride").toInt(componentSize);
	const int baseOffset = bufferViewByteOffset + accessorByteOffset;
	if (count <= 0 || byteStride < componentSize)
		return false;

	outValues.resize(count);
	for (int elementIndex = 0; elementIndex < count; ++elementIndex)
	{
		const int offset = baseOffset + elementIndex * byteStride;
		const int requiredBytes = offset + componentSize;
		if (requiredBytes > activeBuffer.size())
			return false;

		const char* src = activeBuffer.constData() + offset;
		switch (componentType)
		{
		case 5120: outValues[elementIndex] = *reinterpret_cast<const qint8*>(src); break;
		case 5121: outValues[elementIndex] = *reinterpret_cast<const quint8*>(src); break;
		case 5122: outValues[elementIndex] = *reinterpret_cast<const qint16*>(src); break;
		case 5123: outValues[elementIndex] = *reinterpret_cast<const quint16*>(src); break;
		case 5125: outValues[elementIndex] = static_cast<float>(*reinterpret_cast<const quint32*>(src)); break;
		case 5126: outValues[elementIndex] = *reinterpret_cast<const float*>(src); break;
		default: return false;
		}
	}

	if (outElementCount)
		*outElementCount = count;
	return true;
}

bool decodeAnimationPointerTarget(const QString& pointer,
	int& materialIndex,
	GltfAnimationTextureTarget& textureTarget,
	GltfAnimationPointerProperty& pointerProperty)
{
	static const QRegularExpression propertyRegex(
		QStringLiteral("^/materials/(\\d+)/(.*)/extensions/KHR_texture_transform/(offset|scale|rotation)$"));
	const QRegularExpressionMatch match = propertyRegex.match(pointer);
	if (!match.hasMatch())
		return false;

	materialIndex = match.captured(1).toInt();
	const QString texturePath = match.captured(2);
	const QString property = match.captured(3);

	if (property == "offset")
		pointerProperty = GltfAnimationPointerProperty::Offset;
	else if (property == "scale")
		pointerProperty = GltfAnimationPointerProperty::Scale;
	else if (property == "rotation")
		pointerProperty = GltfAnimationPointerProperty::Rotation;
	else
		return false;

	if (texturePath == "pbrMetallicRoughness/baseColorTexture")
		textureTarget = GltfAnimationTextureTarget::Albedo;
	else if (texturePath == "pbrMetallicRoughness/metallicRoughnessTexture")
		textureTarget = GltfAnimationTextureTarget::MetallicRoughness;
	else if (texturePath == "normalTexture")
		textureTarget = GltfAnimationTextureTarget::Normal;
	else if (texturePath == "occlusionTexture")
		textureTarget = GltfAnimationTextureTarget::Occlusion;
	else if (texturePath == "emissiveTexture")
		textureTarget = GltfAnimationTextureTarget::Emissive;
	else if (texturePath == "extensions/KHR_materials_transmission/transmissionTexture")
		textureTarget = GltfAnimationTextureTarget::Transmission;
	else if (texturePath == "extensions/KHR_materials_volume/thicknessTexture")
		textureTarget = GltfAnimationTextureTarget::Thickness;
	else if (texturePath == "extensions/KHR_materials_volume/attenuationTexture")
		textureTarget = GltfAnimationTextureTarget::Thickness;
	else if (texturePath == "extensions/KHR_materials_sheen/sheenColorTexture")
		textureTarget = GltfAnimationTextureTarget::SheenColor;
	else if (texturePath == "extensions/KHR_materials_sheen/sheenRoughnessTexture")
		textureTarget = GltfAnimationTextureTarget::SheenRoughness;
	else if (texturePath == "extensions/KHR_materials_clearcoat/clearcoatTexture")
		textureTarget = GltfAnimationTextureTarget::Clearcoat;
	else if (texturePath == "extensions/KHR_materials_clearcoat/clearcoatRoughnessTexture")
		textureTarget = GltfAnimationTextureTarget::ClearcoatRoughness;
	else if (texturePath == "extensions/KHR_materials_clearcoat/clearcoatNormalTexture")
		textureTarget = GltfAnimationTextureTarget::ClearcoatNormal;
	else if (texturePath == "extensions/KHR_materials_iridescence/iridescenceTexture")
		textureTarget = GltfAnimationTextureTarget::Iridescence;
	else if (texturePath == "extensions/KHR_materials_iridescence/iridescenceThicknessTexture")
		textureTarget = GltfAnimationTextureTarget::IridescenceThickness;
	else if (texturePath == "extensions/KHR_materials_specular/specularTexture")
		textureTarget = GltfAnimationTextureTarget::SpecularFactor;
	else if (texturePath == "extensions/KHR_materials_specular/specularColorTexture")
		textureTarget = GltfAnimationTextureTarget::SpecularColor;
	else if (texturePath == "extensions/KHR_materials_anisotropy/anisotropyTexture")
		textureTarget = GltfAnimationTextureTarget::Anisotropy;
	else if (texturePath == "extensions/KHR_materials_diffuse_transmission/diffuseTransmissionTexture")
		textureTarget = GltfAnimationTextureTarget::DiffuseTransmission;
	else if (texturePath == "extensions/KHR_materials_diffuse_transmission/diffuseTransmissionColorTexture")
		textureTarget = GltfAnimationTextureTarget::DiffuseTransmissionColor;
	else if (texturePath == "extensions/KHR_materials_pbrSpecularGlossiness/diffuseTexture")
		textureTarget = GltfAnimationTextureTarget::Diffuse;
	else if (texturePath == "extensions/KHR_materials_pbrSpecularGlossiness/specularGlossinessTexture")
		textureTarget = GltfAnimationTextureTarget::SpecularGlossiness;
	else
		textureTarget = GltfAnimationTextureTarget::Unknown;

	return textureTarget != GltfAnimationTextureTarget::Unknown;
}

bool decodeMaterialFactorPointerTarget(const QString& pointer,
	int& materialIndex,
	GltfAnimationPointerProperty& pointerProperty)
{
	static const QRegularExpression baseColorRegex(
		QStringLiteral("^/materials/(\\d+)/pbrMetallicRoughness/baseColorFactor$"));
	const QRegularExpressionMatch match = baseColorRegex.match(pointer);
	if (!match.hasMatch())
		return false;

	materialIndex = match.captured(1).toInt();
	pointerProperty = GltfAnimationPointerProperty::BaseColorFactor;
	return materialIndex >= 0;
}

bool decodeNodeVisibilityPointerTarget(const QString& pointer, int& nodeIndex)
{
	static const QRegularExpression visibilityRegex(
		QStringLiteral("^/nodes/(\\d+)/extensions/KHR_node_visibility/visible$"));
	const QRegularExpressionMatch match = visibilityRegex.match(pointer);
	if (!match.hasMatch())
		return false;

	nodeIndex = match.captured(1).toInt();
	return nodeIndex >= 0;
}

bool loadMorphTargetsForAiMesh(const QString& gltfPath,
	const aiScene* scene,
	unsigned int aiMeshIndex,
	unsigned int expectedVertexCount,
	QVector<MorphTargetData>& outTargets,
	QVector<float>& outDefaultWeights,
	GltfPrimitiveVertexBasis* outBaseBasis = nullptr,
	MaterialProcessor* matProc = nullptr)
{
	QJsonDocument doc;
	QVector<QByteArray> bufferData;
	if (!loadAnimationJsonAndBuffer(gltfPath, doc, bufferData, matProc) || !doc.isObject() || !scene || !scene->mRootNode)
		return false;

	const QJsonObject root = doc.object();
	const QJsonArray jsonNodes = root.value("nodes").toArray();
	const QJsonArray jsonMeshes = root.value("meshes").toArray();
	const QJsonArray jsonScenes = root.value("scenes").toArray();
	const QJsonArray accessors = root.value("accessors").toArray();
	const QJsonArray bufferViews = root.value("bufferViews").toArray();

	const int sceneIdx = root.value("scene").toInt(0);
	QJsonArray rootNodeIndices;
	if (sceneIdx >= 0 && sceneIdx < jsonScenes.size())
		rootNodeIndices = jsonScenes[sceneIdx].toObject().value("nodes").toArray();
	if (rootNodeIndices.isEmpty())
		return false;

	struct Frame { aiNode* aiNodePtr; int gltfNodeIdx; };
	QVector<Frame> stack;
	aiNode* aiSceneRoot = scene->mRootNode;
	if (rootNodeIndices.size() == 1)
	{
		const int rootGltfIdx = rootNodeIndices[0].toInt();
		const QString gltfRootName = (rootGltfIdx >= 0 && rootGltfIdx < jsonNodes.size())
			? jsonNodes[rootGltfIdx].toObject().value("name").toString() : QString();
		const QString aiRootName = QString::fromUtf8(aiSceneRoot->mName.C_Str());
		if (aiRootName == gltfRootName || aiSceneRoot->mNumMeshes > 0)
			stack.append({ aiSceneRoot, rootGltfIdx });
		else if (aiSceneRoot->mNumMeshes == 0 && aiSceneRoot->mNumChildren == 1)
			stack.append({ aiSceneRoot->mChildren[0], rootGltfIdx });
	}
	else
	{
		for (int i = static_cast<int>(rootNodeIndices.size()) - 1; i >= 0; --i)
			if (i < static_cast<int>(aiSceneRoot->mNumChildren))
				stack.append({ aiSceneRoot->mChildren[i], rootNodeIndices[i].toInt() });
	}

	while (!stack.isEmpty())
	{
		const Frame frame = stack.takeLast();
		aiNode* aiNodePtr = frame.aiNodePtr;
		const int nodeIdx = frame.gltfNodeIdx;
		if (!aiNodePtr || nodeIdx < 0 || nodeIdx >= jsonNodes.size())
			continue;

		const QJsonObject nodeObj = jsonNodes[nodeIdx].toObject();
		if (nodeObj.contains("mesh") && aiNodePtr->mNumMeshes > 0)
		{
			const int gltfMeshIndex = nodeObj.value("mesh").toInt(-1);
			if (gltfMeshIndex >= 0 && gltfMeshIndex < jsonMeshes.size())
			{
				const QJsonObject meshObj = jsonMeshes[gltfMeshIndex].toObject();
				const QJsonArray primitives = meshObj.value("primitives").toArray();
				for (int primitiveIndex = 0; primitiveIndex < primitives.size() && primitiveIndex < static_cast<int>(aiNodePtr->mNumMeshes); ++primitiveIndex)
				{
					const unsigned int candidateAiMeshIndex = aiNodePtr->mMeshes[primitiveIndex];
					if (candidateAiMeshIndex != aiMeshIndex)
						continue;

					const QJsonObject primitiveObj = primitives[primitiveIndex].toObject();

					// KHR_draco_mesh_compression: this primitive's base
					// attributes (and indices) live only inside the
					// compressed blob referenced by primitiveObj.extensions.
					// KHR_draco_mesh_compression.bufferView - their "regular"
					// accessor entries (POSITION/NORMAL/TEXCOORD_0 etc.,
					// referenced from primitiveObj.attributes) intentionally
					// omit bufferView/byteOffset, since the real data isn't
					// there. readBasisAccessor() below reads those regular
					// accessor entries directly via readFloatAccessorData(),
					// which has no Draco decoder and simply fails (no
					// bufferView to read), leaving outBaseBasis empty - which
					// silently skips buildMorphVertexRemap()/
					// reorderMorphTargetsToImportedVertexOrder() at the call
					// site below, the exact step that exists to reconcile
					// Assimp's decoded vertex order against this function's
					// own raw-glTF-order reads. Draco compression reorders
					// vertices as part of its encoding, so skipping that
					// remap silently misapplies every morph delta read below
					// to the wrong vertex - confirmed via glTF-Sample-Assets'
					// MorphPrimitivesTest (glTF-Draco variant only; the
					// uncompressed glTF/glb variants of the same asset render
					// correctly, isolating this to Draco specifically).
					//
					// Bailing out here (before touching outTargets/
					// outDefaultWeights/outBaseBasis at all) leaves the
					// caller's ALREADY-POPULATED native-Assimp result (built
					// from mesh->mAnimMeshes just before this function is
					// called) standing uncontested instead of being
					// overwritten with data this function cannot correctly
					// order. That native path is reliable for exactly this
					// case: Assimp's own glTF2 importer (glTF2Importer.cpp's
					// target.position[0]->ExtractData(positionDiff,
					// vertexRemappingTable) call) extracts morph deltas using
					// the SAME vertexRemappingTable it uses for every other
					// per-vertex attribute (positions, colors, texcoords),
					// so it's internally consistent with whatever reordering
					// Draco decompression performed - unlike this function,
					// which has no visibility into that table at all.
					const QJsonObject primitiveExtensions = primitiveObj.value("extensions").toObject();
					if (primitiveExtensions.contains("KHR_draco_mesh_compression"))
						return false;

					const QJsonArray targets = primitiveObj.value("targets").toArray();
					if (targets.isEmpty())
						return false;

					if (outBaseBasis)
					{
						outBaseBasis->positions.clear();
						outBaseBasis->normals.clear();
						outBaseBasis->tangents.clear();

						const QJsonObject attributesObj = primitiveObj.value("attributes").toObject();
						auto readBasisAccessor = [&](const char* key, std::vector<glm::vec3>& destination)
						{
							const int accessorIndex = attributesObj.value(QString::fromUtf8(key)).toInt(-1);
							if (accessorIndex < 0)
								return;

							QVector<float> values;
							int count = 0;
							if (!readFloatAccessorData(accessors, bufferViews, bufferData, accessorIndex, 3, values, &count))
								return;
							if (count != static_cast<int>(expectedVertexCount))
								return;

							destination.reserve(count);
							for (int i = 0; i < count; ++i)
							{
								destination.emplace_back(
									values[i * 3 + 0],
									values[i * 3 + 1],
									values[i * 3 + 2]);
							}
						};

						readBasisAccessor("POSITION", outBaseBasis->positions);
						readBasisAccessor("NORMAL", outBaseBasis->normals);
						readBasisAccessor("TANGENT", outBaseBasis->tangents);
					}

					outDefaultWeights.clear();
					const QJsonArray weights = meshObj.value("weights").toArray();
					outDefaultWeights.reserve(weights.size());
					for (const QJsonValue& value : weights)
						outDefaultWeights.append(static_cast<float>(value.toDouble(0.0)));

					outTargets.clear();
					outTargets.reserve(targets.size());
					for (const QJsonValue& targetValue : targets)
					{
						const QJsonObject targetObj = targetValue.toObject();
						MorphTargetData morphTarget;

						auto readVec3Accessor = [&](const char* key, std::vector<glm::vec3>& destination)
						{
							const int accessorIndex = targetObj.value(QString::fromUtf8(key)).toInt(-1);
							if (accessorIndex < 0)
								return;

							QVector<float> values;
							int count = 0;
							if (!readFloatAccessorData(accessors, bufferViews, bufferData, accessorIndex, 3, values, &count))
								return;
							if (count != static_cast<int>(expectedVertexCount))
								return;

							destination.reserve(count);
							for (int i = 0; i < count; ++i)
							{
								destination.emplace_back(
									values[i * 3 + 0],
									values[i * 3 + 1],
									values[i * 3 + 2]);
							}
						};

						readVec3Accessor("POSITION", morphTarget.positionDeltas);
						readVec3Accessor("NORMAL", morphTarget.normalDeltas);
						readVec3Accessor("TANGENT", morphTarget.tangentDeltas);
						outTargets.append(std::move(morphTarget));
					}

					if (outDefaultWeights.size() < outTargets.size())
						outDefaultWeights.resize(outTargets.size());
					return !outTargets.isEmpty();
				}
			}
		}

		const QJsonArray gltfChildren = nodeObj.value("children").toArray();
		for (int i = static_cast<int>(gltfChildren.size()) - 1; i >= 0; --i)
			if (i < static_cast<int>(aiNodePtr->mNumChildren))
				stack.append({ aiNodePtr->mChildren[i], gltfChildren[i].toInt() });
	}

	return false;
}
}


void AssImpModelProgressHandler::UpdateFileRead(int currentStep, int numberOfSteps)
{
	if (_lastStage != 0)
	{
		_lastStage = 0;
		MainWindow::showStatusMessage(QObject::tr("Reading the model: %1").arg(_fileName));
	}
	Assimp::ProgressHandler::UpdateFileRead(currentStep, numberOfSteps);
}

void AssImpModelProgressHandler::UpdatePostProcess(int currentStep, int numberOfSteps)
{
	// One message per post-processing step (a handful at most): the steps are named by the flags the owner enabled, not by Assimp.
	const int stage = 1 + currentStep;
	// Assimp ends the post-processing with currentStep == numberOfSteps; that is not a step to announce ("step 6 of 5").
	if (_lastStage != stage && currentStep < numberOfSteps)
	{
		_lastStage = stage;
		MainWindow::showStatusMessage(QObject::tr("Post-processing the model, step %1 of %2: %3").arg(currentStep + 1).arg(numberOfSteps).arg(_fileName));
	}
	Assimp::ProgressHandler::UpdatePostProcess(currentStep, numberOfSteps);
}

bool AssImpModelProgressHandler::Update(float percentage)
{
	emit fileReadProcessed(percentage);
	return !(_cancelFlag && *_cancelFlag);
}

/*  Functions   */
namespace
{
	// Repeat occurrences of one part (the same aiMesh referenced by several nodes) are prepared once. The first occurrence runs the
	// full optimisation; later ones - same source mesh, same pre-optimisation index array, same extents - take its vertex remap,
	// optimised indices, LOD1 indices and feature edges instead of repeating meshopt. MODELVIEWER_NO_DEFINITION_PREP=1 turns this off.
	// The overdraw pass is tuned to the first occurrence's orientation; only the triangle draw order within the mesh is affected.
	struct DefinitionPrep
	{
		std::mutex mutex; // held while the first occurrence computes, so a concurrent repeat waits for it instead of redoing the work
		bool ready = false;
		quint64 indexHash = 0;
		size_t vertexCount = 0, indexCount = 0;
		float extents[3] = { 0.0f, 0.0f, 0.0f };
		std::vector<unsigned int> remap, indices, lod1;
		std::vector<uint32_t> featureEdges;
		bool hasFeatureEdges = false;
	};
}

// The prepared geometry of the parts of one load, by scene index: the first occurrence of a part computes it, the repeats take it. Belongs to
// the loader that reads the file (two loaders - documents loading at the same time - have separate caches, so scene indices cannot collide).
struct DefinitionPrepCache
{
	std::mutex mutex;
	std::unordered_map<int, std::shared_ptr<DefinitionPrep>> entries;
	std::atomic<int> hits{ 0 }, misses{ 0 };

	std::shared_ptr<DefinitionPrep> forScene(int sceneIndex)
	{
		std::lock_guard<std::mutex> lock(mutex);
		std::shared_ptr<DefinitionPrep>& entry = entries[sceneIndex];
		if (!entry)
			entry = std::make_shared<DefinitionPrep>();
		return entry;
	}

	void release()
	{
		{
			std::lock_guard<std::mutex> lock(mutex);
			entries.clear();
		}
		const int hitCount = hits.exchange(0), missCount = misses.exchange(0);
		if (hitCount + missCount > 0)
			ImportDiagnostics::checkpoint("worker.definition-prep", -1, hitCount, missCount);
	}
};

// Constructor, expects a filepath to a 3D model.
AssImpModelLoader::AssImpModelLoader() : QObject(),
	_importer(),
	_scene(nullptr),
	_errorMessage(""),
	_loadingCancelled(false),
	_selectedUVMethod(UVMethod::None),
	_autoScale(true),
	_autoOrient(true)
{
	_loadingCancelled = false;
	_definitionPrep = std::make_unique<DefinitionPrepCache>();
	_progHandler = new AssImpModelProgressHandler();
	_progHandler->setCancelFlag(&_loadingCancelled);
	_importer.SetProgressHandler(_progHandler);
	connect(_progHandler, SIGNAL(fileReadProcessed(float)), this, SLOT(processFileReadProgress(float)));

	{
		const QSettings importSettings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
		_autoOrient = importSettings.value("assimpAutoOrientCheckBox", true).toBool();
		// Settings > Import/Export > Auto Scale Models (default on): a loader is created per import, so a change applies to the next one.
		_autoScale = importSettings.value("assimpAutoScaleCheckBox", true).toBool();
	}
}

namespace
{
	// Assimp's aiProcess_JoinIdenticalVertices treats two vertices as the same when they are closer than an absolute 1e-5
	// (JoinVerticesProcess.cpp, CompareVerticesAlmostEqual), whatever the size of the mesh. A mesh whose vertices lie that close
	// together collapses into a handful of vertices (a glTF model of the public sample collection, scaled to 1e-4, lost the
	// vertices of its text labels this way). Auto-scale cannot help: it is applied to the finished scene, after the join.
	// Reads the POSITION bounds of a glTF / GLB file's meshes (the JSON only, not the binary data) and returns the diagonal of
	// the smallest mesh, or a negative value when it cannot be told.
	double smallestGltfMeshDiagonal(const QString& path)
	{
		QFile file(path);
		if (!file.open(QIODevice::ReadOnly))
			return -1.0;

		QByteArray json;
		if (path.endsWith(QStringLiteral(".glb"), Qt::CaseInsensitive))
		{
			const QByteArray head = file.read(20); // 12-byte header, then the first chunk's length and type
			if (head.size() < 20 || head.mid(0, 4) != "glTF" || head.mid(16, 4) != "JSON")
				return -1.0;
			const auto u32 = [&head](int at) {
				return static_cast<quint32>(static_cast<unsigned char>(head[at]))
					| (static_cast<quint32>(static_cast<unsigned char>(head[at + 1])) << 8)
					| (static_cast<quint32>(static_cast<unsigned char>(head[at + 2])) << 16)
					| (static_cast<quint32>(static_cast<unsigned char>(head[at + 3])) << 24);
			};
			const quint32 length = u32(12);
			if (length == 0 || length > 512u * 1024u * 1024u)
				return -1.0;
			json = file.read(length);
		}
		else
		{
			if (file.size() > 512LL * 1024 * 1024)
				return -1.0;
			json = file.readAll();
		}

		const QJsonObject root = QJsonDocument::fromJson(json).object();
		const QJsonArray accessors = root.value(QStringLiteral("accessors")).toArray();
		double smallest = -1.0;
		for (const QJsonValue& meshValue : root.value(QStringLiteral("meshes")).toArray())
		{
			for (const QJsonValue& primValue : meshValue.toObject().value(QStringLiteral("primitives")).toArray())
			{
				const int index = primValue.toObject().value(QStringLiteral("attributes")).toObject()
					.value(QStringLiteral("POSITION")).toInt(-1);
				if (index < 0 || index >= accessors.size())
					continue;
				const QJsonObject accessor = accessors.at(index).toObject();
				const QJsonArray lo = accessor.value(QStringLiteral("min")).toArray();
				const QJsonArray hi = accessor.value(QStringLiteral("max")).toArray();
				if (lo.size() < 3 || hi.size() < 3)
					continue;
				double sum = 0.0;
				for (int k = 0; k < 3; ++k)
				{
					const double d = hi.at(k).toDouble() - lo.at(k).toDouble();
					sum += d * d;
				}
				const double diagonal = std::sqrt(sum);
				if (diagonal > 0.0 && (smallest < 0.0 || diagonal < smallest))
					smallest = diagonal;
			}
		}
		return smallest;
	}

	// A mesh with a diagonal below this has vertices within a few 1e-5 of each other for any realistic vertex count.
	constexpr double kTinyMeshDiagonal = 0.01;
}

namespace
{
	// Trace aid (only computed when MODELVIEWER_IMPORT_DIAGNOSTICS is set): an FNV-1a hash of everything in an imported scene, in a
	// fixed order, so two runs - say with and without an optimisation - can be compared for an identical result.
	quint64 hashImportedScene(const aiScene& scene)
	{
		quint64 hash = 1469598103934665603ULL;
		const auto bytes = [&hash](const void* data, size_t size) {
			const auto* p = static_cast<const unsigned char*>(data);
			for (size_t i = 0; i < size; ++i) { hash ^= p[i]; hash *= 1099511628211ULL; }
		};
		bytes(&scene.mNumMeshes, sizeof(scene.mNumMeshes)); bytes(&scene.mNumMaterials, sizeof(scene.mNumMaterials));
		for (unsigned i = 0; i < scene.mNumMeshes; ++i)
		{
			const aiMesh& mesh = *scene.mMeshes[i];
			bytes(mesh.mName.C_Str(), mesh.mName.length); bytes(&mesh.mMaterialIndex, sizeof(unsigned)); bytes(&mesh.mNumVertices, sizeof(unsigned)); bytes(&mesh.mNumFaces, sizeof(unsigned));
			if (mesh.mVertices) bytes(mesh.mVertices, sizeof(aiVector3D) * mesh.mNumVertices);
			if (mesh.mNormals) bytes(mesh.mNormals, sizeof(aiVector3D) * mesh.mNumVertices);
			if (mesh.HasVertexColors(0)) bytes(mesh.mColors[0], sizeof(aiColor4D) * mesh.mNumVertices);
			for (unsigned f = 0; f < mesh.mNumFaces; ++f) bytes(mesh.mFaces[f].mIndices, sizeof(unsigned) * mesh.mFaces[f].mNumIndices);
		}
		for (unsigned i = 0; i < scene.mNumMaterials; ++i)
		{
			aiString name; scene.mMaterials[i]->Get(AI_MATKEY_NAME, name); bytes(name.C_Str(), name.length);
			aiColor4D colour; if (scene.mMaterials[i]->Get(AI_MATKEY_BASE_COLOR, colour) == AI_SUCCESS) bytes(&colour, sizeof(colour));
			if (scene.mMaterials[i]->Get(AI_MATKEY_COLOR_DIFFUSE, colour) == AI_SUCCESS) bytes(&colour, sizeof(colour));
		}
		const std::function<void(const aiNode*)> walk = [&](const aiNode* node) {
			bytes(node->mName.C_Str(), node->mName.length); bytes(&node->mTransformation, sizeof(aiMatrix4x4));
			bytes(&node->mNumMeshes, sizeof(unsigned)); bytes(node->mMeshes, sizeof(unsigned) * node->mNumMeshes);
			bytes(&node->mNumChildren, sizeof(unsigned));
			for (unsigned c = 0; c < node->mNumChildren; ++c) walk(node->mChildren[c]);
		};
		if (scene.mRootNode) walk(scene.mRootNode);
		return hash;
	}
}

namespace
{
	quint64 hashIndices(const std::vector<unsigned int>& indices)
	{
		quint64 hash = 1469598103934665603ULL;
		for (const unsigned int index : indices)
		{
			hash ^= index;
			hash *= 1099511628211ULL;
		}
		return hash;
	}

	void sortedExtents(const std::vector<Vertex>& vertices, float out[3])
	{
		glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
		for (const Vertex& vertex : vertices)
		{
			lo = glm::min(lo, vertex.Position);
			hi = glm::max(hi, vertex.Position);
		}
		const glm::vec3 size = hi - lo;
		out[0] = size.x; out[1] = size.y; out[2] = size.z;
		std::sort(out, out + 3);
	}

	bool sameExtents(const float a[3], const float b[3])
	{
		const float tolerance = 1.0e-4f * std::max(1.0f, a[2]);
		return std::fabs(a[0] - b[0]) <= tolerance && std::fabs(a[1] - b[1]) <= tolerance && std::fabs(a[2] - b[2]) <= tolerance;
	}
}

namespace
{
	void optimizeMeshData(AssImpMeshData& mesh, bool computeEdges, DefinitionPrepCache& cache)
	{
		if (mesh.geometryPrepared || mesh.featureEdgesPrepared || mesh.occFaceRemapPrepared)
			return;
		// Same conditions SceneMesh's constructor applies before optimizeMesh(), plus per-vertex data this pass does not remap
		// (skin, morph targets).
		if (!mesh.morphTargets.isEmpty() || !mesh.skinJoints.isEmpty())
			return;
		if (mesh.primitiveMode != GL_TRIANGLES || mesh.indices.empty() || (mesh.indices.size() % 3) != 0)
			return;
		try
		{
			// OCC meshes carry a per-face triangle table whose indices are valid against the PRE-optimisation triangle order; keep
			// the positions and indices to re-identify each face's triangles by position afterwards (what AssImpMeshBuilder did on
			// the GUI thread, after the constructor's own optimisation).
			const bool hasOccFaces = !mesh.precomputedOccFaceTriangleBounds.empty();
			// MODELVIEWER_NO_OCC_PREPARE=1 leaves OCC meshes to the constructor and the builder, as before (to compare the two paths).
			static const bool occPrepare = qEnvironmentVariableIntValue("MODELVIEWER_NO_OCC_PREPARE") == 0;
			if (hasOccFaces && !occPrepare)
				return;
			std::vector<glm::vec3> occSourcePositions;
			std::vector<unsigned int> occSourceIndices;
			if (hasOccFaces)
			{
				occSourcePositions.reserve(mesh.vertices.size());
				for (const Vertex& vertex : mesh.vertices)
					occSourcePositions.push_back(vertex.Position);
				occSourceIndices = mesh.indices;
			}
			static const bool definitionPrep = qEnvironmentVariableIntValue("MODELVIEWER_NO_DEFINITION_PREP") == 0;
			std::shared_ptr<DefinitionPrep> definition;
			std::unique_lock<std::mutex> definitionLock;
			float extents[3] = { 0.0f, 0.0f, 0.0f };
			quint64 indexHash = 0;
			if (definitionPrep && !hasOccFaces && mesh.sceneIndex >= 0)
			{
				definition = cache.forScene(mesh.sceneIndex);
				definitionLock = std::unique_lock<std::mutex>(definition->mutex);
				indexHash = hashIndices(mesh.indices);
				sortedExtents(mesh.vertices, extents);
				if (definition->ready && definition->vertexCount == mesh.vertices.size() && definition->indexCount == mesh.indices.size()
					&& definition->indexHash == indexHash && sameExtents(extents, definition->extents)
					&& (!computeEdges || definition->hasFeatureEdges))
				{
					std::vector<Vertex> remapped(mesh.vertices.size());
					for (size_t i = 0; i < mesh.vertices.size(); ++i)
						remapped[definition->remap[i]] = mesh.vertices[i];
					mesh.vertices = std::move(remapped);
					if (!mesh.sourceMeshIds.empty() && mesh.sourceMeshIds.size() == mesh.vertices.size())
					{
						std::vector<quint64> remappedIds(mesh.vertices.size(), 0);
						for (size_t i = 0; i < mesh.vertices.size(); ++i)
							remappedIds[definition->remap[i]] = mesh.sourceMeshIds[i];
						mesh.sourceMeshIds = std::move(remappedIds);
					}
					mesh.indices = definition->indices;
					mesh.preparedLod1Indices = definition->lod1;
					mesh.geometryPrepared = true;
					if (computeEdges)
					{
						mesh.preparedFeatureEdges = definition->featureEdges;
						mesh.featureEdgesPrepared = true;
					}
					++cache.hits;
					return;
				}
			}
			std::vector<unsigned int> lod1, remap;
			if (SceneMesh::optimizeGeometry(mesh.vertices, mesh.indices, true, lod1, remap))
			{
				const size_t vertexCount = mesh.vertices.size();
				if (!mesh.sourceMeshIds.empty() && mesh.sourceMeshIds.size() == vertexCount)
				{
					std::vector<quint64> remappedIds(vertexCount, 0);
					for (size_t i = 0; i < vertexCount; ++i)
						remappedIds[remap[i]] = mesh.sourceMeshIds[i];
					mesh.sourceMeshIds = std::move(remappedIds);
				}
				mesh.preparedLod1Indices = std::move(lod1);
				mesh.geometryPrepared = true;
			}
			// Too small to optimise: the constructor leaves such arrays alone too, so they are final already.
			if (hasOccFaces)
			{
				// Cylindrical and conical faces only, in the original triangle order, exactly as the builder expanded them.
				std::vector<int> srcTriangleIndices, srcFaceIndices;
				const std::vector<int>& faceBounds = mesh.precomputedOccFaceTriangleBounds;
				for (size_t f = 0; f + 1 < faceBounds.size(); ++f)
				{
					if (f >= mesh.precomputedOccFaceAxes.size() || (!mesh.precomputedOccFaceAxes[f].isCylinder && !mesh.precomputedOccFaceAxes[f].isCone))
						continue;
					for (int t = faceBounds[f]; t < faceBounds[f + 1]; ++t)
					{
						srcTriangleIndices.push_back(t);
						srcFaceIndices.push_back(static_cast<int>(f));
					}
				}
				if (!srcTriangleIndices.empty())
					SceneMesh::remapOccFaceTriangleIndicesFromArrays(occSourcePositions, occSourceIndices, srcTriangleIndices, srcFaceIndices,
						mesh.vertices, mesh.indices, mesh.preparedOccTriangleIndices, mesh.preparedOccFaceIndices);
				mesh.occFaceRemapPrepared = true;
			}
			if (computeEdges)
			{
				mesh.preparedFeatureEdges = SceneMesh::computeFeatureEdges(mesh.vertices, mesh.indices, 15.0f);
				mesh.featureEdgesPrepared = true;
			}
			if (definition && mesh.geometryPrepared && !definition->ready)
			{
				// Remember this occurrence's result for the repeats (the lock is still held, so waiting repeats see it complete).
				definition->indexHash = indexHash;
				definition->vertexCount = mesh.vertices.size();
				definition->indexCount = mesh.indices.size();
				std::copy(extents, extents + 3, definition->extents);
				definition->remap = std::move(remap);
				definition->indices = mesh.indices;
				definition->lod1 = mesh.preparedLod1Indices;
				definition->hasFeatureEdges = mesh.featureEdgesPrepared;
				if (mesh.featureEdgesPrepared)
					definition->featureEdges = mesh.preparedFeatureEdges;
				definition->ready = true;
				++cache.misses;
			}
		}
		catch (...)
		{
			// optimizeGeometry() leaves the arrays untouched when it throws; the constructor then does this mesh itself.
		}
	}
}

void AssImpModelLoader::optimizeBatch(std::vector<AssImpMeshData>& batch)
{
	if (batch.empty())
		return;
	// Largest meshes first, so the pool is not left waiting on one big mesh that started last.
	std::vector<size_t> order(batch.size());
	for (size_t i = 0; i < order.size(); ++i)
		order[i] = i;
	std::sort(order.begin(), order.end(), [&batch](size_t a, size_t b) { return batch[a].indices.size() > batch[b].indices.size(); });

	// Read once here (QSettings), not per mesh on the pool threads.
	const bool computeEdges = SceneMesh::featureEdgesEnabledInSettings();
	DefinitionPrepCache& cache = *_definitionPrep;
	const size_t hardware = std::max<size_t>(1, std::thread::hardware_concurrency());
	// One core is left to the GUI thread (it is uploading the previous batch's meshes meanwhile).
	const size_t workers = std::min(order.size(), hardware > 1 ? hardware - 1 : size_t(1));
	std::atomic<size_t> next{ 0 };
	auto run = [&]()
	{
		for (;;)
		{
			const size_t slot = next.fetch_add(1);
			if (slot >= order.size())
				break;
			optimizeMeshData(batch[order[slot]], computeEdges, cache);
		}
	};
	if (workers <= 1)
	{
		run();
		return;
	}
	std::vector<std::thread> threads;
	threads.reserve(workers - 1);
	for (size_t t = 1; t < workers; ++t)
		threads.emplace_back(run);
	run();
	for (std::thread& thread : threads)
		thread.join();
}

void AssImpModelLoader::publishBatch(AssImpMeshDataBatch&& batch)
{
	size_t queued = 0;
	int waitedMs = 0;
	{
		std::unique_lock<std::mutex> lock(_batchMutex);
		// Bounded: the viewer creates meshes for earlier batches on the GUI thread while this thread converts the next one.
		// Cancelling releases the wait; the batch is then dropped, as the import is being abandoned.
		QElapsedTimer waited;
		waited.start();
		while (_readyBatches.size() >= kMaxQueuedBatches)
		{
			if (_loadingCancelled || MainWindow::isFileLoadCancelRequested())
				return;
			_batchSpace.wait_for(lock, std::chrono::milliseconds(50));
		}
		waitedMs = int(waited.elapsed());
		_readyBatches.push_back(std::move(batch));
		queued = _readyBatches.size();
	}
	ImportDiagnostics::checkpoint("worker.batch-published", waitedMs, queued, 0);
	emit meshBatchAvailable();
}

void AssImpModelLoader::submitBatch(AssImpMeshDataBatch&& batch)
{
	std::unique_lock<std::mutex> lock(_prepMutex);
	if (!_prepThread.joinable())
		_prepThread = std::thread([this] { prepareLoop(); });
	while (_prepQueue.size() >= kMaxPrepBatches)
	{
		if (_loadingCancelled || MainWindow::isFileLoadCancelRequested())
			return;
		_prepIdle.wait_for(lock, std::chrono::milliseconds(50));
	}
	_prepQueue.push_back(std::move(batch));
	_prepWake.notify_one();
}

void AssImpModelLoader::prepareLoop()
{
	for (;;)
	{
		AssImpMeshDataBatch batch;
		{
			std::unique_lock<std::mutex> lock(_prepMutex);
			_prepWake.wait(lock, [this] { return _prepStop || !_prepQueue.empty(); });
			if (_prepQueue.empty())
				return; // stop requested and nothing left
			batch = std::move(_prepQueue.front());
			_prepQueue.pop_front();
			_prepBusy = true;
		}
		_prepIdle.notify_all(); // room for the conversion thread
		try
		{
			if (!(_loadingCancelled || MainWindow::isFileLoadCancelRequested()))
			{
				optimizeBatch(batch);
				ImportDiagnostics::checkpoint("worker.batch-optimized", -1, batch.size(), 0);
				publishBatch(std::move(batch));
			}
		}
		catch (...)
		{
			_loadingCancelled = true;
			_errorMessage = "Model loading failed while preparing meshes (out of memory).";
		}
		{
			std::lock_guard<std::mutex> lock(_prepMutex);
			_prepBusy = false;
		}
		_prepIdle.notify_all();
	}
}

void AssImpModelLoader::flushBatches()
{
	std::unique_lock<std::mutex> lock(_prepMutex);
	if (!_prepThread.joinable())
		return;
	_prepIdle.wait(lock, [this] { return _prepQueue.empty() && !_prepBusy; });
	_prepStop = true;
	_prepWake.notify_all();
	lock.unlock();
	_prepThread.join();
	lock.lock();
	_prepStop = false;
}

bool AssImpModelLoader::takeReadyBatch(AssImpMeshDataBatch& out)
{
	std::lock_guard<std::mutex> lock(_batchMutex);
	if (_readyBatches.empty())
		return false;
	out = std::move(_readyBatches.front());
	_readyBatches.pop_front();
	_batchSpace.notify_all();
	return true;
}

BRepToAssimpConverter& AssImpModelLoader::brep()
{
	if (!_brep)
		_brep = std::make_unique<BRepToAssimpConverter>();
	return *_brep;
}

AssImpModelLoader::~AssImpModelLoader()
{
	flushBatches();
	disconnect(_progHandler, SIGNAL(fileReadProcessed(float)), this, SLOT(processFileReadProgress(float)));
	//delete _progHandler; // causes crash
	_progHandler = nullptr;
}

void AssImpModelLoader::setImageTextureUploader(MaterialProcessor::ImageTextureUploadFn uploader)
{
	_materialProcessor.setImageTextureUploader(std::move(uploader));
}

void AssImpModelLoader::setKtx2TextureUploader(MaterialProcessor::Ktx2TextureUploadFn uploader)
{
	_materialProcessor.setKtx2TextureUploader(std::move(uploader));
}

void AssImpModelLoader::processFileReadProgress(float percentage)
{
	emit fileReadProcessed(percentage);
}

void AssImpModelLoader::cancelLoading()
{
	_loadingCancelled = true;
}

/*  Functions   */
// Loads a model with supported ASSIMP extensions from file and stores the resulting meshes in the meshes vector.
void AssImpModelLoader::loadModel(string path, const bool& progressiveLoading)
	try
{	
	QElapsedTimer workerClock;
	workerClock.start();
	auto workerLap = [&workerClock](const char* what) {
		Logger::instance().info(QStringLiteral("[WorkerPhases] %1 at %2 ms").arg(QLatin1String(what)).arg(workerClock.elapsed()),
			QStringLiteral("Performance"));
	};
	_importStage = "worker.initialize";
	_importSceneIndex = -1;
	ImportDiagnostics::checkpoint(_importStage);
	_progressiveLoading = progressiveLoading;
	_loadingCancelled = false;
	_errorMessage.clear();
	_path = std::string(path);
	_meshes.clear();
	_currentBatch.clear();
	_totalNodeCount = 0;
	_processedNodeCount = 0;
	_processedMeshCount = 0;
	_progressCountersReported = false;
	_preservesNodeTransforms = false;
	_totalMeshOccurrences = 0;
	_threeDXml = {};
	_jt = {};
	_usd = {};
	_xtWarnings.clear();
	_declaredLengthUnit = LengthUnit::Unknown;

	_materialProcessor.clearGLBCaches();
	_materialProcessor.clearLoadedTextures();

	_importer.FreeScene(); // Free any previously loaded scene
	_xcafScene.reset();
	_scene = nullptr; // Reset scene pointer
		
	QFileInfo fi(path.c_str());

#ifdef __DEBUG__
	std::cout << "\n--------------------------------------------------" << std::endl;
	std::cout << "Starting to load model: " << path.c_str() << std::endl;
	std::cout << "File size: " << fi.size() / 1024.0f << " KB" << std::endl;
#endif

	// Check if the file is a supported XCAF document type
	std::unique_ptr<IXCAFDocProcessor> processor = XCAFDocProcessorFactory::createProcessor(fi.suffix().toLower().toStdString(), brep());
	if (processor)
	{
		_xcafScene.reset(processor->processFile(path));
		_scene = _xcafScene.get();
	}
	else if (fi.suffix().compare("3dxml", Qt::CaseInsensitive) == 0)
	{
		try {
			ThreeDXml::Options options;
			// MODELVIEWER_3DXML_STRICT=1 restores all-or-nothing: an unreadable representation fails the import.
			// The Settings dialog (Import Export tab, 3DXML Importer group) sets the defaults; the environment variables override them.
			options.strict = QSettings().value(QStringLiteral("threeDxmlStrict"), false).toBool()
				|| qEnvironmentVariableIntValue("MODELVIEWER_3DXML_STRICT") != 0;
			{ const int threads = QSettings().value(QStringLiteral("threeDxmlThreads"), 0).toInt(); if (threads >= 0) options.threads = unsigned(threads); }
			{ bool ok = false; const int threads = qEnvironmentVariableIntValue("MODELVIEWER_3DXML_THREADS", &ok); if (ok && threads >= 0) options.threads = unsigned(threads); }
			options.cancelled = [this] { return _loadingCancelled || MainWindow::isFileLoadCancelRequested(); };
			options.progress = [this, &fi, building = false](const QString& stage, int done, int total) mutable {
				// Bar bands: structure 0-5 %, representations 5-85 %, scene build 85-99 %, done 100 %.
				// A report with a total is a representation (done of total); one without is a per-mille position of the whole import.
				if (total > 0) {
					emit fileReadProcessed(0.05f + 0.80f * float(done) / total);
					MainWindow::showStatusMessage(QObject::tr("Reading representation %1 of %2: %3").arg(done + 1).arg(total).arg(fi.fileName()));
				}
				else {
					emit fileReadProcessed(done / 1000.0f);
					if (!building && stage == QLatin1String("Building")) {
						building = true;
						MainWindow::showStatusMessage(QObject::tr("Building the 3DXML scene: %1").arg(fi.fileName()));
					}
				}
			};
			MainWindow::showStatusMessage(QObject::tr("Reading the 3DXML structure: %1").arg(fi.fileName()));
			_threeDXml = ThreeDXml::Importer::read(fi.absoluteFilePath(), options);
			_scene = _threeDXml.scene.get();
			// The file's own edge polylines take the B-Rep edge path (edge/wireframe display modes). Stale entries from
			// an earlier load must go first: mesh pointers can be reused.
			brep().clearEdgeCache();
			for (auto edge = _threeDXml.meshEdges.cbegin(); edge != _threeDXml.meshEdges.cend(); ++edge)
				brep().registerPrecomputedEdges(edge.key(), edge.value()->segments, edge.value()->bounds);
			for (const QString& warning : _threeDXml.warnings) qWarning().noquote() << warning;
		} catch (const std::exception& e) {
			_errorMessage = QString::fromUtf8(e.what());
			if (_loadingCancelled || MainWindow::isFileLoadCancelRequested()) {
				_loadingCancelled = true; _errorMessage = "Model loading cancelled by user."; emit loadingCancelled();
			}
			emit loadingFinished(false, nullptr);
			return;
		}
	}
	else if (fi.suffix().compare("usd", Qt::CaseInsensitive) == 0 || fi.suffix().compare("usda", Qt::CaseInsensitive) == 0
		|| fi.suffix().compare("usdc", Qt::CaseInsensitive) == 0 || fi.suffix().compare("usdz", Qt::CaseInsensitive) == 0)
	{
		// OpenUSD reads the composed stage (references, payloads, variants, instances). Geometry is not rotated: the up axis goes
		// to the camera through the scene metadata, and metersPerUnit becomes the file's declared unit.
		try {
			UsdImport::Options options;
			{ const int cap = QSettings().value(QStringLiteral("usdMaxVariantMeshes"), 4000).toInt(); if (cap > 0) options.maxVariantMeshes = size_t(cap); }
			options.cancelled = [this] { return _loadingCancelled || MainWindow::isFileLoadCancelRequested(); };
			options.progress = [this](int permille) { emit fileReadProcessed(permille / 1000.0f); };
			MainWindow::showStatusMessage(QObject::tr("Reading the USD file: %1").arg(fi.fileName()));
			_importStage = "worker.usd-read";
			ImportDiagnostics::checkpoint(_importStage);
			_usd = UsdImport::Importer::read(fi.absoluteFilePath().toUtf8().toStdString(), options);
			_scene = _usd.scene.get();
			const double metersPerUnit = _usd.metersPerUnit;
			const auto closeTo = [metersPerUnit](double unit) { return std::fabs(metersPerUnit - unit) <= unit * 1e-6; };
			if (closeTo(0.001)) _declaredLengthUnit = LengthUnit::Millimeter;
			else if (closeTo(0.01)) _declaredLengthUnit = LengthUnit::Centimeter;
			else if (closeTo(1.0)) _declaredLengthUnit = LengthUnit::Meter;
			else if (closeTo(0.0254)) _declaredLengthUnit = LengthUnit::Inch;
			else if (closeTo(0.3048)) _declaredLengthUnit = LengthUnit::Foot;
			else
			{
				// A unit the viewer has no name for: carry it as a scale on the root node and declare metres.
				aiMatrix4x4 scale;
				aiMatrix4x4::Scaling(aiVector3D(float(metersPerUnit), float(metersPerUnit), float(metersPerUnit)), scale);
				_scene->mRootNode->mTransformation = scale * _scene->mRootNode->mTransformation;
				_declaredLengthUnit = LengthUnit::Meter;
				_usd.warnings.push_back("USD note: metersPerUnit " + std::to_string(metersPerUnit) + " is not one of the viewer's units; the scene was scaled to metres.");
			}
			// Material variant sets (V1): the same structure KHR_materials_variants and the JT level variants use. The prebuilt variant
			// materials and the scene-graph registration are the ones the glTF path uses.
			_variantData = GltfVariantData();
			if (!_usd.variantNames.empty())
			{
				_variantData.sourceFile = QString::fromStdString(_path);
				for (const std::string& name : _usd.variantNames)
					_variantData.variantNames.append(QString::fromStdString(name));
				for (const auto& mesh : _usd.variantMaterialsByMesh)
					for (const auto& material : mesh.second)
					{
						GltfVariantMapping mapping;
						mapping.materialIndex = static_cast<int>(material.first);
						for (const int variant : material.second)
							mapping.variantIndices.append(variant);
						_variantData.meshVariantMappings[static_cast<int>(mesh.first)].append(mapping);
					}
				// Variant sets and the meshes a variant hides or shows (V2a). One set alone is the flat list the panel always showed.
				if (_usd.variantSets.size() > 1 || !_usd.variantHiddenMeshes.empty() || !_usd.variantShownMeshes.empty())
					for (const auto& set : _usd.variantSets)
						_variantData.sets.append({ QString::fromStdString(set.label), set.first, set.count, set.selected >= 0 ? set.first + set.selected : -1 });
				for (const auto& entry : _usd.variantHiddenMeshes)
					for (const unsigned mesh : entry.second)
						_variantData.hiddenMeshes[entry.first].append(static_cast<int>(mesh));
				for (const auto& entry : _usd.variantShownMeshes)
					for (const unsigned mesh : entry.second)
						_variantData.shownMeshes[entry.first].append(static_cast<int>(mesh));
			}
			for (const std::string& warning : _usd.warnings) qWarning().noquote() << QString::fromStdString(warning);
		} catch (const std::exception& e) {
			_errorMessage = QString::fromUtf8(e.what());
			if (_loadingCancelled || MainWindow::isFileLoadCancelRequested()) {
				_loadingCancelled = true; _errorMessage = "Model loading cancelled by user."; emit loadingCancelled();
			}
			emit loadingFinished(false, nullptr);
			return;
		}
	}
	else if (fi.suffix().compare("ipt", Qt::CaseInsensitive) == 0)
	{
		try {
			const auto cancelled = [this] { return _loadingCancelled || MainWindow::isFileLoadCancelRequested(); };
			_importStage = "worker.inventor-read";
			ImportDiagnostics::checkpoint(_importStage);
			Inventor::PartAppearance appearance;
			// By default a body that cannot be built is skipped and shown in the tree with the reason; the strict
			// setting (or MODELVIEWER_INVENTOR_STRICT=1) restores all-or-nothing. If no body can be built the
			// first error is thrown either way.
			const bool strict = QSettings().value(QStringLiteral("inventorStrict"), false).toBool()
				|| qEnvironmentVariableIntValue("MODELVIEWER_INVENTOR_STRICT") != 0;
			// The progress bar covers the whole read: the saved bodies take the first 70 % (of a large part's time), the
			// pre-tessellation of the shapes the next 20 %, and the conversion into the scene the rest.
			constexpr float ReadShare = 0.70f, TessellateShare = 0.20f;
			auto outcomes = Inventor::readPartBodies(fi.absoluteFilePath(), cancelled, &appearance, strict,
				[this](double fraction) { emit fileReadProcessed(static_cast<float>(fraction) * ReadShare); },
				[&fi](const QString& stage) { MainWindow::showStatusMessage(stage + QStringLiteral(": ") + fi.fileName()); });
			emit fileReadProcessed(ReadShare);
			// Test hook: MODELVIEWER_INVENTOR_SIMULATE_FAILED_BODY=n makes the n-th (1-based) body of a part with several
			// bodies count as unbuildable, to exercise the error item in the model tree. Has no effect when unset.
			{
				bool ok = false;
				const int simulated = qEnvironmentVariableIntValue("MODELVIEWER_INVENTOR_SIMULATE_FAILED_BODY", &ok);
				if (ok && outcomes.size() > 1 && simulated >= 1 && static_cast<std::size_t>(simulated) <= outcomes.size()) {
					outcomes[simulated - 1].solid = TopoDS_Solid();
					outcomes[simulated - 1].error = QStringLiteral("Simulated failure for testing (MODELVIEWER_INVENTOR_SIMULATE_FAILED_BODY).");
				}
			}
			brep().clearColorCache();
			_importStage = "worker.inventor-tessellate";
			ImportDiagnostics::checkpoint(_importStage);
			const QString baseName = fi.completeBaseName();
			std::vector<TopoDS_Shape> solids; // solids, plus incomplete surfaces (see incompleteParts)
			std::vector<QString> solidNames;
			std::vector<int> solidRecords;  // the saved body record of each entry of solids
			std::vector<int> failedRecords; // the saved body record of each entry of failedBodies
			std::vector<std::pair<QString, QString>> failedBodies; // display name, reason
			std::vector<std::pair<std::size_t, QString>> incompleteParts; // index in solids, what is missing
			std::size_t openSurfaces = 0; // sheet bodies: open surfaces without volume
			std::map<int, std::size_t> outcomesOfRecord;
			for (const auto& outcome : outcomes)
				++outcomesOfRecord[outcome.bodyRecord];
			for (std::size_t i = 0; i < outcomes.size(); ++i) {
				// A body the model browser names, alone in its record, is shown under that name.
				const QString name = outcomes.size() == 1 ? baseName
					: (!outcomes[i].bodyName.isEmpty() && outcomesOfRecord[outcomes[i].bodyRecord] == 1)
						? outcomes[i].bodyName
						: QStringLiteral("%1 Body %2").arg(baseName).arg(i + 1);
				if (!outcomes[i].solid.IsNull()) {
					solids.push_back(outcomes[i].solid);
					solidNames.push_back(name);
					solidRecords.push_back(outcomes[i].bodyRecord);
				} else if (!outcomes[i].incompleteShape.IsNull()) {
					if (outcomes[i].isSurface) {
						// A sheet body: every face built, the faces just do not enclose a volume. Shown like any part.
						++openSurfaces;
					} else {
						// Faces that could be built but not closed into a solid: shown, marked with a warning.
						incompleteParts.emplace_back(solids.size(), outcomes[i].error);
					}
					solids.push_back(outcomes[i].incompleteShape);
					solidNames.push_back(name);
					solidRecords.push_back(outcomes[i].bodyRecord);
				} else {
					failedBodies.emplace_back(name, outcomes[i].error);
					failedRecords.push_back(outcomes[i].bodyRecord);
				}
			}
			std::vector<ShapeWithNameAndTrsf> parts;
			parts.reserve(solids.size());
			const Quantity_Color color(0.7, 0.7, 0.7, Quantity_TOC_RGB);
			// A part with several bodies has no single appearance; the colour the file gives the part is the default of
			// every face that has no colour of its own.
			const bool singleBody = outcomes.size() == 1;
			const Quantity_Color partColor = !singleBody && appearance.body ? *appearance.body : color;
			std::vector<double> faceWeights(solids.size(), 1.0);
			double totalWeight = 0.0;
			for (std::size_t i = 0; i < solids.size(); ++i) {
				double faceCount = 0.0;
				for (TopExp_Explorer faces(solids[i], TopAbs_FACE); faces.More(); faces.Next())
					faceCount += 1.0;
				faceWeights[i] = std::max(1.0, faceCount);
				totalWeight += faceWeights[i];
			}
			double doneWeight = 0.0;
			for (std::size_t i = 0; i < solids.size(); ++i) {
				if (cancelled())
					throw std::runtime_error("Inventor import cancelled");
				MainWindow::showStatusMessage(QObject::tr("Tessellating body %1 of %2: %3").arg(i + 1).arg(solids.size()).arg(fi.fileName()));
				BRepToAssimpConverter::preTessellate(solids[i]);
				parts.emplace_back(solids[i], solidNames[i].toStdString(), TopLoc_Location(), partColor);
				doneWeight += faceWeights[i];
				emit fileReadProcessed(ReadShare + TessellateShare * static_cast<float>(doneWeight / totalWeight));
			}
			if (cancelled())
				throw std::runtime_error("Inventor import cancelled");
			MainWindow::showStatusMessage(QObject::tr("Converting to the scene: %1").arg(fi.fileName()));
			if (singleBody && (appearance.body || !appearance.faces.empty())) {
				Handle(TDocStd_Document) document = new TDocStd_Document("BinOcaf");
				const auto shapeTool = XCAFDoc_DocumentTool::ShapeTool(document->Main());
				const auto colorTool = XCAFDoc_DocumentTool::ColorTool(document->Main());
				const auto label = shapeTool->AddShape(solids.front(), false);
				// Keep one model-tree node for the solid, with face colors on XCAF sublabels.
				TDataStd_Name::Set(label, TCollection_ExtendedString(baseName.toStdU16String().c_str()));
				colorTool->SetColor(label, appearance.body.value_or(color), XCAFDoc_ColorSurf);
				for (const auto& [face, faceColor] : appearance.faces) {
					const auto faceLabel = shapeTool->AddSubShape(label, face);
					if (!faceLabel.IsNull())
						colorTool->SetColor(faceLabel, faceColor, XCAFDoc_ColorSurf);
				}
				int meshIndex = 0;
				_xcafScene.reset(brep().convert(solids.front(), colorTool, shapeTool, label, label,
					meshIndex, baseName.toStdString()));
				if (_xcafScene && _xcafScene->mRootNode) {
					auto root = std::make_unique<aiNode>("Root");
					root->mChildren = new aiNode*[1]{_xcafScene->mRootNode};
					root->mNumChildren = 1;
					_xcafScene->mRootNode->mParent = root.get();
					_xcafScene->mRootNode = root.release();
				}
			} else {
				if (!appearance.faces.empty()) {
					// The saved colour of each face of a part with several bodies: one mesh per body with vertex colours.
					BRepToAssimpConverter::StepColorMap overrides;
					overrides.reserve(appearance.faces.size());
					for (const auto& [face, faceColor] : appearance.faces)
						overrides.emplace(face, faceColor);
					brep().setFaceColourOverrides(std::move(overrides));
				}
				// The part reader and the pre-tessellation used the bar up to 90 %; the converter fills the rest.
				_xcafScene.reset(brep().convert(parts, false, nullptr, 90, 99));
				brep().setFaceColourOverrides({});
			}
			if (!_xcafScene || !_xcafScene->mRootNode || _xcafScene->mNumMeshes == 0 ||
				_xcafScene->mRootNode->mNumChildren != solids.size())
				throw std::runtime_error("Inventor part did not produce display geometry for every body");
			if (openSurfaces != 0)
				_xtWarnings.append(QStringLiteral("%1 of %2 bodies are open surfaces (sheet bodies) and have no volume.")
					.arg(openSurfaces).arg(outcomes.size()));
			for (const auto& [partIndex, what] : incompleteParts) {
				// The part is shown but has no volume: record a warning on its node (the tree marks it and shows the reason).
				aiNode* partNode = _xcafScene->mRootNode->mChildren[partIndex];
				if (!partNode->mMetaData) {
					partNode->mMetaData = aiMetadata::Alloc(2);
					partNode->mMetaData->Set(0, "ModelViewer.ImportIssue.Severity", aiString("warning"));
					partNode->mMetaData->Set(1, "ModelViewer.ImportIssue.Message", aiString(what.toStdString()));
				}
				_xtWarnings.append(QStringLiteral("%1 is incomplete: %2").arg(QString::fromStdString(partNode->mName.C_Str()), what));
			}
			if (!failedBodies.empty()) {
				// One empty node per body that could not be built. It carries the reason as node metadata, which
				// the scene graph turns into an import issue: the tree shows the node with an error symbol.
				aiNode* sceneRoot = _xcafScene->mRootNode;
				const unsigned oldCount = sceneRoot->mNumChildren;
				aiNode** children = new aiNode*[oldCount + failedBodies.size()];
				for (unsigned i = 0; i < oldCount; ++i)
					children[i] = sceneRoot->mChildren[i];
				for (std::size_t i = 0; i < failedBodies.size(); ++i) {
					aiNode* placeholder = new aiNode(failedBodies[i].first.toStdString());
					placeholder->mParent = sceneRoot;
					placeholder->mMetaData = aiMetadata::Alloc(2);
					placeholder->mMetaData->Set(0, "ModelViewer.ImportIssue.Severity", aiString("error"));
					placeholder->mMetaData->Set(1, "ModelViewer.ImportIssue.Message",
						aiString(failedBodies[i].second.toStdString()));
					children[oldCount + i] = placeholder;
					_xtWarnings.append(QStringLiteral("%1 could not be loaded and is shown as an error node: %2")
						.arg(failedBodies[i].first, failedBodies[i].second));
				}
				delete[] sceneRoot->mChildren;
				sceneRoot->mChildren = children;
				sceneRoot->mNumChildren = oldCount + static_cast<unsigned>(failedBodies.size());
			}
			// A part with several saved bodies keeps them as nodes, as the model browser shows them: the solid body holding its
			// parts, and a derived-surface feature holding its surface body. The meshes and their issue marks are unchanged;
			// they are only moved under named nodes. Without names the groups are numbered, and a part with one saved body
			// stays flat.
			if (outcomesOfRecord.size() > 1) {
				aiNode* sceneRoot = _xcafScene->mRootNode;
				std::map<int, std::vector<aiNode*>> membersOfRecord;
				for (unsigned i = 0; i < sceneRoot->mNumChildren; ++i) {
					const int record = i < solidRecords.size() ? solidRecords[i] : failedRecords[i - solidRecords.size()];
					membersOfRecord[record].push_back(sceneRoot->mChildren[i]);
				}
				std::vector<aiNode*> topLevel;
				for (auto& [record, members] : membersOfRecord) {
					QString bodyName, featureName;
					for (const auto& outcome : outcomes) {
						if (outcome.bodyRecord == record) {
							bodyName = outcome.bodyName;
							featureName = outcome.featureName;
							break;
						}
					}
					aiNode* top = nullptr; // the node that goes under the root for this record
					if (members.size() == 1) {
						top = members.front(); // already named after the body when the browser names it
					} else {
						const QString groupName = !bodyName.isEmpty() ? bodyName
							: QStringLiteral("%1 (body %2)").arg(baseName).arg(record + 1);
						top = new aiNode(groupName.toStdString());
						top->mNumChildren = static_cast<unsigned>(members.size());
						top->mChildren = new aiNode*[members.size()];
						for (std::size_t m = 0; m < members.size(); ++m) {
							top->mChildren[m] = members[m];
							members[m]->mParent = top;
						}
					}
					if (!featureName.isEmpty()) {
						aiNode* feature = new aiNode(featureName.toStdString());
						feature->mNumChildren = 1;
						feature->mChildren = new aiNode*[1]{top};
						top->mParent = feature;
						top = feature;
					}
					top->mParent = sceneRoot;
					topLevel.push_back(top);
				}
				delete[] sceneRoot->mChildren;
				sceneRoot->mNumChildren = static_cast<unsigned>(topLevel.size());
				sceneRoot->mChildren = new aiNode*[topLevel.size()];
				std::copy(topLevel.begin(), topLevel.end(), sceneRoot->mChildren);
			}
			_scene = _xcafScene.get();
			_declaredLengthUnit = LengthUnit::Millimeter;
			_importStage = "worker.inventor-read-complete";
			ImportDiagnostics::checkpoint(_importStage, -1, _scene->mNumMeshes, 0);
		} catch (const std::exception& e) {
			_errorMessage = QString::fromUtf8(e.what());
			if (_loadingCancelled || MainWindow::isFileLoadCancelRequested()) {
				_loadingCancelled = true;
				_errorMessage = "Model loading cancelled by user.";
				emit loadingCancelled();
			}
			emit loadingFinished(false, nullptr);
			return;
		}
	}
	else if (fi.suffix().compare("iam", Qt::CaseInsensitive) == 0)
	{
		try {
			const auto cancelled = [this] { return _loadingCancelled || MainWindow::isFileLoadCancelRequested(); };
			_importStage = "worker.inventor-assembly";
			ImportDiagnostics::checkpoint(_importStage);
			brep().clearColorCache();
			Inventor::AssemblySceneOptions options;
			options.cancelled = cancelled;
			options.progress = [this](const QString& stage, double fraction) {
				if (!stage.isEmpty())
					MainWindow::showStatusMessage(stage);
				if (fraction >= 0.0)
					emit fileReadProcessed(static_cast<float>(fraction));
			};
			// The same strict setting as for parts: a component that cannot be loaded fails the import instead of being shown
			// as an error item in the tree.
			options.strict = QSettings().value(QStringLiteral("inventorStrict"), false).toBool()
				|| qEnvironmentVariableIntValue("MODELVIEWER_INVENTOR_STRICT") != 0;
			options.converter = &brep();
			Inventor::AssemblySceneResult built = Inventor::buildAssemblyScene(fi.absoluteFilePath(), options);
			_xcafScene = std::move(built.scene);
			_scene = _xcafScene.get();
			_declaredLengthUnit = LengthUnit::Millimeter;
			for (const QString& warning : built.warnings) qWarning().noquote() << warning;
			_xtWarnings = built.warnings;
			_importStage = "worker.inventor-assembly-complete";
			ImportDiagnostics::checkpoint(_importStage, -1, _scene->mNumMeshes, 0);
		} catch (const std::exception& e) {
			_errorMessage = QString::fromUtf8(e.what());
			if (_loadingCancelled || MainWindow::isFileLoadCancelRequested()) {
				_loadingCancelled = true;
				_errorMessage = "Model loading cancelled by user.";
				emit loadingCancelled();
			}
			emit loadingFinished(false, nullptr);
			return;
		}
	}
	else if (fi.suffix().compare("x_t", Qt::CaseInsensitive) == 0 || fi.suffix().compare("xmt_txt", Qt::CaseInsensitive) == 0)
	{
		try {
			brep().clearColorCache();
			Xt::SceneImportOptions options;
			options.cancelled = [this] { return _loadingCancelled || MainWindow::isFileLoadCancelRequested(); };
			// The callback also runs on the meshing worker threads, so the remembered stage text is guarded.
			QString lastStage;
			std::mutex lastStageLock;
			options.progress = [this, &fi, &lastStage, &lastStageLock](const QString& stage, int done, int total) {
				emit fileReadProcessed(total ? float(done) / total : 0.0f);
				// The importer's own (translated) stage text; shown when it changes, not on every step of the same stage.
				bool changed = false;
				{
					std::lock_guard<std::mutex> guard(lastStageLock);
					if (stage != lastStage) {
						lastStage = stage;
						changed = true;
					}
				}
				if (changed)
					MainWindow::showStatusMessage(stage + QStringLiteral(": ") + fi.fileName());
			};
			_importStage = "worker.xt-read";
			ImportDiagnostics::checkpoint(_importStage);
			options.converter = &brep();
			Xt::SceneImportResult imported = Xt::importScene(fi.absoluteFilePath(), options);
			_importStage = "worker.xt-read-complete";
			ImportDiagnostics::checkpoint(_importStage);
			_xcafScene = std::move(imported.scene);
			_scene = _xcafScene.get();
			_declaredLengthUnit = LengthUnit::Millimeter; // the importer scales XT metres to millimetres
			for (const QString& warning : imported.warnings) qWarning().noquote() << warning;
			_xtWarnings = imported.warnings;
		} catch (const std::exception& e) {
			_errorMessage = QString::fromUtf8(e.what());
			if (_loadingCancelled || MainWindow::isFileLoadCancelRequested()) {
				_loadingCancelled = true; _errorMessage = "Model loading cancelled by user."; emit loadingCancelled();
			}
			emit loadingFinished(false, nullptr);
			return;
		}
	}
	else if (fi.suffix().compare("jt", Qt::CaseInsensitive) == 0)
	{
		try {
			Jt::Options options=Jt::Options::fromEnvironment();
			// XT B-Rep segments inside JT files: decode them with the XT reader and mesh them the way an X_T body is meshed, so the
			// part gets smooth normals and B-Rep edges for the wireframe. A shape that is incomplete, fails validation or cannot be
			// meshed is rejected by the JT builder, which then keeps the stored tessellation. Settings > JT Importer, or
			// MODELVIEWER_JT_XT_EXACT=1 / 0 (options.useExactBRep).
			if (options.useExactBRep)
			{
				// The edge and face tables of the previous document are keyed by mesh address; drop them before new meshes can reuse an address.
				brep().clearColorCache();
				options.exactDecoder = [this](const QByteArray& bytes, double metresToJt) -> TopoDS_Shape {
					Xt::BuildOptions build;
					build.lengthScale = metresToJt;
					build.cancelled = [this] { return _loadingCancelled || MainWindow::isFileLoadCancelRequested(); };
					Xt::ImportReport xtReport;
					TopoDS_Shape shape = Xt::shapeFromJtElement(bytes.constData(), size_t(bytes.size()), build, xtReport);
					if (shape.IsNull()) throw std::runtime_error(xtReport.error.empty() ? "XT decode failed" : xtReport.error);
					return shape;
				};
				options.exactMesher = [this](const TopoDS_Shape& shape) {
					return Xt::meshesFromShape(shape, brep(), [this] { return _loadingCancelled || MainWindow::isFileLoadCancelRequested(); });
				};
			}
			options.cancelled = [this] { return _loadingCancelled || MainWindow::isFileLoadCancelRequested(); };
			options.progress = [this, &fi, last = QString()](const QString& stage, int done, int total) mutable {
				emit fileReadProcessed(total ? float(done)/total : 0.0f);
				if (stage != last) {
					last = stage;
					const QString text = stage == QLatin1String("Reading the JT product structure") ? QObject::tr("Reading the JT product structure")
						: stage == QLatin1String("Scanning the JT parts") ? QObject::tr("Scanning the JT parts")
						: stage == QLatin1String("Building JT scene") ? QObject::tr("Building the JT scene")
						: stage == QLatin1String("Finishing the JT scene") ? QObject::tr("Finishing the JT scene") : stage;
					MainWindow::showStatusMessage(text + QStringLiteral(": ") + fi.fileName());
				}
			};
			_importStage = "worker.jt-read";
			ImportDiagnostics::checkpoint(_importStage);
			_jt = Jt::Importer::read(fi.absoluteFilePath(), options);
			_importStage = "worker.jt-read-complete";
			ImportDiagnostics::checkpoint(_importStage);
			_scene = _jt.scene.get();
			if (options.useExactBRep && _scene)
			{
				// Whether the B-Rep edge tables registered while meshing survived to the finished scene (they are keyed by mesh address).
				unsigned withEdges = 0;
				for (unsigned i = 0; i < _scene->mNumMeshes; ++i)
					if (brep().getPrecomputedEdges(_scene->mMeshes[i]))
						++withEdges;
				const bool edgeExtraction = QSettings(QCoreApplication::organizationName(), QCoreApplication::applicationName())
				                                .value("showWireframeCheckBox", true).toBool();
				_jt.notes.append(QStringLiteral("JT exact geometry: %1 of %2 meshes carry B-Rep edges for the wireframe (edge extraction setting: %3).")
				                     .arg(withEdges).arg(_scene->mNumMeshes).arg(edgeExtraction ? QStringLiteral("on") : QStringLiteral("off")));
			}
			_declaredLengthUnit = Jt::declaredLengthUnit(_jt.measurementUnits, _jt.notes);
			// LOD material variants: scene meshes whose loaded alternative's own materials differ from their default material.
			// The prebuilt variant materials and the scene-graph registration are the ones the glTF path uses.
			_variantData = GltfVariantData();
			if (!_jt.variantNames.isEmpty())
			{
				_variantData.sourceFile = QString::fromStdString(_path);
				_variantData.variantNames = _jt.variantNames;
				for (const auto& item : _jt.variantMaterialByMesh)
				{
					GltfVariantMapping mapping;
					mapping.materialIndex = static_cast<int>(item.second);
					mapping.variantIndices.append(0);
					_variantData.meshVariantMappings[static_cast<int>(item.first)].append(mapping);
				}
			}
			for (const QString& warning : _jt.warnings + _jt.notes) qWarning().noquote() << warning;
		} catch (const std::exception& e) {
			_errorMessage = QString::fromUtf8(e.what());
			if (_loadingCancelled || MainWindow::isFileLoadCancelRequested()) {
				_loadingCancelled = true;
				_errorMessage = "Model loading cancelled by user.";
				emit loadingCancelled();
			}
			emit loadingFinished(false, nullptr);
			return;
		}
	}
	else // all Assimp models
	{
		// Read file via ASSIMP
		// For glTF/GLB: normals come from the file spec; don't auto-generate smooth normals
		// so that positions-only meshes keep zero normals and the shader can derive
		// flat face normals via screen-space derivatives (dFdx/dFdy).
		QString qPathCheck = QString::fromStdString(path);
		bool isGltfFile = qPathCheck.endsWith(".gltf", Qt::CaseInsensitive) ||
		                  qPathCheck.endsWith(".glb",  Qt::CaseInsensitive);

		QSettings importSettings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
		const bool wantGenNormals       = importSettings.value("assimpGenNormalsCheckBox", true).toBool();
		const bool wantSmoothNormals    = importSettings.value("assimpSmoothNormalsCheckBox", true).toBool();
		const bool wantCalcTangents     = importSettings.value("assimpCalcTangentsCheckBox", true).toBool();
		const bool wantOptimizeMesh     = importSettings.value("assimpOptimizeMeshCheckBox", true).toBool();
		const bool wantRemoveDuplicates = importSettings.value("assimpRemoveDuplicatesCheckBox", true).toBool();

		unsigned int importFlags = aiProcess_ImproveCacheLocality |
			aiProcess_Triangulate |
			aiProcess_GenUVCoords |
			aiProcess_SortByPType;

		if (wantCalcTangents)
			importFlags |= aiProcess_CalcTangentSpace;
		if (wantOptimizeMesh)
			importFlags |= aiProcess_OptimizeMeshes;
		if (wantRemoveDuplicates)
		{
			// A glTF file's vertices are indexed already, so skipping the join for a model with tiny meshes costs next to
			// nothing, while joining them would collapse their vertices (see smallestGltfMeshDiagonal()).
			const double smallestMesh = isGltfFile ? smallestGltfMeshDiagonal(qPathCheck) : -1.0;
			if (smallestMesh > 0.0 && smallestMesh < kTinyMeshDiagonal)
				qDebug().noquote() << QStringLiteral("[Import] vertex joining skipped: the smallest mesh of this glTF file is only %1 units across")
					.arg(smallestMesh, 0, 'g', 3);
			else
				importFlags |= aiProcess_JoinIdenticalVertices;
		}

		if (!isGltfFile)
		{
			// glTF models have correct normals by design; FixInfacingNormals would flip
			// inward-facing normals on interior geometry (e.g. sky domes) and break them.
			importFlags |= aiProcess_FixInfacingNormals;
			if (wantGenNormals)
			{
				if (wantSmoothNormals)
				{
					_importer.SetPropertyFloat("PP_GSN_MAX_SMOOTHING_ANGLE", 15);
					importFlags |= aiProcess_GenSmoothNormals;
				}
				else
				{
					importFlags |= aiProcess_GenNormals;
				}
			}
		}

		_progHandler->setFileName(QFileInfo(QString::fromStdString(path)).fileName());
		_scene = _importer.ReadFile(path, importFlags);
		workerLap("assimp ReadFile done");
	}

	// Check for errors
	if (!_scene || _scene->mFlags == AI_SCENE_FLAGS_INCOMPLETE || !_scene->mRootNode) // if is Not Zero
	{
		if (_loadingCancelled || MainWindow::isFileLoadCancelRequested())
		{
			_loadingCancelled = true;
			_errorMessage = "Model loading cancelled by user.";
			emit loadingCancelled();
			emit loadingFinished(false, nullptr);
			return;
		}

		_errorMessage = _importer.GetErrorString();
		cout << "ERROR::ASSIMP:: " << _importer.GetErrorString() << endl;
		emit loadingFinished(false, nullptr);
		return;
	}

	// If cancellation arrived during a long importer read, stop before any
	// post-read work (UV prompts, scene analysis, traversal) continues.
	if (_loadingCancelled || MainWindow::isFileLoadCancelRequested())
	{
		_loadingCancelled = true;
		_errorMessage = "Model loading cancelled by user.";
		emit loadingCancelled();
		emit loadingFinished(false, nullptr);
		return;
	}

	// Route every imported aiScene through runtime node/world transforms. Formats
	// with authored aiNode transforms are positioned by model matrices, while
	// identity-transform scenes continue to render from their vertex data as-is.
	QString qPath = QString::fromStdString(path);
	const bool isGltfLike = qPath.endsWith(".gltf", Qt::CaseInsensitive) ||
		qPath.endsWith(".glb", Qt::CaseInsensitive);
	_sceneUpAxis = detectSceneUpAxis(_scene, path);
	emit sceneUpAxisDetected(_sceneUpAxis, _autoOrient);

	// Capture original glTF material indices before deduplication so import,
	// variants, and export continue to share the authored material numbering.
	_meshIndexToOriginalMaterialIndex.clear();
	_aiMatToGltfMat.clear();
	if (isGltfLike)
	{
		// Save the original material indices before they get remapped
		for (unsigned int i = 0; i < _scene->mNumMeshes; ++i)
		{
			_meshIndexToOriginalMaterialIndex[i] = _scene->mMeshes[i]->mMaterialIndex;
		}

		// Update aiScene materials to match glTF structure (deduplicate, fix references)
		// This must happen BEFORE processing nodes so meshes get correct material assignments
		workerLap("before updateAiSceneWithGltfMaterials");
		updateAiSceneWithGltfMaterials(qPath, const_cast<aiScene*>(_scene));
		workerLap("updateAiSceneWithGltfMaterials done");

		// Parse primitive modes for rendering
		parseGltfPrimitiveModes(qPath);
		workerLap("parseGltfPrimitiveModes done");

		// Parse KHR_materials_variants (after material dedup so indices are stable)
		_variantData = GltfVariantData();
		parseGltfVariants(qPath);
		workerLap("parseGltfVariants done");
		_animationData = GltfAnimationData();
		parseSceneAnimations();
		workerLap("parseSceneAnimations done");
		// parseSceneCameras() is deferred until after the import-time scale pass
		// so that findNodeWorldTransform() sees the same scaled root-node matrix
		// that the runtime meshes use.
		_cameraData = GltfCameraData();
	}
	else
	{
		_animationData = GltfAnimationData();
		_cameraData    = GltfCameraData();
		// USD skeleton animations arrive as aiAnimation node channels (one per joint, keyed by the unique joint node names); the
		// generic part of parseSceneAnimations turns them into clips and returns before its glTF-JSON part.
		if (_usd.scene && _usd.scene.get() == _scene && _scene->mNumAnimations > 0)
			parseSceneAnimations();
	}

	_sceneStats = collectSceneMeshInfo(_scene);
	_totalNodeCount = countNodes(_scene->mRootNode);
	_totalMeshOccurrences = countSceneMeshOccurrences(_scene->mRootNode);

	if (_loadingCancelled || MainWindow::isFileLoadCancelRequested())
	{
		_loadingCancelled = true;
		_errorMessage = "Model loading cancelled by user.";
		emit loadingCancelled();
		emit loadingFinished(false, nullptr);
		return;
	}

	// Apply any import-time scale normalization. Orientation compensation now
	// lives in camera space rather than mutating the imported scene graph.
	workerLap("scene stats done");
	applyCoordinateSystemTransformations(path);
	workerLap("applyCoordinateSystemTransformations done");

	// Parse cameras AFTER the scale correction so that findNodeWorldTransform()
	// accumulates the same scaled root-node matrix that mesh vertices occupy.
	parseSceneCameras();

	if (_loadingCancelled || MainWindow::isFileLoadCancelRequested())
	{
		_loadingCancelled = true;
		_errorMessage = "Model loading cancelled by user.";
		emit loadingCancelled();
		emit loadingFinished(false, nullptr);
		return;
	}

	bool modelHasMissingUVs = false;
	for (unsigned int i = 0; i < _scene->mNumMeshes; ++i)
	{
		if (_scene->mMeshes[i]->mTextureCoords[0] == nullptr)
		{
			modelHasMissingUVs = true;
			break;
		}
	}
	
	if (modelHasMissingUVs)
	{								
		if (_loadingCancelled || MainWindow::isFileLoadCancelRequested())
		{
			_loadingCancelled = true;
			_errorMessage = "Model loading cancelled by user.";
			emit loadingCancelled();
			emit loadingFinished(false, nullptr);
			return;
		}

		QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());				
		bool remember = settings.value("RememberUVMethod", false).toBool();
		if (_sceneStats.totalTriangles > 100000 &&
			(_selectedUVMethod == UVMethod::AngleBasedSmartUV || _selectedUVMethod == UVMethod::SmartProject) &&
			remember)
		{
			if (_uvDecisionCallback)
			{
				_selectedUVMethod = _uvDecisionCallback(_sceneStats.totalTriangles, _selectedUVMethod);
			}
			else
			{
				QMessageBox msgBox;
				msgBox.setWindowTitle(tr("Performance Warning!"));
				msgBox.setText(tr("The model contains more than 100000 triangles and the current method of UV generation is \"Smart UV\" which is time consuming.\nDo you want to continue generating the UV?"));
				msgBox.setIcon(QMessageBox::Question);

				// Add custom buttons
				QPushButton* yesButton = msgBox.addButton(QMessageBox::Yes);
				QPushButton* noButton = msgBox.addButton(QMessageBox::No);
				QPushButton* changeSettingsButton = msgBox.addButton(tr("Change Settings"), QMessageBox::ActionRole);

				// Set default button
				msgBox.setDefaultButton(QMessageBox::Yes);

				// Execute and check result
				msgBox.exec();

				if (msgBox.clickedButton() == noButton)
				{				
					qDebug() << "User chose not to generate UVs, using None method.";
					_selectedUVMethod = UVMethod::None;
				}
				else if (msgBox.clickedButton() == changeSettingsButton)
				{				
					_selectedUVMethod = ModelViewer::askUserForUVMethod(qApp->activeWindow()).method;
				}
			}
		}			
	}
	else
	{		
		_selectedUVMethod = UVMethod::None; // No UVs needed, reset to None
	}

	// Retrieve the directory path of the filepath
	this->_texturePath = path.substr(0, path.find_last_of('/'));

	// Set batch size based on number of meshes;
	int batchSize = std::clamp(_sceneStats.meshCount / 10, 5, 100);
	_batchSize = batchSize;

	if (_loadingCancelled || MainWindow::isFileLoadCancelRequested())
	{
		_loadingCancelled = true;
		_errorMessage = "Model loading cancelled by user.";
		emit loadingCancelled();
		emit loadingFinished(false, nullptr);
		return;
	}

	// Process ASSIMP's root node recursively	
	_importStage = "worker.reserve-mesh-store";
	ImportDiagnostics::checkpoint(_importStage, -1, 0, _totalMeshOccurrences);
	if (!_progressiveLoading && _totalMeshOccurrences > 0)
		_meshes.reserve(size_t(_totalMeshOccurrences));
	if (_progressiveLoading)
		_currentBatch.reserve(size_t(_batchSize));
	_gltfHasMorphTargets = -1;
	_importStage = "worker.process-nodes";
	ImportDiagnostics::checkpoint(_importStage, -1, 0, _totalMeshOccurrences);
	// Whatever way processing ends, the preparation stage must be drained and stopped before loadingFinished is emitted.
	struct BatchFlush { AssImpModelLoader* loader; ~BatchFlush() { loader->flushBatches(); loader->_definitionPrep->release(); } } batchFlush{ this };
	workerLap("before processNode");
	this->processNode(0, _scene->mRootNode, _scene, aiMatrix4x4());
	workerLap("processNode done");
	if (!_progressiveLoading && !_loadingCancelled)
	{
		_importStage = "worker.optimize-meshes";
		ImportDiagnostics::checkpoint(_importStage, -1, _meshes.size(), 0);
		optimizeBatch(_meshes);
		workerLap("optimizeBatch done");
		ImportDiagnostics::checkpoint("worker.optimize-meshes-end", -1, _meshes.size(), 0);
			ImportDiagnostics::checkpoint("worker.definition-prep", -1, _definitionPrep->hits.load(), _definitionPrep->misses.load());
	}
	_importStage = "worker.nodes-complete";
	ImportDiagnostics::checkpoint(_importStage, _importSceneIndex, _processedMeshCount, _totalMeshOccurrences);
	if (_scene && ImportDiagnostics::requested())
		ImportDiagnostics::checkpoint("worker.scene-hash", -1, hashImportedScene(*_scene), _scene->mNumMeshes);

	if (_loadingCancelled || MainWindow::isFileLoadCancelRequested())
	{
		flushBatches();
		_loadingCancelled = true;
		_errorMessage = "Model loading cancelled by user.";
		emit loadingFinished(false, _scene);
		return;
	}
	
	// Flush any remaining meshes in batch
	if (!_currentBatch.empty())
	{
		_importStage = "worker.final-batch";
		ImportDiagnostics::checkpoint(_importStage, _importSceneIndex, _processedMeshCount, _totalMeshOccurrences);
		submitBatch(std::move(_currentBatch));
		_currentBatch.clear();
	}
	// Every batch is on its way to the viewer before anything that follows (lights, loadingFinished).
	flushBatches();
	workerLap("flushBatches done");

	// === Parse KHR_lights_punctual extension ===
	GltfLightData parsedLights;
	QString gltfPath = QString::fromStdString(path);

	if (gltfPath.endsWith(".gltf", Qt::CaseInsensitive) || gltfPath.endsWith(".glb", Qt::CaseInsensitive))
	{
		parsedLights = _materialProcessor.parseKHRLightsPunctual(gltfPath);
		workerLap("parseKHRLightsPunctual done");
		if (!parsedLights.isEmpty())
		{
			qDebug() << "AssImpModelLoader: Loaded" << parsedLights.lights.size() << "KHR lights with transforms";
		}
	}

	// Apply the import-time scale correction to each light so it stays
	// consistent with the scaled geometry. Orientation compensation is now
	// handled in camera space, so punctual lights remain in authored space.
	if (!parsedLights.isEmpty() && _autoScale)
	{
		for (auto& entry : parsedLights.lights)
		{
			GPULight& light = entry.gpuLight;

			// Transform position (with translation)
			glm::vec4 transformedPos = _appliedTransform * glm::vec4(light.position, 1.0f);
			light.position = glm::vec3(transformedPos);

			// Transform direction (no translation)
			glm::vec4 transformedDir = _appliedTransform * glm::vec4(light.direction, 0.0f);
			light.direction = glm::normalize(glm::vec3(transformedDir));

			// Scale range by the uniform scale factor
			glm::vec3 scale(
				glm::length(glm::vec3(_appliedTransform[0])),
				glm::length(glm::vec3(_appliedTransform[1])),
				glm::length(glm::vec3(_appliedTransform[2]))
			);
			float avgScale = (scale.x + scale.y + scale.z) / 3.0f;
			light.range *= avgScale;
		}
	}

	// Emit lights for ViewportWidget to handle
	_importStage = "worker.publish-result";
	ImportDiagnostics::checkpoint(_importStage, _importSceneIndex, _processedMeshCount, _totalMeshOccurrences);
	emit lightsLoaded(parsedLights);
	workerLap("emitting loadingFinished");
	emit loadingFinished(true, _scene);
}
catch (const std::bad_alloc&) { failProcessing("Out of memory (std::bad_alloc)"); }
catch (const Standard_Failure& e) { failProcessing(e.GetMessageString()); }
catch (const std::exception& e) { failProcessing(e.what()); }
catch (...) { failProcessing("Unknown C++ exception"); }

void AssImpModelLoader::failProcessing(const char* reason)
{
	ImportDiagnostics::failure(_importStage, reason, _importSceneIndex, _processedMeshCount);
	_currentBatch.clear();
	_meshes.clear();
	_errorMessage = QString("Model processing failed at %1; sceneIndex=%2; processed occurrences=%3: %4")
		.arg(QString::fromLatin1(_importStage))
		.arg(_importSceneIndex)
		.arg(_processedMeshCount)
		.arg(QString::fromUtf8(reason));
	qCritical().noquote() << _errorMessage;
	emit loadingFinished(false, nullptr);
}


// Processes a node in a recursive fashion. Processes each individual mesh located at the node and repeats this process on its children nodes (if any).
void AssImpModelLoader::processNode(int nodeCounter, aiNode* node, const aiScene* scene, const aiMatrix4x4& parentTransform)
{
	if (_loadingCancelled || MainWindow::isFileLoadCancelRequested())
	{
		_loadingCancelled=true;
		emit loadingCancelled();
		return;
	}

	// Compute global transformation matrix for the current node
	aiMatrix4x4 globalTransform = parentTransform * node->mTransformation;
	++_processedNodeCount;

	if (node == scene->mRootNode)
	{
		_nodePath.clear();
		_nodePropertyCache.clear();
		_massAggregateNodes.clear();
		_massAggregatePassDone = false;
	}
	_nodePath.push_back(node);
	struct PathPop
	{
		std::vector<const aiNode*>& path;
		~PathPop() { path.pop_back(); }
	} pathPop{ _nodePath };
	// A node, or one of its ancestors, flagged by its importer as hidden in the file (ImportMetadata::InitiallyHidden).
	bool flaggedHidden = false;
	for (const aiNode* ancestor : _nodePath)
	{
		bool hidden = false;
		if (ancestor->mMetaData && ancestor->mMetaData->Get(ImportMetadata::InitiallyHidden, hidden) && hidden)
		{
			flaggedHidden = true;
			break;
		}
	}
	NodePropertyChainPtr nodeProperties;
	DeclaredMass declaredMass;
	DeclaredMaterial declaredMaterial;
	bool nodePropertiesBuilt = false;

	for (unsigned int i = 0; i < node->mNumMeshes; i++)
	{
		if (_loadingCancelled || MainWindow::isFileLoadCancelRequested())
		{
			_loadingCancelled = true;
			return;
		}
		aiMesh* mesh = scene->mMeshes[node->mMeshes[i]];		
		_importSceneIndex = int(node->mMeshes[i]);
		_importStage = "worker.mesh-convert";
		ImportDiagnostics::checkpoint(_importStage, _importSceneIndex, _processedMeshCount, _totalMeshOccurrences);
		AssImpMeshData myMesh = processMesh(mesh, scene, node->mMeshes[i], scene->mNumMeshes, globalTransform, node->mName.C_Str());
		if (!nodePropertiesBuilt)
		{
			nodeProperties = nodePropertyChain();
			if (nodeProperties)
			{
				declaredMass = NodeProperties::declaredMass(*nodeProperties);
				declaredMaterial = NodeProperties::declaredMaterial(*nodeProperties);
			}
			nodePropertiesBuilt = true;
		}
		myMesh.nodeProperties = nodeProperties;
		if (declaredMass.valid())
		{
			myMesh.declaredMassKg = declaredMass.kilograms;
			myMesh.declaredMassSource = declaredMass.sourceKey;
			QString& group = _declaredMassGroups[declaredMass.holder];
			if (group.isEmpty())
				group = QUuid::createUuid().toString(QUuid::WithoutBraces);
			myMesh.declaredMassGroup = group;
		}
		if (declaredMaterial.valid())
		{
			myMesh.declaredMaterialName = declaredMaterial.name;
			myMesh.declaredMaterialSource = declaredMaterial.sourceKey;
		}

		myMesh.initiallyVisible = !flaggedHidden && !_threeDXml.hiddenNodes.contains(node) && !_jt.hiddenNodes.contains(node) && _usd.hiddenNodes.count(node) == 0;
		_importStage = "worker.mesh-stage";
		ImportDiagnostics::checkpoint(_importStage, _importSceneIndex, _processedMeshCount, _totalMeshOccurrences);
		_preservesNodeTransforms = _preservesNodeTransforms || myMesh.preserveNodeTransform;
		if (_progressiveLoading)
			_currentBatch.push_back(std::move(myMesh));
		else
			_meshes.push_back(std::move(myMesh));
		++_processedMeshCount;
		emitNodeMeshProgress(_needsUVGeneration && _selectedUVMethod != UVMethod::None);


		if (_progressiveLoading)
		{
			_importStage = "worker.batch-stage";
			ImportDiagnostics::checkpoint(_importStage, _importSceneIndex, _processedMeshCount, _totalMeshOccurrences);
			if (_currentBatch.size() >= _batchSize)
			{
				_importStage = "worker.batch-handoff";
				ImportDiagnostics::checkpoint(_importStage, _importSceneIndex, _processedMeshCount, _totalMeshOccurrences);
				submitBatch(std::move(_currentBatch));
				_currentBatch = {};
				_currentBatch.reserve(size_t(_batchSize));
			}
		}
	}

	for (unsigned int i = 0; i < node->mNumChildren; i++)
	{
		if (_loadingCancelled)
		{
			emit loadingCancelled();
			return;
		}

		++nodeCounter;
		processNode(nodeCounter, node->mChildren[i], scene, globalTransform);
	}

	const bool uvProcessed = _needsUVGeneration && _selectedUVMethod != UVMethod::None;
	emitNodeMeshProgress(uvProcessed, node == scene->mRootNode);
}

// Chain for the node at the end of _nodePath: its own flattened metadata first, then each ancestor's. Each node is
// flattened once per load; null when none of them has metadata.
// True when the node or anything below it declares a mass; a node that declares one while something below it does too is an assembly.
bool AssImpModelLoader::markMassAggregates(const aiNode* node, int depth)
{
	bool below = false;
	if (depth < 512)
	{
		for (unsigned i = 0; i < node->mNumChildren; ++i)
			below = markMassAggregates(node->mChildren[i], depth + 1) || below;
	}
	const bool own = NodeProperties::declaresMassKey(*node);
	if (own && below)
		_massAggregateNodes.insert(node);
	return own || below;
}

NodePropertyChainPtr AssImpModelLoader::nodePropertyChain()
{
	if (!_massAggregatePassDone)
	{
		_massAggregatePassDone = true;
		if (!_nodePath.empty())
			markMassAggregates(_nodePath.front(), 0);   // the first node of the path is the root of the scene
	}
	auto chain = std::make_shared<NodePropertyChain>();
	for (auto it = _nodePath.rbegin(); it != _nodePath.rend(); ++it)
	{
		auto cached = _nodePropertyCache.find(*it);
		if (cached == _nodePropertyCache.end())
		{
			const auto drawings = _jt.pmiGeometry.find(*it);
			cached = _nodePropertyCache.emplace(*it, NodeProperties::fromNode(**it, drawings != _jt.pmiGeometry.end() ? drawings->second : nullptr, _massAggregateNodes.count(*it) != 0)).first;
		}
		if (cached->second)
			chain->push_back(cached->second);
	}
	return chain->empty() ? nullptr : NodePropertyChainPtr(chain);
}

void AssImpModelLoader::emitNodeMeshProgress(bool uvProcessed, bool force)
{
	// The counters must never run past their totals; when they do, say so once per load (with the numbers) and show the totals.
	const bool outOfRange = _processedNodeCount > _totalNodeCount || _processedMeshCount > _totalMeshOccurrences;
	if (outOfRange && !_progressCountersReported)
	{
		_progressCountersReported = true;
		qWarning().noquote() << QStringLiteral("[ImportProgress] counters out of range: nodes %1/%2, meshes %3/%4, stage %5, file %6")
			.arg(_processedNodeCount).arg(_totalNodeCount).arg(_processedMeshCount).arg(_totalMeshOccurrences)
			.arg(QString::fromLatin1(_importStage ? _importStage : "")).arg(QString::fromStdString(_path));
	}
	if (force)
		qDebug().noquote() << QStringLiteral("[ImportProgress] nodes %1/%2, meshes %3/%4").arg(_processedNodeCount).arg(_totalNodeCount).arg(_processedMeshCount).arg(_totalMeshOccurrences);
	if (!force && _progressClock.isValid() && _progressClock.elapsed() < 50)
		return;
	_progressClock.restart();
	emit nodeMeshProgressUpdated(std::min(_processedNodeCount, _totalNodeCount), _totalNodeCount, std::min(_processedMeshCount, _totalMeshOccurrences), _totalMeshOccurrences, uvProcessed);
}

int AssImpModelLoader::countNodes(const aiNode* node) const
{
	if (!node)
		return 0;

	int count = 1;
	for (unsigned int i = 0; i < node->mNumChildren; ++i)
	{
		count += countNodes(node->mChildren[i]);
	}

	return count;
}


AssImpMeshData AssImpModelLoader::processMesh(aiMesh* mesh, const aiScene* scene, const int& meshIndex, const int& totalMeshes, const aiMatrix4x4& transform, const char* nodeName)
{
	// Data to fill
	vector<Vertex> vertices;
	vector<unsigned int> indices;
	vector<Material::Texture> textures;
	
	_needsUVGeneration = false;

	bool isNonTrianglePrimitive = false;
	if (_gltfMeshPrimitiveModes.find(meshIndex) != _gltfMeshPrimitiveModes.end())
	{
		GLenum mode = _gltfMeshPrimitiveModes[meshIndex];
		isNonTrianglePrimitive = (mode != GL_TRIANGLES &&
			mode != GL_TRIANGLE_STRIP &&
			mode != GL_TRIANGLE_FAN);
	}
	else if (mesh->mPrimitiveTypes != 0
		&& (mesh->mPrimitiveTypes & (aiPrimitiveType_TRIANGLE | aiPrimitiveType_POLYGON)) == 0
		&& (mesh->mPrimitiveTypes & (aiPrimitiveType_POINT | aiPrimitiveType_LINE)) != 0)
	{
		// Importers other than glTF (JT polyline and point set shapes) declare line/point meshes through
		// Assimp's primitive types; they must not take the triangle flat-normal expansion below.
		isNonTrianglePrimitive = true;
	}

	// Walk through each of the mesh's vertices
	int step = 0;
	unsigned int nbVertices = mesh->mNumVertices;

	// Check if we need to generate normals
	bool hasNormals = mesh->mNormals != nullptr;
	bool canGenerateNormals = HasSurfaceGeometry(mesh);
	std::vector<glm::vec3> generatedNormals;

	// Positions-only meshes have no normals and no UV coordinates.
	// Keep their normals at zero so the fragment shader can derive flat face
	// normals via dFdx/dFdy derivatives, giving correct flat shading.
	bool isPositionsOnly = !hasNormals && !mesh->HasTextureCoords(0);

	if (!hasNormals && canGenerateNormals && !isPositionsOnly)
	{
		GenerateFaceNormals(mesh, generatedNormals);
		printf("Generated normals for mesh with %u vertices and %u faces\n",
			mesh->mNumVertices, mesh->mNumFaces);
	}

	// A colour set read from three-component data (glTF COLOR_0 as VEC3, for example) can reach us with alpha 0 in every vertex. A mesh whose
	// vertices are all fully transparent is not what the file means, so alpha 1 is used there (it would otherwise be written to OBJ, PLY and
	// 3MF as invisible).
	bool colourAlphaMissing = false;
	if (mesh->HasVertexColors(0))
	{
		colourAlphaMissing = true;
		for (unsigned int c = 0; c < nbVertices && colourAlphaMissing; ++c)
			colourAlphaMissing = mesh->mColors[0][c].a == 0.0f;
	}

	bool hasNegativeScale = false;
	aiMatrix3x3 normalMatrix = aiMatrix3x3(transform);
	normalMatrix = normalMatrix.Inverse().Transpose();
	for (unsigned int i = 0; i < nbVertices; i++)
	{
		step++;
		Vertex vertex{};
		assignFallbackTexCoords(vertex);

		// Detect negative scale by computing determinant of the 3x3 transform
		glm::mat3 glmTransform = glm::mat3(
			transform.a1, transform.a2, transform.a3,
			transform.b1, transform.b2, transform.b3,
			transform.c1, transform.c2, transform.c3
		);
		float determinant = glm::determinant(glmTransform);
		hasNegativeScale = determinant < 0.0f;

		aiVector3D pos = mesh->mVertices[i];
		vertex.Position = glm::vec3(pos.x, pos.y, pos.z);

		if (hasNormals)
		{
			aiVector3D normal = mesh->mNormals[i];
			vertex.Normal = glm::vec3(normal.x, normal.y, normal.z);
		}
		else if (!generatedNormals.empty())
		{
			glm::vec3 normal = generatedNormals[i];
			vertex.Normal = normal;
		}
		else
		{
			if (isNonTrianglePrimitive || isPositionsOnly)
			{
				// Points/lines and positions-only triangles: zero normal so the
				// fragment shader computes flat face normals via dFdx/dFdy.
				vertex.Normal = glm::vec3(0.0f, 0.0f, 0.0f);
			}
			else
			{
				vertex.Normal = glm::vec3(0.0f, 1.0f, 0.0f);
			}
		}

		// Extract up to four UV sets used by the runtime vertex layout.
		bool hasAnyTexCoords = false;
		for (int texCoordSet = 0; texCoordSet < 4; texCoordSet++)
		{
			if (mesh->mTextureCoords[texCoordSet])
			{
				glm::vec2 vec;
				vec.x = mesh->mTextureCoords[texCoordSet][i].x;
				vec.y = mesh->mTextureCoords[texCoordSet][i].y;
				vertex.TexCoords[texCoordSet] = vec;
				hasAnyTexCoords = true;
			}
			else
			{
				vertex.TexCoords[texCoordSet] = glm::vec2(0.0f);
			}
		}

		if (hasAnyTexCoords)
		{
			assignFallbackTangentBasis(vertex);

			if (mesh->mTangents)
			{
				aiVector3D tangent = mesh->mTangents[i];
				vertex.Tangent = glm::vec3(tangent.x, tangent.y, tangent.z);
			}

			if (mesh->mBitangents)
			{
				aiVector3D bitangent = mesh->mBitangents[i];
				vertex.Bitangent = glm::vec3(bitangent.x, bitangent.y, bitangent.z);
			}
		}
		else
		{
			// Keep a deterministic fallback UV/tangent basis so later texture
			// application samples a constant texel instead of reading garbage.
			assignFallbackTangentBasis(vertex);
			_needsUVGeneration = true;
		}

		// Vertex Color
		if (mesh->HasVertexColors(0))
		{
			aiColor4D color = mesh->mColors[0][i];
			vertex.Color = glm::vec4(color.r, color.g, color.b, colourAlphaMissing ? 1.0f : color.a);
		}
		else
		{
			vertex.Color = glm::vec4(1.0f);
		}

		vertices.push_back(vertex);

		if (i % 100000 == 0 && (!_vertexProgressClock.isValid() || _vertexProgressClock.elapsed() >= 50))
		{
			_vertexProgressClock.restart();
			emit verticesProcessed(static_cast<float>(i) / nbVertices * 100.0f);
		}
	}

	QVector<GltfSkinJoint> skinJoints;
	if (mesh->HasBones())
	{
		skinJoints.reserve(mesh->mNumBones);
		for (unsigned int boneIndex = 0; boneIndex < mesh->mNumBones; ++boneIndex)
		{
			const aiBone* bone = mesh->mBones[boneIndex];
			if (!bone)
				continue;

			GltfSkinJoint joint;
			joint.nodeName = QString::fromUtf8(bone->mName.C_Str());
			joint.inverseBindMatrix = bone->mOffsetMatrix;
			skinJoints.append(joint);

			for (unsigned int wi = 0; wi < bone->mNumWeights; ++wi)
			{
				const aiVertexWeight& vw = bone->mWeights[wi];
				if (vw.mVertexId >= vertices.size())
					continue;

				Vertex& vertex = vertices[vw.mVertexId];
				for (int slot = 0; slot < 4; ++slot)
				{
					if (vertex.JointWeights[slot] <= 0.0f)
					{
						vertex.JointIndices[slot] = static_cast<float>(boneIndex);
						vertex.JointWeights[slot] = vw.mWeight;
						break;
					}
				}
			}
		}

		for (Vertex& vertex : vertices)
		{
			const float totalWeight =
				vertex.JointWeights.x + vertex.JointWeights.y +
				vertex.JointWeights.z + vertex.JointWeights.w;
			if (totalWeight > 0.0001f)
				vertex.JointWeights /= totalWeight;
		}
	}

	QVector<MorphTargetData> morphTargets;
	QVector<float> defaultMorphWeights;
	GltfPrimitiveVertexBasis morphBaseBasis;
	if (mesh->mNumAnimMeshes > 0 && mesh->mAnimMeshes)
	{
		morphTargets.reserve(mesh->mNumAnimMeshes);
		defaultMorphWeights.reserve(mesh->mNumAnimMeshes);
		for (unsigned int morphIndex = 0; morphIndex < mesh->mNumAnimMeshes; ++morphIndex)
		{
			const aiAnimMesh* animMesh = mesh->mAnimMeshes[morphIndex];
			if (!animMesh || animMesh->mNumVertices != mesh->mNumVertices)
				continue;

			MorphTargetData morphTarget;
			morphTarget.name = animMesh->mName.C_Str();
			defaultMorphWeights.append(animMesh->mWeight);

			if (animMesh->mVertices)
			{
				morphTarget.positionDeltas.reserve(animMesh->mNumVertices);
				for (unsigned int vertexIndex = 0; vertexIndex < animMesh->mNumVertices; ++vertexIndex)
				{
					const aiVector3D& value = animMesh->mVertices[vertexIndex];
					morphTarget.positionDeltas.emplace_back(value.x, value.y, value.z);
				}
			}

			if (animMesh->mNormals)
			{
				morphTarget.normalDeltas.reserve(animMesh->mNumVertices);
				for (unsigned int vertexIndex = 0; vertexIndex < animMesh->mNumVertices; ++vertexIndex)
				{
					const aiVector3D& value = animMesh->mNormals[vertexIndex];
					morphTarget.normalDeltas.emplace_back(value.x, value.y, value.z);
				}
			}

			if (animMesh->mTangents)
			{
				morphTarget.tangentDeltas.reserve(animMesh->mNumVertices);
				for (unsigned int vertexIndex = 0; vertexIndex < animMesh->mNumVertices; ++vertexIndex)
				{
					const aiVector3D& value = animMesh->mTangents[vertexIndex];
					morphTarget.tangentDeltas.emplace_back(value.x, value.y, value.z);
				}
			}

			morphTargets.append(std::move(morphTarget));
		}
	}

	const QString importPath = QString::fromStdString(_path);
	if (importPath.endsWith(".gltf", Qt::CaseInsensitive) || importPath.endsWith(".glb", Qt::CaseInsensitive))
	{
		// loadMorphTargetsForAiMesh walks the node tree from the root for every call, which is quadratic over a
		// large assembly. Ask once whether any primitive has morph targets and skip the walk when none does.
		if (_gltfHasMorphTargets < 0)
		{
			_gltfHasMorphTargets = 1; // if the file cannot be inspected, keep the old behaviour
			QJsonDocument morphDoc;
			QVector<QByteArray> morphBuffers;
			if (loadAnimationJsonAndBuffer(importPath, morphDoc, morphBuffers, &_materialProcessor) && morphDoc.isObject())
			{
				bool any = false;
				const QJsonArray jsonMeshes = morphDoc.object().value("meshes").toArray();
				for (const QJsonValue& meshValue : jsonMeshes)
				{
					const QJsonArray primitives = meshValue.toObject().value("primitives").toArray();
					for (const QJsonValue& primitiveValue : primitives)
					{
						if (!primitiveValue.toObject().value("targets").toArray().isEmpty())
						{
							any = true;
							break;
						}
					}
					if (any)
						break;
				}
				_gltfHasMorphTargets = any ? 1 : 0;
			}
		}
		if (_gltfHasMorphTargets != 0)
		loadMorphTargetsForAiMesh(
			importPath, scene, meshIndex, mesh->mNumVertices, morphTargets, defaultMorphWeights, &morphBaseBasis,
			&_materialProcessor);
	}

	if (!morphTargets.isEmpty() &&
		morphBaseBasis.positions.size() == vertices.size())
	{
		GltfPrimitiveVertexBasis importedBasis = morphBaseBasis;
		const std::vector<unsigned int> morphRemap = buildMorphVertexRemap(vertices, importedBasis);
		if (!morphRemap.empty())
			reorderMorphTargetsToImportedVertexOrder(morphTargets, morphRemap);
	}

	if (!morphTargets.isEmpty())
	{
		for (MorphTargetData& morphTarget : morphTargets)
		{
			for (glm::vec3& delta : morphTarget.normalDeltas)
			{
				aiVector3D transformed =
					normalMatrix * aiVector3D(delta.x, delta.y, delta.z);
				if (transformed.Length() > 0.0001f)
					transformed.Normalize();
				if (hasNegativeScale)
					transformed = -transformed;
				delta = glm::vec3(transformed.x, transformed.y, transformed.z);
			}

			for (glm::vec3& delta : morphTarget.tangentDeltas)
			{
				aiVector3D transformed =
					normalMatrix * aiVector3D(delta.x, delta.y, delta.z);
				if (transformed.Length() > 0.0001f)
					transformed.Normalize();
				if (hasNegativeScale)
					transformed = -transformed;
				delta = glm::vec3(transformed.x, transformed.y, transformed.z);
			}
		}
	}

	// Walk each face and record its vertex indices.
	for (unsigned int i = 0; i < mesh->mNumFaces; i++)
	{
		aiFace face = mesh->mFaces[i];
		// Retrieve all indices of the face and store them in the indices vector
		for (unsigned int j = 0; j < face.mNumIndices; j++)
		{
			indices.push_back(face.mIndices[j]);
		}
	}

	// For positions-only triangle meshes, expand to non-indexed triangles with per-face
	// flat normals. This is more robust than screen-space dFdx/dFdy derivatives which
	// produce incorrect smooth normals when the mesh is small on screen (zoomed out).
	if (!isNonTrianglePrimitive && isPositionsOnly && !vertices.empty() && !indices.empty())
	{
		std::vector<Vertex> flatVertices;
		std::vector<unsigned int> flatIndices;
		flatVertices.reserve(indices.size());
		flatIndices.reserve(indices.size());

		for (size_t idx = 0; idx + 2 < indices.size(); idx += 3)
		{
			Vertex v0 = vertices[indices[idx]];
			Vertex v1 = vertices[indices[idx + 1]];
			Vertex v2 = vertices[indices[idx + 2]];

			glm::vec3 edge1 = v1.Position - v0.Position;
			glm::vec3 edge2 = v2.Position - v0.Position;
			glm::vec3 faceNormal = glm::cross(edge1, edge2);
			float len = glm::length(faceNormal);
			if (len > 0.0001f)
				faceNormal /= len;
			// degenerate face: leave normal zero — shader dFdx/dFdy fallback handles it

			v0.Normal = faceNormal;
			v1.Normal = faceNormal;
			v2.Normal = faceNormal;

			unsigned int base = static_cast<unsigned int>(flatVertices.size());
			flatVertices.push_back(v0);
			flatVertices.push_back(v1);
			flatVertices.push_back(v2);
			flatIndices.push_back(base);
			flatIndices.push_back(base + 1);
			flatIndices.push_back(base + 2);
		}

		vertices = std::move(flatVertices);
		indices  = std::move(flatIndices);
	}

	if (!morphTargets.isEmpty() && _needsUVGeneration && textures.empty())
	{
		_needsUVGeneration = false;
	}

	// If the mesh has no texture coordinates, we generate them now.
	if (_needsUVGeneration && _selectedUVMethod != UVMethod::None)
	{		
		// Generate UVs for the mesh
		MeshAnalysis::SamplingConfig config;
		config.maxSamples = 200;
		config.sphericalAspectRatio = 0.85f;
		auto analysis = MeshAnalyzer::analyzeMesh(mesh, config);
		generateUVsForMesh(analysis, mesh, vertices, indices);
	}

	// Determine the correct material index for this mesh.
	// For glTF files: use the PRE-DEDUPLICATION index saved before updateAiSceneWithGltfMaterials()
	// This is critical because deduplication remaps mesh->mMaterialIndex
	// For other formats: use the current index (not remapped)
	int originalMaterialIndex = mesh->mMaterialIndex;

	qDebug() << "[IMPORT] processMesh[" << meshIndex << "] nodeName=" << nodeName
	         << "- mesh->mMaterialIndex (raw)=" << mesh->mMaterialIndex;

	// If this is from a glTF file, look up the compact pre-dedup index then convert
	// to the glTF material index using the reindex map built during material loading.
	for (unsigned int meshIdx = 0; meshIdx < scene->mNumMeshes; ++meshIdx)
	{
		if (scene->mMeshes[meshIdx] == mesh)
		{
			auto savedIt = _meshIndexToOriginalMaterialIndex.find(meshIdx);
			if (savedIt != _meshIndexToOriginalMaterialIndex.end())
			{
				int compactIdx = savedIt->second;
				// Convert compact aiScene index → glTF material index.
				// updateAiSceneWithGltfMaterials() reindexed the array so that
				// scene->mMaterials[i] == glTF material[i]; we need the same space.
				auto gltfIt = _aiMatToGltfMat.find(compactIdx);
				originalMaterialIndex = (gltfIt != _aiMatToGltfMat.end())
					? gltfIt->second
					: compactIdx;
				qDebug() << "  [IMPORT-glTF] compact" << compactIdx
				         << "-> glTF materialIndex" << originalMaterialIndex
				         << "for aiMesh[" << meshIdx << "]";
			}
			break;
		}
	}

	// Process materials
	Material mat;
	_materialProcessor.setDefaultMaterial(mat);
	//if (mesh->mMaterialIndex != 0)

	// DEBUG: Log the material index assignment
	qDebug() << "[IMPORT] processMesh[" << meshIndex << "] FINAL"
	         << "nodeName=" << nodeName
	         << "mNumVertices=" << mesh->mNumVertices
	         << "mNumFaces=" << mesh->mNumFaces
	         << "originalMaterialIndex=" << originalMaterialIndex
	         << "scene->mNumMaterials=" << scene->mNumMaterials;

	// CRITICAL FIX: Use originalMaterialIndex to load material properties, not mesh->mMaterialIndex
	// When Assimp remaps materials, mesh->mMaterialIndex may point to wrong material slot.
	// We must use the pre-dedup originalMaterialIndex to access the correct material properties.
	int materialIndexToUse = originalMaterialIndex;
	if (materialIndexToUse < scene->mNumMaterials)
	{
		aiMaterial* material = scene->mMaterials[materialIndexToUse];
		// We assume a convention for sampler names in the shaders. Each diffuse texture should be named
		// as 'texture_diffuseN' where N is a sequential number ranging from 1 to MAX_SAMPLER_NUMBER.
		// Same applies to other texture as the following list summarizes:
		// Diffuse: texture_diffuseN
		// Specular: texture_specularN
		// Normal: texture_normalN

		_materialProcessor.setFolderPath(this->_texturePath);

		// Determine file type
		bool isGlb = (_path.find(".glb") != std::string::npos);
		bool isGltf = (_path.find(".gltf") != std::string::npos && !isGlb);  // exclude .glb

		if (isGltf || isGlb)
		{
			_materialProcessor.processGltf2CoreAndExtensions(
				QString::fromStdString(_path),
				scene,
				QString::fromUtf8(nodeName),
				mesh,
				originalMaterialIndex,
				mat,
				textures);
			
			// Ensure scene textures are valid for deep copy / merging
			_materialProcessor.ensureAssimpSceneTexturesValid(
				const_cast<aiScene*>(scene),
				QString::fromStdString(_path));
			
			mat.setIsGLTFMaterial(true);
			qDebug() << "GLTF Material Loaded";
		}
		else
		{
			//Set color and material
			_materialProcessor.processAssimpColorAndMaterial(material, mat);
			// ADS and PBR Maps from Assimp
			_materialProcessor.processAssimpTextureMaps(material, textures, mat, scene);
		}
	}

	// Return a mesh object created from the extracted mesh data
	QString meshName = QString::fromStdString(mesh->mName.C_Str());
	// Parasolid parts carry their real names, and the assembly tree already shows the model above them, so the
	// file name prefix would only repeat the top node ("FullAssembly (Dipstick)").
	const QString sourceSuffix = QFileInfo(QString(_path.data())).suffix();
	const bool prefixWithFileName = sourceSuffix.compare("x_t", Qt::CaseInsensitive) != 0 && sourceSuffix.compare("xmt_txt", Qt::CaseInsensitive) != 0;
	const QString filePrefix = QFileInfo(QString(_path.data())).baseName() + " (";
	if(meshName.isEmpty())
	{
		// An unnamed mesh is traced through the node that owns it (the part or instance name) rather than shown anonymously.
		const QString ownerName = nodeName ? QString::fromUtf8(nodeName) : QString();
		const QString label = ownerName.isEmpty() ? QStringLiteral("Unnamed Mesh") : ownerName;
		meshName = prefixWithFileName ? filePrefix + label + ")" : label;
	}
	else
	{
		meshName = prefixWithFileName ? filePrefix + mesh->mName.C_Str() + ")" : QString::fromUtf8(mesh->mName.C_Str());
	}

	// Material and textures details
	qDebug() << "Mesh with material: " << meshName << " processed.";

	AssImpMeshData meshData;
	meshData.name = meshName;
	meshData.vertices = std::move(vertices);
	meshData.indices = std::move(indices);
	meshData.textures = std::move(textures);
	meshData.material = mat;
	meshData.hasNegativeScale = hasNegativeScale;
	meshData.sceneIndex = meshIndex;
	meshData.originalMaterialIndex = originalMaterialIndex;
	meshData.sourceFile = QString::fromStdString(_path);
	meshData.sourceNodeName = QString::fromUtf8(nodeName);
	meshData.preserveNodeTransform = true;
	meshData.nodeWorldTransform = aiToQMatrix4x4(transform);
	meshData.skinJoints = skinJoints;
	meshData.morphTargets = morphTargets;
	meshData.defaultMorphWeights = defaultMorphWeights;

	qDebug() << "[IMPORT-STORED] MeshData for" << meshName
	         << "sceneIndex=" << meshIndex
	         << "originalMaterialIndex=" << originalMaterialIndex
	         << "materialName=" << mat.name();

	auto derivePrimitiveModeFromAssimp = [&](unsigned int primitiveTypes) -> GLenum
	{
		if (primitiveTypes & aiPrimitiveType_POINT)
			return GL_POINTS;
		if (primitiveTypes & aiPrimitiveType_LINE)
			return GL_LINES;
		if (primitiveTypes & aiPrimitiveType_TRIANGLE)
			return GL_TRIANGLES;
		if (primitiveTypes & aiPrimitiveType_POLYGON)
			return GL_TRIANGLES;
		return GL_TRIANGLES;
	};

	meshData.primitiveMode = derivePrimitiveModeFromAssimp(mesh->mPrimitiveTypes);

	if (_gltfMeshPrimitiveModes.find(meshIndex) != _gltfMeshPrimitiveModes.end())
	{
		meshData.primitiveMode = _gltfMeshPrimitiveModes[meshIndex];
		qDebug() << "Set primitive mode for mesh" << meshIndex << "to" << meshData.primitiveMode;
	}

	// -----------------------------------------------------------------------
	// KHR_materials_variants: pre-build Material for every variant material
	// referenced by this primitive.  We do this here, while the scene + JSON
	// caches are warm, so variant switching at runtime requires no I/O.
	// -----------------------------------------------------------------------
	if (!_variantData.isEmpty() && _variantData.meshVariantMappings.contains(meshIndex))
	{
		const QString qPath = QString::fromStdString(_path);
		const bool isGltf   = qPath.endsWith(".gltf", Qt::CaseInsensitive);
		const bool isGlb    = qPath.endsWith(".glb",  Qt::CaseInsensitive);

		meshData.variantMappings = _variantData.meshVariantMappings[meshIndex];

		// Collect every unique material index this primitive can ever use.
		QSet<int> matIndices;
		matIndices.insert(originalMaterialIndex);  // the current default
		for (const GltfVariantMapping& vm : std::as_const(meshData.variantMappings))
			matIndices.insert(vm.materialIndex);

		for (int matIdx : std::as_const(matIndices))
		{
			if (matIdx < 0 || matIdx >= static_cast<int>(scene->mNumMaterials))
				continue;

			Material varMat;
			std::vector<Material::Texture> varTextures;
			_materialProcessor.processAssimpColorAndMaterial(scene->mMaterials[matIdx], varMat);

			if (isGltf || isGlb)
			{
				_materialProcessor.processGltf2CoreAndExtensions(
					qPath, scene,
					QString::fromUtf8(nodeName),
					nullptr,     // no specific aiMesh — materialIndex is authoritative
					matIdx,
					varMat, varTextures);
				// glTF/GLB variant materials must have isGLTFMaterial=true so
				// the shader uses PBR blending (blendFactor=1) and texture
				// scaling works correctly for metallic, roughness, AO, and
				// specular — identical to the default mesh material path at
				// line 777.
				varMat.setIsGLTFMaterial(true);

			}
			else
			{
				_materialProcessor.processAssimpTextureMaps(
					scene->mMaterials[matIdx], varTextures, varMat, scene);
				for (const Material::Texture& texture : varTextures)
					if (!texture.imageData.isNull() && !texture.path.empty())
						meshData.variantTextures.push_back(texture);
			}

			meshData.allVariantMaterials[matIdx] = varMat;
		}

		qDebug() << "[VARIANTS] Mesh" << meshName << "has" << meshData.variantMappings.size()
		         << "variant mappings," << meshData.allVariantMaterials.size() << "prebuilt materials";
	}

	// Attach precomputed B-Rep edges if this mesh was produced by BRepToAssimpConverter
	// (STEP/IGES/BREP). For OBJ/glTF the lookup returns nullptr and the fields stay empty.
	if (const auto* occData = brep().getPrecomputedEdges(mesh))
	{
		meshData.precomputedOccEdges           = occData->segments;
		meshData.precomputedOccEdgeBoundaries  = occData->bounds;
		meshData.precomputedOccEdgeVertexTolerance = occData->vertexTolerance;

		meshData.precomputedOccEdgeCircles.reserve(occData->circles.size());
		for (const BRepToAssimpConverter::OccEdgeCircle& c : occData->circles)
		{
			AssImpMeshData::PrecomputedEdgeCircle pc;
			pc.isCircle = c.isCircle;
			pc.centerX = c.centerX; pc.centerY = c.centerY; pc.centerZ = c.centerZ;
			pc.axisX = c.axisX;     pc.axisY = c.axisY;     pc.axisZ = c.axisZ;
			pc.radius = c.radius;
			meshData.precomputedOccEdgeCircles.push_back(pc);
		}
	}

	// A 3DXML mesh that merged several of the file's own bodies carries one body number per vertex. Turn each
	// number into a process-unique source-mesh id so Curvature Analysis and MVF keep treating them as separate bodies.
	{
		const auto leafIds = _threeDXml.meshLeafIds.constFind(mesh);
		if (leafIds != _threeDXml.meshLeafIds.cend() && leafIds.value() && leafIds.value()->size() == mesh->mNumVertices)
		{
			std::unordered_map<unsigned, quint64> freshIds;
			meshData.sourceMeshIds.reserve(leafIds.value()->size());
			for (unsigned leaf : *leafIds.value())
			{
				auto inserted = freshIds.emplace(leaf, 0);
				if (inserted.second)
					inserted.first->second = MeshImportAdaptor::nextSourceMeshId();
				meshData.sourceMeshIds.push_back(inserted.first->second);
			}
		}
	}

	// Attach precomputed B-Rep per-face axis data (Cylindrical/Conical
	// Diameter measurement tool) - same nullptr-for-non-OCC convention.
	if (const auto* occFaces = brep().getPrecomputedFaces(mesh))
	{
		meshData.precomputedOccFaceTriangleBounds = occFaces->bounds;

		meshData.precomputedOccFaceAxes.reserve(occFaces->axes.size());
		for (const BRepToAssimpConverter::OccFaceAxis& a : occFaces->axes)
		{
			AssImpMeshData::PrecomputedFaceAxis pa;
			pa.isCylinder = a.isCylinder;
			pa.isCone     = a.isCone;
			pa.originX = a.originX; pa.originY = a.originY; pa.originZ = a.originZ;
			pa.axisX = a.axisX;     pa.axisY = a.axisY;     pa.axisZ = a.axisZ;
			meshData.precomputedOccFaceAxes.push_back(pa);
		}
	}

	return meshData;
}

void AssImpModelLoader::generateUVsForMesh(MeshAnalysis::AnalysisResult& analysis, aiMesh* mesh, std::vector<Vertex>& vertices, std::vector<std::seed_seq::result_type>& indices)
{
	// Choose UV config based on surface type
	UVConfig uvconfig;

	switch (analysis.surfaceType)
	{
	case MeshAnalysis::SurfaceType::SPHERICAL:
		uvconfig.sphericalScale = 1.0f;
		uvconfig.seamlessSpherical = true;
		break;

	case MeshAnalysis::SurfaceType::CYLINDRICAL:
		uvconfig.cylindricalScale = 1.0f;
		uvconfig.cylindricalOffset = 0.0f;
		break;

	case MeshAnalysis::SurfaceType::PLANAR:
		uvconfig.planarScale = glm::vec2(1.0f);
		break;

	case MeshAnalysis::SurfaceType::MIXED:
		break;
	}

	uvconfig.angleThreshold = 66.0f; // Similar to Blender's default
	uvconfig.enableRelaxation = true;

	// Generate UVs and tangents
	switch (_selectedUVMethod)
	{
	case UVMethod::Planar:
		UVGenerator::generatePlanar(vertices, indices, uvconfig);
		break;
	case UVMethod::Cylindrical:
		UVGenerator::generateCylindrical(vertices, indices, uvconfig);
		break;
	case UVMethod::Spherical:
		UVGenerator::generateSpherical(vertices, indices, uvconfig);
		break;
	case UVMethod::AngleBased:
		UVGenerator::generateAngleBased(vertices, indices, uvconfig);
		break;
	case UVMethod::Hybrid:
		UVGenerator::generateHybrid(vertices, indices);
		break;
	case UVMethod::AngleBasedSmartUV:
		UVGenerator::generateAngleBasedSmartUV(vertices, indices, uvconfig);
		break;
	case UVMethod::SmartProject:
		UVGenerator::generateSmartProject(vertices, indices, uvconfig);
		break;
	case UVMethod::ARAP:
		// Backfilled: this switch previously had no case for ARAP at all (fell through to
		// default and silently skipped UV generation) - a pre-existing gap unrelated to Torus,
		// fixed here while adding the case immediately below since it's the same switch.
		UVGenerator::generateARAP(vertices, indices, uvconfig);
		break;
	case UVMethod::Torus:
		UVGenerator::generateTorus(vertices, indices, uvconfig);
		break;
	case UVMethod::LSCM:
		UVGenerator::generateLSCM(vertices, indices, uvconfig);
		break;
	case UVMethod::None: // fall through
	default:
		break; // skip UV generation
	}

	// MikkTSpace tangents
	TangentGenerator::generateMikkTSpaceTangentsForMesh(vertices, indices);
}

bool AssImpModelLoader::HasSurfaceGeometry(aiMesh* mesh)
{
	if (!mesh || mesh->mNumFaces == 0)
	{
		return false;
	}

	// Check if mesh has triangular faces
	for (unsigned int i = 0; i < mesh->mNumFaces; i++)
	{
		if (mesh->mFaces[i].mNumIndices >= 3)
		{
			return true;
		}
	}
	return false;
}

void AssImpModelLoader::GenerateFaceNormals(aiMesh* mesh, std::vector<glm::vec3>& generatedNormals)
{
	generatedNormals.clear();
	generatedNormals.resize(mesh->mNumVertices, glm::vec3(0.0f));

	// Only generate normals for meshes with triangular faces
	if (mesh->mNumFaces == 0)
	{
		// No faces - fill with default up normals
		std::fill(generatedNormals.begin(), generatedNormals.end(), glm::vec3(0.0f, 1.0f, 0.0f));
		return;
	}

	// Calculate normals from faces
	for (unsigned int i = 0; i < mesh->mNumFaces; i++)
	{
		const aiFace& face = mesh->mFaces[i];

		if (face.mNumIndices >= 3)
		{ 
			// Only process triangles/polygons
			// Get three vertices of the face
			aiVector3D v0 = mesh->mVertices[face.mIndices[0]];
			aiVector3D v1 = mesh->mVertices[face.mIndices[1]];
			aiVector3D v2 = mesh->mVertices[face.mIndices[2]];

			// Calculate face normal using cross product
			aiVector3D edge1 = v1 - v0;
			aiVector3D edge2 = v2 - v0;
			aiVector3D faceNormal = edge1 ^ edge2; // Cross product in Assimp

			// Check if normal is valid (non-zero length)
			float length = faceNormal.Length();
			if (length > 0.0001f)
			{
				faceNormal.Normalize();

				// Add this face normal to all vertices of the face (for smooth shading)
				for (unsigned int j = 0; j < face.mNumIndices; j++)
				{
					unsigned int vertexIndex = face.mIndices[j];
					if (vertexIndex < generatedNormals.size())
					{
						generatedNormals[vertexIndex] += glm::vec3(faceNormal.x, faceNormal.y, faceNormal.z);
					}
				}
			}
		}
	}

	// Normalize all accumulated normals
	for (auto& normal : generatedNormals)
	{
		float length = glm::length(normal);
		if (length > 0.0001f)
		{
			normal = glm::normalize(normal);
		}
		else
		{
			// Fallback for vertices not part of any valid face
			normal = glm::vec3(0.0f, 1.0f, 0.0f); // Default up vector
		}
	}
}


QString AssImpModelLoader::getErrorMessage() const
{
	return _errorMessage;
}

bool AssImpModelLoader::regenerateUVs(SceneMesh* mesh,
	UVMethod method,
	const UVConfig& config,
	const std::vector<std::pair<glm::vec3, glm::vec3>>* userSeamEdges)
{
	if (!mesh) return false;

	// Get current mesh data
	std::vector<Vertex> vertices;
	std::vector<unsigned int> indices;
	std::vector<unsigned int> sourceVertexMap;
	mesh->getMeshData(vertices, indices);

	// Generate UVs and tangents
	switch (method)
	{
	case UVMethod::Planar:
		UVGenerator::generatePlanar(vertices, indices, config, &sourceVertexMap);
		break;
	case UVMethod::Cylindrical:
		UVGenerator::generateCylindrical(vertices, indices, config, &sourceVertexMap);
		break;
	case UVMethod::Spherical:
		UVGenerator::generateSpherical(vertices, indices, config, &sourceVertexMap);
		break;
	case UVMethod::AngleBased:
		UVGenerator::generateAngleBased(vertices, indices, config, &sourceVertexMap,
			config.useMarkedSeams ? userSeamEdges : nullptr);
		break;
	case UVMethod::Hybrid:
		UVGenerator::generateHybrid(vertices, indices, config, &sourceVertexMap);
		break;
	case UVMethod::AngleBasedSmartUV:
		UVGenerator::generateAngleBasedSmartUV(vertices, indices, config, &sourceVertexMap,
			config.useMarkedSeams ? userSeamEdges : nullptr);
		break;
	case UVMethod::SmartProject:
		UVGenerator::generateSmartProject(vertices, indices, config, &sourceVertexMap);
		break;
	case UVMethod::ARAP:
		UVGenerator::generateARAP(vertices, indices, config, &sourceVertexMap,
			config.useMarkedSeams ? userSeamEdges : nullptr);
		break;
	case UVMethod::Torus:
		UVGenerator::generateTorus(vertices, indices, config, &sourceVertexMap);
		break;
	case UVMethod::LSCM:
		UVGenerator::generateLSCM(vertices, indices, config, &sourceVertexMap,
			config.useMarkedSeams ? userSeamEdges : nullptr);
		break;
	case UVMethod::None: // fall through
	default:
		break; // skip UV generation
	}

	// MikkTSpace tangents
	TangentGenerator::generateMikkTSpaceTangentsForMesh(vertices, indices);

	// Set data back to mesh (will call setupMesh internally)
	mesh->setMeshData(vertices, indices, &sourceVertexMap);

	return true;
}


void AssImpModelLoader::freeScene()
{
	_importer.FreeScene();
	_xcafScene.reset();
	_threeDXml = {};
	_jt = {};
	_usd = {};
	_scene = nullptr;
}

SceneMeshInfo AssImpModelLoader::collectSceneMeshInfo(const aiScene* scene)
{
	SceneMeshInfo info;
	if (!scene || !scene->HasMeshes() || !scene->mRootNode)
		return info;

	bool firstVertex = true;
	double minX = DBL_MAX, maxX = -DBL_MAX;
	double minY = DBL_MAX, maxY = -DBL_MAX;
	double minZ = DBL_MAX, maxZ = -DBL_MAX;

	float minMeshDimension = std::numeric_limits<float>::max();
	float maxMeshDimension = 0.0f;

	std::unordered_set<unsigned int> processedMeshes;

	std::function<void(const aiNode*, const glm::mat4&)> collectFromNode;
	collectFromNode = [&](const aiNode* node, const glm::mat4& parentTransform) {
		glm::mat4 nodeTransform = parentTransform * SceneUtils::aiMatrixToGlm(node->mTransformation);

		for (unsigned int i = 0; i < node->mNumMeshes; ++i)
		{
			unsigned int meshIndex = node->mMeshes[i];
			const bool firstOccurrence = processedMeshes.insert(meshIndex).second;

			const aiMesh* mesh = scene->mMeshes[meshIndex];
			int numFaces = static_cast<int>(mesh->mNumFaces);
			int numVerts = static_cast<int>(mesh->mNumVertices);

			if (firstOccurrence) {
				info.totalVertices += numVerts;
				info.totalTriangles += numFaces;
				info.meshCount++;
			}

			if (numFaces > info.largestMeshTriangles)
			{
				info.largestMeshTriangles = numFaces;
				info.largestMeshName = mesh->mName.C_Str();
			}

			// Track per-mesh bounding box
			double meshMinX = DBL_MAX, meshMaxX = -DBL_MAX;
			double meshMinY = DBL_MAX, meshMaxY = -DBL_MAX;
			double meshMinZ = DBL_MAX, meshMaxZ = -DBL_MAX;

			for (unsigned int j = 0; j < mesh->mNumVertices; ++j)
			{
				glm::vec4 vertex = nodeTransform * glm::vec4(
					mesh->mVertices[j].x,
					mesh->mVertices[j].y,
					mesh->mVertices[j].z,
					1.0f
				);

				double x = static_cast<double>(vertex.x);
				double y = static_cast<double>(vertex.y);
				double z = static_cast<double>(vertex.z);

				// Update scene bounding box
				if (firstVertex)
				{
					minX = maxX = x;
					minY = maxY = y;
					minZ = maxZ = z;
					firstVertex = false;
				}
				else
				{
					minX = std::min(minX, x);
					maxX = std::max(maxX, x);
					minY = std::min(minY, y);
					maxY = std::max(maxY, y);
					minZ = std::min(minZ, z);
					maxZ = std::max(maxZ, z);
				}

				// Update mesh bounding box
				meshMinX = std::min(meshMinX, x);
				meshMaxX = std::max(meshMaxX, x);
				meshMinY = std::min(meshMinY, y);
				meshMaxY = std::max(meshMaxY, y);
				meshMinZ = std::min(meshMinZ, z);
				meshMaxZ = std::max(meshMaxZ, z);
			}

			// Calculate this mesh's dimensions
			double meshSizeX = meshMaxX - meshMinX;
			double meshSizeY = meshMaxY - meshMinY;
			double meshSizeZ = meshMaxZ - meshMinZ;
			float meshMaxDim = static_cast<float>(std::max({ meshSizeX, meshSizeY, meshSizeZ }));

			// Track smallest and largest across all meshes
			minMeshDimension = std::min(minMeshDimension, meshMaxDim);
			maxMeshDimension = std::max(maxMeshDimension, meshMaxDim);
		}

		for (unsigned int i = 0; i < node->mNumChildren; ++i)
		{
			collectFromNode(node->mChildren[i], nodeTransform);
		}
		};

	collectFromNode(scene->mRootNode, glm::mat4(1.0f));

	if (!firstVertex)
	{
		info.boundingBox.setLimits(minX, maxX, minY, maxY, minZ, maxZ);
		info.minDimension = minMeshDimension;
		info.maxDimension = maxMeshDimension;
	}
	else
	{
		info.boundingBox.setLimits(0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
		info.minDimension = 0.0f;
		info.maxDimension = 0.0f;
	}

	return info;
}

void AssImpModelLoader::applyCoordinateSystemTransformations(const std::string& path)
{
	Q_UNUSED(path);
	_autoOrientWasApplied = false;

	if (_autoScale)
	{
		_appliedTransform = glm::mat4(1.0f);
		_appliedScale = calculateConditionalScale(_sceneStats.minDimension, _sceneStats.maxDimension);
		_appliedTransform = glm::scale(_appliedTransform, glm::vec3(_appliedScale));

		applyTransformToNode(_scene->mRootNode, _appliedTransform);
	}
}

void AssImpModelLoader::applyTransformToNode(aiNode* node, const glm::mat4& transform)
{
	if (!node) return;

	// Convert glm::mat4 to aiMatrix4x4
	aiMatrix4x4 aiTransform = SceneUtils::glmToAiMatrix(transform);
	
	// Apply transformation to the node
	node->mTransformation = aiTransform * node->mTransformation;
}

SceneUpAxis AssImpModelLoader::detectSceneUpAxis(const aiScene* scene, const std::string& filePath) const
{
	bool foundMetadata = false;

	if (scene && scene->mMetaData)
	{
		aiString upAxis;
		int upAxisInt = 0;

		if (scene->mMetaData->Get("UpAxis", upAxis) ||
			scene->mMetaData->Get("up_axis", upAxis) ||
			scene->mMetaData->Get("UP_AXIS", upAxis) ||
			scene->mMetaData->Get("CoordinateSystem", upAxis))
		{
			std::string upStr = upAxis.C_Str();
			std::transform(upStr.begin(), upStr.end(), upStr.begin(), ::tolower);

			if (upStr.find("y") != std::string::npos || upStr == "y_up")
				return SceneUpAxis::YUp;
			if (upStr.find("z") != std::string::npos || upStr == "z_up")
				return SceneUpAxis::ZUp;

			foundMetadata = true;
		}
		else if (scene->mMetaData->Get("UpAxis", upAxisInt) ||
			scene->mMetaData->Get("up_axis", upAxisInt))
		{
			foundMetadata = true;
			switch (upAxisInt)
			{
			case 1:
				return SceneUpAxis::YUp;
			case 2:
				return SceneUpAxis::ZUp;
			default:
				break;
			}
		}
	}

	if (foundMetadata)
		return SceneUpAxis::ZUp;

	std::string extension = filePath.substr(filePath.find_last_of("."));
	std::transform(extension.begin(), extension.end(), extension.begin(), ::tolower);
	const glm::mat4 transform = getCoordinateSystemFromFileType(extension);
	return transform == glm::mat4(1.0f) ? SceneUpAxis::ZUp : SceneUpAxis::YUp;
}

glm::mat4 AssImpModelLoader::getCoordinateSystemTransform(const aiScene* scene, const std::string& filePath)
{
	Q_UNUSED(scene);
	Q_UNUSED(filePath);
	return glm::mat4(1.0f);
}

glm::mat4 AssImpModelLoader::getCoordinateSystemFromFileType(const std::string& fileExtension) const
{
	glm::mat4 transform = glm::mat4(1.0f);

	if (fileExtension == ".gltf" || fileExtension == ".glb")
	{
		// GLTF: Always Y-up by specification
		transform = glm::rotate(glm::mat4(1.0f),
			glm::radians(90.0f),
			glm::vec3(1.0f, 0.0f, 0.0f));
	}
	else if (fileExtension == ".obj")
	{
		// OBJ: Usually Y-up (Wavefront OBJ spec)
		transform = glm::rotate(glm::mat4(1.0f),
			glm::radians(90.0f),
			glm::vec3(1.0f, 0.0f, 0.0f));
	}
	else if (fileExtension == ".fbx")
	{
		// FBX: Usually Y-up (but can vary based on export settings)
		transform = glm::rotate(glm::mat4(1.0f),
			glm::radians(90.0f),
			glm::vec3(1.0f, 0.0f, 0.0f));
	}
	else if (fileExtension == ".dae")
	{
		// Collada: Y-up by default
		transform = glm::rotate(glm::mat4(1.0f),
			glm::radians(90.0f),
			glm::vec3(1.0f, 0.0f, 0.0f));
	}
	else if (fileExtension == ".blend")
	{
		// Blender: Y-up
		transform = glm::rotate(glm::mat4(1.0f),
			glm::radians(90.0f),
			glm::vec3(1.0f, 0.0f, 0.0f));
	}
	else if (fileExtension == ".3ds" || fileExtension == ".max")
	{
		// 3ds Max files: Z-up (no conversion needed)
		transform = glm::mat4(1.0f);
	}
	else if (fileExtension == ".x3d")
	{
		// X3D: Y-up by specification
		transform = glm::rotate(glm::mat4(1.0f),
			glm::radians(90.0f),
			glm::vec3(1.0f, 0.0f, 0.0f));
	}
	else if (fileExtension == ".ply")
	{
		// PLY: No standard, but commonly Z-up from scanning
		transform = glm::mat4(1.0f);
	}
	else if (fileExtension == ".stl")
	{
		// STL: No standard, varies by source
		// Default to no conversion, let user override
		transform = glm::mat4(1.0f);
	}
	else
	{
		// Unknown format: assume no conversion needed
		// Log this for debugging
#ifdef DEBUG
		printf("Unknown file format %s, assuming Z-up\n", fileExtension.c_str());
#endif
		transform = glm::mat4(1.0f);
	}

	return transform;
}

float AssImpModelLoader::calculateConditionalScale(const float& minDimension, const float& maxDimension)
{
	if (maxDimension < 1e-6f)
	{
		return 1.0f; // Avoid division by zero
	}

	constexpr float MIN_DIMENSION = 0.01f;
	constexpr float MAX_DIMENSION = 100000.0f;

	// Always scale up if minimum dimension is below threshold
	if (minDimension < MIN_DIMENSION)
	{
		double scale = static_cast<double>(MIN_DIMENSION) / static_cast<double>(minDimension);
		return static_cast<float>(scale);
	}

	// Scale down only if it doesn't push minimum dimension below threshold
	if (maxDimension > MAX_DIMENSION)
	{
		double proposedScale = static_cast<double>(MAX_DIMENSION) / static_cast<double>(maxDimension);
		double scaledMinDimension = static_cast<double>(minDimension) * proposedScale;

		// Only apply scale if minimum dimension stays within bounds
		if (scaledMinDimension >= MIN_DIMENSION)
		{
			return static_cast<float>(proposedScale);
		}
	}

	return 1.0f;
}

void AssImpModelLoader::parseGltfPrimitiveModes(const QString& gltfPath)
{
	_gltfMeshPrimitiveModes.clear();

	bool isGLB = gltfPath.endsWith(".glb", Qt::CaseInsensitive);
	bool isGLTF = gltfPath.endsWith(".gltf", Qt::CaseInsensitive);

	if (!isGLB && !isGLTF)
	{
		qWarning() << "parseGltfPrimitiveModes: Not a glTF file:" << gltfPath;
		return;
	}

	QJsonDocument doc;

	// ===== HANDLE GLB FILES =====
	if (isGLB)
	{
		// The material pass has already parsed this GLB's JSON (parsing it again takes about a second on a 40k-mesh file).
		QVector<QByteArray> cachedBuffers;
		if (!_materialProcessor.fillAnimDataFromCache(gltfPath, doc, cachedBuffers))
		{
			std::vector<uint8_t> glbBinaryBuffer;
			QString jsonString = MaterialProcessor::extractJsonFromGLB(gltfPath, glbBinaryBuffer, /*readBinaryChunk=*/false);

			if (jsonString.isEmpty())
			{
				qWarning() << "parseGltfPrimitiveModes: Failed to extract JSON from GLB:" << gltfPath;
				return;
			}

			QJsonParseError perr;
			doc = QJsonDocument::fromJson(jsonString.toUtf8(), &perr);
			if (perr.error != QJsonParseError::NoError)
			{
				qWarning() << "parseGltfPrimitiveModes: JSON parse error in GLB:" << perr.errorString();
				return;
			}
		}
	}
	// ===== HANDLE GLTF FILES =====
	else
	{
		QFile file(gltfPath);
		if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
		{
			qWarning() << "Failed to open glTF file for primitive mode parsing:" << gltfPath;
			return;
		}

		doc = QJsonDocument::fromJson(file.readAll());
		file.close();

		if (!doc.isObject())
		{
			qWarning() << "Invalid glTF JSON structure";
			return;
		}
	}

	// ===== PARSE PRIMITIVE MODES (parallel DFS over aiScene + glTF node trees) =====
	// We walk both trees simultaneously so aiNode->mMeshes[] provides the authoritative
	// aiMesh indices instead of a manual counter. This correctly handles Assimp's
	// primitive merging: when multiple glTF primitives share a material, Assimp merges
	// them into one aiMesh — a counting-only DFS would produce wrong indices thereafter.
	QJsonObject root = doc.object();
	const QJsonArray jsonNodes  = root["nodes"].toArray();
	const QJsonArray jsonMeshes = root["meshes"].toArray();
	const QJsonArray jsonScenes = root["scenes"].toArray();

	int sceneIdx = root.value("scene").toInt(0);
	QJsonArray rootNodeIndices;
	if (sceneIdx >= 0 && sceneIdx < jsonScenes.size())
		rootNodeIndices = jsonScenes[sceneIdx].toObject().value("nodes").toArray();

	if (!_scene || !_scene->mRootNode || rootNodeIndices.isEmpty())
		return;

	struct PrimModeFrame { aiNode* aiNodePtr; int gltfNodeIdx; };
	QVector<PrimModeFrame> stack;
	stack.reserve(jsonNodes.size());

	aiNode* aiSceneRoot = _scene->mRootNode;
	if (rootNodeIndices.size() == 1)
	{
		int rootGltfIdx = rootNodeIndices[0].toInt();
		QString gltfRootName = (rootGltfIdx >= 0 && rootGltfIdx < jsonNodes.size())
		    ? jsonNodes[rootGltfIdx].toObject().value("name").toString() : QString();
		QString aiRootName   = QString::fromUtf8(aiSceneRoot->mName.C_Str());

		if (aiRootName == gltfRootName || aiSceneRoot->mNumMeshes > 0)
			stack.append({aiSceneRoot, rootGltfIdx});            // direct 1:1 match
		else if (aiSceneRoot->mNumMeshes == 0 && aiSceneRoot->mNumChildren == 1)
			stack.append({aiSceneRoot->mChildren[0], rootGltfIdx}); // virtual wrapper
	}
	else
	{
		for (int i = (int)rootNodeIndices.size() - 1; i >= 0; --i)
		{
			if (i < (int)aiSceneRoot->mNumChildren)
				stack.append({aiSceneRoot->mChildren[i], rootNodeIndices[i].toInt()});
		}
	}

	while (!stack.isEmpty())
	{
		const auto frame    = stack.takeLast();
		aiNode*    aiNodePtr = frame.aiNodePtr;
		const int  nodeIdx   = frame.gltfNodeIdx;

		if (!aiNodePtr || nodeIdx < 0 || nodeIdx >= jsonNodes.size())
			continue;

		const QJsonObject nodeObj = jsonNodes[nodeIdx].toObject();

		if (nodeObj.contains("mesh") && aiNodePtr->mNumMeshes > 0)
		{
			const int meshIdx = nodeObj.value("mesh").toInt(-1);
			if (meshIdx >= 0 && meshIdx < jsonMeshes.size())
			{
				const QJsonArray primitives = jsonMeshes[meshIdx].toObject()["primitives"].toArray();
				for (int primIndex = 0; primIndex < primitives.size(); ++primIndex)
				{
					const QJsonObject primObj = primitives[primIndex].toObject();
					const int primMat = primObj.value("material").toInt(0);
					const int mode    = primObj.value("mode").toInt(4);

					GLenum glMode = GL_TRIANGLES;
					switch (mode)
					{
					case 0: glMode = GL_POINTS;         break;
					case 1: glMode = GL_LINES;           break;
					// Assimp's glTF importer has already expanded loops, strips and fans into plain line and triangle lists, so
					// the mesh data is a LINES / TRIANGLES list whatever the file's mode was. Tagging it with the file's mode
					// would draw (and export) the list as a strip or fan again.
					case 2: glMode = GL_LINES;           break; // LINE_LOOP
					case 3: glMode = GL_LINES;           break; // LINE_STRIP
					case 4: glMode = GL_TRIANGLES;       break;
					case 5: glMode = GL_TRIANGLES;       break; // TRIANGLE_STRIP
					case 6: glMode = GL_TRIANGLES;       break; // TRIANGLE_FAN
					default: glMode = GL_TRIANGLES;      break;
					}

					// Prefer positional pairing when the node's aiMesh list mirrors the
					// glTF primitive list. This is common and avoids ambiguous matching
					// for conformance samples where primitives have no material or share
					// the same material index.
					if (primitives.size() == static_cast<int>(aiNodePtr->mNumMeshes) &&
						primIndex < static_cast<int>(aiNodePtr->mNumMeshes))
					{
						const unsigned int candidate = aiNodePtr->mMeshes[primIndex];
						_gltfMeshPrimitiveModes[candidate] = glMode;
						continue;
					}

					// Fallback: match this glTF primitive to the aiMesh in this node by
					// material after updateAiSceneWithGltfMaterials() has aligned both
					// sides to glTF-index space.
					for (unsigned int mi = 0; mi < aiNodePtr->mNumMeshes; ++mi)
					{
						unsigned int candidate = aiNodePtr->mMeshes[mi];
						if ((int)_scene->mMeshes[candidate]->mMaterialIndex == primMat)
						{
							_gltfMeshPrimitiveModes[candidate] = glMode;
							break;
						}
					}
				}
			}
		}

		// Push children in reverse order (pre-order DFS).
		// aiNode children correspond 1:1 to glTF node children in the same order.
		const QJsonArray gltfChildren = nodeObj.value("children").toArray();
		for (int i = (int)gltfChildren.size() - 1; i >= 0; --i)
		{
			if (i < (int)aiNodePtr->mNumChildren)
				stack.append({aiNodePtr->mChildren[i], gltfChildren[i].toInt()});
		}
	}

	const QRegularExpression nodeIndexPattern(QStringLiteral("^nodes\\[(\\d+)\\]$"));
	std::function<void(aiNode*)> applyNameBasedFallback = [&](aiNode* aiNodePtr)
	{
		if (!aiNodePtr)
			return;

		const QString aiNodeName = QString::fromUtf8(aiNodePtr->mName.C_Str());
		const QRegularExpressionMatch match = nodeIndexPattern.match(aiNodeName);
		if (match.hasMatch())
		{
			bool ok = false;
			const int gltfNodeIdx = match.captured(1).toInt(&ok);
			if (ok && gltfNodeIdx >= 0 && gltfNodeIdx < jsonNodes.size())
			{
				const QJsonObject nodeObj = jsonNodes[gltfNodeIdx].toObject();
				const int meshIdx = nodeObj.value("mesh").toInt(-1);
				if (meshIdx >= 0 && meshIdx < jsonMeshes.size())
				{
					const QJsonArray primitives = jsonMeshes[meshIdx].toObject().value("primitives").toArray();
					if (primitives.size() == static_cast<int>(aiNodePtr->mNumMeshes))
					{
						for (int primIndex = 0; primIndex < primitives.size(); ++primIndex)
						{
							const QJsonObject primObj = primitives[primIndex].toObject();
							const int mode = primObj.value("mode").toInt(4);

							GLenum glMode = GL_TRIANGLES;
							switch (mode)
							{
							case 0: glMode = GL_POINTS;         break;
							case 1: glMode = GL_LINES;          break;
							// Loops, strips and fans were expanded to lists by Assimp (see the mapping above).
							case 2: glMode = GL_LINES;          break; // LINE_LOOP
							case 3: glMode = GL_LINES;          break; // LINE_STRIP
							case 4: glMode = GL_TRIANGLES;      break;
							case 5: glMode = GL_TRIANGLES;      break; // TRIANGLE_STRIP
							case 6: glMode = GL_TRIANGLES;      break; // TRIANGLE_FAN
							default: glMode = GL_TRIANGLES;     break;
							}

							const unsigned int aiMeshIndex = aiNodePtr->mMeshes[primIndex];
							_gltfMeshPrimitiveModes[aiMeshIndex] = glMode;
						}
					}
				}
			}
		}

		for (unsigned int childIndex = 0; childIndex < aiNodePtr->mNumChildren; ++childIndex)
			applyNameBasedFallback(aiNodePtr->mChildren[childIndex]);
	};

	applyNameBasedFallback(_scene->mRootNode);
}

void AssImpModelLoader::parseGltfVariants(const QString& gltfPath)
{
	_variantData = GltfVariantData();

	const bool isGLB  = gltfPath.endsWith(".glb",  Qt::CaseInsensitive);
	const bool isGLTF = gltfPath.endsWith(".gltf", Qt::CaseInsensitive);
	if (!isGLB && !isGLTF)
		return;

	// ---- Obtain JSON -------------------------------------------------------
	QJsonDocument doc;
	if (isGLB)
	{
		// Parsed once already by the material pass; see parseGltfPrimitiveModes().
		QVector<QByteArray> cachedBuffers;
		if (!_materialProcessor.fillAnimDataFromCache(gltfPath, doc, cachedBuffers))
		{
			std::vector<uint8_t> glbBinaryBuffer;
			const QString jsonString = MaterialProcessor::extractJsonFromGLB(gltfPath, glbBinaryBuffer, /*readBinaryChunk=*/false);
			if (jsonString.isEmpty())
			{
				qWarning() << "parseGltfVariants: failed to extract JSON from GLB:" << gltfPath;
				return;
			}
			QJsonParseError perr;
			doc = QJsonDocument::fromJson(jsonString.toUtf8(), &perr);
			if (perr.error != QJsonParseError::NoError)
			{
				qWarning() << "parseGltfVariants: JSON parse error:" << perr.errorString();
				return;
			}
		}
	}
	else
	{
		QFile file(gltfPath);
		if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
		{
			qWarning() << "parseGltfVariants: cannot open" << gltfPath;
			return;
		}
		doc = QJsonDocument::fromJson(file.readAll());
		file.close();
	}

	if (!doc.isObject())
		return;

	const QJsonObject root = doc.object();

	// ---- Root-level variant names -----------------------------------------
	const QJsonObject rootExts    = root.value("extensions").toObject();
	const QJsonObject khrVariants = rootExts.value("KHR_materials_variants").toObject();
	const QJsonArray  variantArr  = khrVariants.value("variants").toArray();

	if (variantArr.isEmpty())
		return;  // extension not present or no variants declared

	_variantData.sourceFile = gltfPath;
	for (const QJsonValue& v : variantArr)
		_variantData.variantNames.append(v.toObject().value("name").toString());

	qDebug() << "parseGltfVariants: found" << _variantData.variantNames.size()
	         << "variants in" << gltfPath << ":" << _variantData.variantNames;

	// ---- Per-mesh-primitive mappings (parallel DFS over aiScene + glTF node trees) ---
	// We walk both trees simultaneously so aiNode->mMeshes[] provides the authoritative
	// aiMesh indices. When Assimp merges multiple glTF primitives that share a material
	// into a single aiMesh (e.g. CarConcept mesh 85 with two prims, both mat 28), a
	// counting-only DFS would over-count and map all subsequent variants to wrong meshes.
	const QJsonArray jsonNodes  = root.value("nodes").toArray();
	const QJsonArray jsonMeshes = root.value("meshes").toArray();
	const QJsonArray jsonScenes = root.value("scenes").toArray();

	int sceneIdx = root.value("scene").toInt(0);
	QJsonArray rootNodeIndices;
	if (sceneIdx >= 0 && sceneIdx < jsonScenes.size())
		rootNodeIndices = jsonScenes[sceneIdx].toObject().value("nodes").toArray();

	if (!_scene || !_scene->mRootNode || rootNodeIndices.isEmpty())
		return;

	struct VariantFrame { aiNode* aiNodePtr; int gltfNodeIdx; };
	QVector<VariantFrame> stack;
	stack.reserve(jsonNodes.size());

	aiNode* aiSceneRoot = _scene->mRootNode;
	if (rootNodeIndices.size() == 1)
	{
		int rootGltfIdx = rootNodeIndices[0].toInt();
		QString gltfRootName = (rootGltfIdx >= 0 && rootGltfIdx < jsonNodes.size())
		    ? jsonNodes[rootGltfIdx].toObject().value("name").toString() : QString();
		QString aiRootName   = QString::fromUtf8(aiSceneRoot->mName.C_Str());

		if (aiRootName == gltfRootName || aiSceneRoot->mNumMeshes > 0)
			stack.append({aiSceneRoot, rootGltfIdx});
		else if (aiSceneRoot->mNumMeshes == 0 && aiSceneRoot->mNumChildren == 1)
			stack.append({aiSceneRoot->mChildren[0], rootGltfIdx});
	}
	else
	{
		for (int i = (int)rootNodeIndices.size() - 1; i >= 0; --i)
		{
			if (i < (int)aiSceneRoot->mNumChildren)
				stack.append({aiSceneRoot->mChildren[i], rootNodeIndices[i].toInt()});
		}
	}

	int aiMeshCount = 0; // for logging only

	while (!stack.isEmpty())
	{
		const auto frame     = stack.takeLast();
		aiNode*    aiNodePtr = frame.aiNodePtr;
		const int  nodeIdx   = frame.gltfNodeIdx;

		if (!aiNodePtr || nodeIdx < 0 || nodeIdx >= jsonNodes.size())
			continue;

		const QJsonObject nodeObj = jsonNodes[nodeIdx].toObject();

		// Process this node's mesh primitives before recursing into children.
		if (nodeObj.contains("mesh") && aiNodePtr->mNumMeshes > 0)
		{
			const int meshIdx = nodeObj.value("mesh").toInt(-1);
			if (meshIdx >= 0 && meshIdx < jsonMeshes.size())
			{
				const QJsonArray primitives = jsonMeshes[meshIdx].toObject().value("primitives").toArray();
				aiMeshCount += (int)aiNodePtr->mNumMeshes;

				for (const QJsonValue& primVal : primitives)
				{
					const QJsonObject primObj  = primVal.toObject();
					const QJsonObject primExts = primObj.value("extensions").toObject();
					const QJsonObject khrPrim  = primExts.value("KHR_materials_variants").toObject();
					const QJsonArray  mappings = khrPrim.value("mappings").toArray();

					if (mappings.isEmpty())
						continue;

					const int primMat = primObj.value("material").toInt(0);

					// Find the aiMesh in this node that has primMat as its material.
					// After updateAiSceneWithGltfMaterials() both indices are in glTF space.
					unsigned int targetAiMeshIdx = ~0u;
					for (unsigned int mi = 0; mi < aiNodePtr->mNumMeshes; ++mi)
					{
						unsigned int candidate = aiNodePtr->mMeshes[mi];
						if ((int)_scene->mMeshes[candidate]->mMaterialIndex == primMat)
						{
							targetAiMeshIdx = candidate;
							break;
						}
					}

					if (targetAiMeshIdx == ~0u)
						continue;

					QVector<GltfVariantMapping> primMappings;
					primMappings.reserve(mappings.size());

					for (const QJsonValue& mapVal : mappings)
					{
						const QJsonObject mapObj = mapVal.toObject();
						GltfVariantMapping gvm;
						gvm.materialIndex = mapObj.value("material").toInt(-1);
						const QJsonArray varIdxArr = mapObj.value("variants").toArray();
						gvm.variantIndices.reserve(varIdxArr.size());
						for (const QJsonValue& vi : varIdxArr)
							gvm.variantIndices.append(vi.toInt());
						if (gvm.materialIndex >= 0 && !gvm.variantIndices.isEmpty())
							primMappings.append(gvm);
					}

					if (!primMappings.isEmpty())
						_variantData.meshVariantMappings[targetAiMeshIdx] = primMappings;
				}
			}
		}

		// Push children in reverse order so first child is processed first (pre-order DFS).
		// aiNode children correspond 1:1 with glTF node children in the same order.
		const QJsonArray gltfChildren = nodeObj.value("children").toArray();
		for (int i = (int)gltfChildren.size() - 1; i >= 0; --i)
		{
			if (i < (int)aiNodePtr->mNumChildren)
				stack.append({aiNodePtr->mChildren[i], gltfChildren[i].toInt()});
		}
	}

	qDebug() << "parseGltfVariants: mapped" << _variantData.meshVariantMappings.size()
	         << "primitives with variant overrides (parallel DFS, total aiMesh count:" << aiMeshCount << ")";
}

void AssImpModelLoader::parseSceneAnimations()
{
	_animationData = GltfAnimationData();
	if (!_scene)
		return;

	_animationData.sourceFile = QString::fromStdString(_path);
	if (_scene->mRootNode)
	{
		aiMatrix4x4 rootInverse = _scene->mRootNode->mTransformation;
		rootInverse.Inverse();
		_animationData.rootInverseTransform = rootInverse;
	}

	for (unsigned int meshIndex = 0; meshIndex < _scene->mNumMeshes; ++meshIndex)
	{
		const aiMesh* mesh = _scene->mMeshes[meshIndex];
		if (mesh && mesh->HasBones())
		{
			_animationData.hasSkinning = true;
			break;
		}
	}

	for (unsigned int animIndex = 0; animIndex < _scene->mNumAnimations; ++animIndex)
	{
		const aiAnimation* animation = _scene->mAnimations[animIndex];
		if (!animation)
			continue;

		GltfAnimationClip clip;
		clip.name = QString::fromUtf8(animation->mName.C_Str());
		if (clip.name.isEmpty())
			clip.name = QStringLiteral("Animation %1").arg(animIndex + 1);

		const double ticksPerSecond =
			animation->mTicksPerSecond > 0.0 ? animation->mTicksPerSecond : 25.0;
		clip.durationSeconds = animation->mDuration > 0.0
			? animation->mDuration / ticksPerSecond
			: 0.0;
		clip.hasSkinning = _animationData.hasSkinning;

		for (unsigned int channelIndex = 0; channelIndex < animation->mNumChannels; ++channelIndex)
		{
			const aiNodeAnim* channel = animation->mChannels[channelIndex];
			if (!channel)
				continue;

			if (channel->mNumPositionKeys > 0)
			{
				GltfAnimationChannel animChannel;
				animChannel.targetNodeName = QString::fromUtf8(channel->mNodeName.C_Str());
				animChannel.targetPath = GltfAnimationTargetPath::Translation;
				animChannel.vec3Keys.reserve(channel->mNumPositionKeys);
				for (unsigned int keyIndex = 0; keyIndex < channel->mNumPositionKeys; ++keyIndex)
				{
					const aiVectorKey& key = channel->mPositionKeys[keyIndex];
					animChannel.vec3Keys.append({
						key.mTime / ticksPerSecond,
						QVector3D(key.mValue.x, key.mValue.y, key.mValue.z)
					});
				}
				clip.channels.append(animChannel);
				clip.hasNodeTransforms = true;
			}

			if (channel->mNumRotationKeys > 0)
			{
				GltfAnimationChannel animChannel;
				animChannel.targetNodeName = QString::fromUtf8(channel->mNodeName.C_Str());
				animChannel.targetPath = GltfAnimationTargetPath::Rotation;
				animChannel.quatKeys.reserve(channel->mNumRotationKeys);
				for (unsigned int keyIndex = 0; keyIndex < channel->mNumRotationKeys; ++keyIndex)
				{
					const aiQuatKey& key = channel->mRotationKeys[keyIndex];
					animChannel.quatKeys.append({
						key.mTime / ticksPerSecond,
						QQuaternion(key.mValue.w, key.mValue.x, key.mValue.y, key.mValue.z)
					});
				}
				clip.channels.append(animChannel);
				clip.hasNodeTransforms = true;
			}

			if (channel->mNumScalingKeys > 0)
			{
				GltfAnimationChannel animChannel;
				animChannel.targetNodeName = QString::fromUtf8(channel->mNodeName.C_Str());
				animChannel.targetPath = GltfAnimationTargetPath::Scale;
				animChannel.vec3Keys.reserve(channel->mNumScalingKeys);
				for (unsigned int keyIndex = 0; keyIndex < channel->mNumScalingKeys; ++keyIndex)
				{
					const aiVectorKey& key = channel->mScalingKeys[keyIndex];
					animChannel.vec3Keys.append({
						key.mTime / ticksPerSecond,
						QVector3D(key.mValue.x, key.mValue.y, key.mValue.z)
					});
				}
				clip.channels.append(animChannel);
				clip.hasNodeTransforms = true;
			}
		}

		// Weights of morph targets (the USD importer writes them): one channel per mesh node, every target's weight at each key.
		for (unsigned int channelIndex = 0; channelIndex < animation->mNumMorphMeshChannels; ++channelIndex)
		{
			const aiMeshMorphAnim* channel = animation->mMorphMeshChannels[channelIndex];
			if (!channel || channel->mNumKeys == 0)
				continue;

			GltfAnimationChannel weightChannel;
			weightChannel.targetNodeName = QString::fromUtf8(channel->mName.C_Str());
			weightChannel.targetPath = GltfAnimationTargetPath::Weights;
			weightChannel.weightKeys.reserve(channel->mNumKeys);
			for (unsigned int keyIndex = 0; keyIndex < channel->mNumKeys; ++keyIndex)
			{
				const aiMeshMorphKey& key = channel->mKeys[keyIndex];
				unsigned int targetCount = 0;
				for (unsigned int i = 0; i < key.mNumValuesAndWeights; ++i)
					targetCount = std::max(targetCount, key.mValues[i] + 1);
				GltfAnimationWeightsKey weightKey;
				weightKey.timeSeconds = key.mTime / ticksPerSecond;
				weightKey.values.resize(static_cast<int>(targetCount));
				for (unsigned int i = 0; i < key.mNumValuesAndWeights; ++i)
					weightKey.values[static_cast<int>(key.mValues[i])] = static_cast<float>(key.mWeights[i]);
				weightChannel.weightKeys.append(std::move(weightKey));
			}
			clip.channels.append(weightChannel);
			clip.hasMorphAnimations = true;
		}

		_animationData.clips.append(clip);
	}

	// Only glTF carries the JSON part below (node bindings, visibility, lights, pointers); other formats stop at the aiAnimation clips.
	const QString lowerPath = QString::fromStdString(_path).toLower();
	if (!lowerPath.endsWith(QLatin1String(".gltf")) && !lowerPath.endsWith(QLatin1String(".glb")))
	{
		_animationData.hasNodeAnimations = false;
		_animationData.hasMorphAnimations = false;
		for (const GltfAnimationClip& clip : std::as_const(_animationData.clips))
		{
			_animationData.hasNodeAnimations |= clip.hasNodeTransforms;
			_animationData.hasMorphAnimations |= clip.hasMorphAnimations;
		}
		return;
	}

	QJsonDocument doc;
	QVector<QByteArray> bufferData;
	if (!loadAnimationJsonAndBuffer(QString::fromStdString(_path), doc, bufferData, &_materialProcessor) || !doc.isObject())
		return;

	const QJsonObject root = doc.object();
	const QJsonArray animations = root.value("animations").toArray();
	const QJsonArray accessors = root.value("accessors").toArray();
	const QJsonArray bufferViews = root.value("bufferViews").toArray();
	const QJsonArray nodes = root.value("nodes").toArray();
	const QJsonArray scenes = root.value("scenes").toArray();

	_animationData.nodeVisibilityStates.clear();
	_animationData.lightBindings.clear();
	_animationData.nodeBindings.clear();

	QVector<int> parentIndices(nodes.size(), -1);
	for (int nodeIndex = 0; nodeIndex < nodes.size(); ++nodeIndex)
	{
		const QJsonArray children = nodes.at(nodeIndex).toObject().value("children").toArray();
		for (const QJsonValue& childValue : children)
		{
			const int childIndex = childValue.toInt(-1);
			if (childIndex >= 0 && childIndex < parentIndices.size())
				parentIndices[childIndex] = nodeIndex;
		}
	}

	for (int nodeIndex = 0; nodeIndex < nodes.size(); ++nodeIndex)
	{
		const QJsonObject nodeObj = nodes.at(nodeIndex).toObject();
		const QJsonObject extensions = nodeObj.value("extensions").toObject();

		GltfAnimationNodeVisibilityState nodeState;
		nodeState.nodeIndex = nodeIndex;
		nodeState.parentNodeIndex = parentIndices.value(nodeIndex, -1);
		nodeState.nodeName = nodeObj.value("name").toString();
		nodeState.defaultVisible = extensions.value("KHR_node_visibility").toObject().value("visible").toBool(true);
		_animationData.nodeVisibilityStates.append(nodeState);

		GltfAnimationNodeBinding binding;
		binding.nodeIndex = nodeIndex;
		binding.nodeName = nodeState.nodeName;
		_animationData.nodeBindings.append(binding);

		const QJsonObject lightRef = extensions.value("KHR_lights_punctual").toObject();
		if (lightRef.contains("light"))
		{
			GltfAnimationLightBinding binding;
			binding.parsedLightIndex = _animationData.lightBindings.size();
			binding.lightDefinitionIndex = lightRef.value("light").toInt(-1);
			binding.nodeIndex = nodeIndex;
			binding.nodeName = nodeState.nodeName;
			_animationData.lightBindings.append(binding);
		}
	}

	if (_scene && _scene->mRootNode && !scenes.isEmpty())
	{
		const int sceneIdx = root.value("scene").toInt(0);
		QJsonArray rootNodeIndices;
		if (sceneIdx >= 0 && sceneIdx < scenes.size())
			rootNodeIndices = scenes[sceneIdx].toObject().value("nodes").toArray();

		struct NodeFrame
		{
			aiNode* aiNodePtr;
			int gltfNodeIdx;
			QVector<int> aiChildPath;
		};
		QVector<NodeFrame> stack;
		aiNode* aiRoot = _scene->mRootNode;
		if (rootNodeIndices.size() == 1)
		{
			const int rootGltfIdx = rootNodeIndices[0].toInt();
			const QString gltfRootName = (rootGltfIdx >= 0 && rootGltfIdx < nodes.size())
				? nodes[rootGltfIdx].toObject().value("name").toString() : QString();
			const QString aiRootName = QString::fromUtf8(aiRoot->mName.C_Str());

			if (aiRootName == gltfRootName || aiRoot->mNumMeshes > 0 || aiRoot->mNumChildren == 0)
				stack.append({ aiRoot, rootGltfIdx, {} });
			else if (aiRoot->mNumMeshes == 0 && aiRoot->mNumChildren == 1)
				stack.append({ aiRoot->mChildren[0], rootGltfIdx, { 0 } });
		}
		else
		{
			for (int i = rootNodeIndices.size() - 1; i >= 0; --i)
			{
				if (i < static_cast<int>(aiRoot->mNumChildren))
					stack.append({ aiRoot->mChildren[i], rootNodeIndices[i].toInt(), { i } });
			}
		}

		while (!stack.isEmpty())
		{
			const NodeFrame frame = stack.takeLast();
			if (!frame.aiNodePtr || frame.gltfNodeIdx < 0 || frame.gltfNodeIdx >= nodes.size())
				continue;

			QString aiNodeName = QString::fromUtf8(frame.aiNodePtr->mName.C_Str());
			if (aiNodeName.isEmpty())
			{
				aiNodeName = QStringLiteral("__gltfNode_%1").arg(frame.gltfNodeIdx);
				frame.aiNodePtr->mName = aiString(aiNodeName.toUtf8().constData());
			}
			if (frame.gltfNodeIdx < _animationData.nodeBindings.size())
			{
				_animationData.nodeBindings[frame.gltfNodeIdx].nodeName = aiNodeName;
				_animationData.nodeBindings[frame.gltfNodeIdx].hasAiChildPath = true;
				_animationData.nodeBindings[frame.gltfNodeIdx].aiChildPath = frame.aiChildPath;
			}
			if (frame.gltfNodeIdx < _animationData.nodeVisibilityStates.size())
				_animationData.nodeVisibilityStates[frame.gltfNodeIdx].nodeName = aiNodeName;
			for (GltfAnimationLightBinding& binding : _animationData.lightBindings)
			{
				if (binding.nodeIndex == frame.gltfNodeIdx)
					binding.nodeName = aiNodeName;
			}

			const QJsonArray childIndices = nodes[frame.gltfNodeIdx].toObject().value("children").toArray();
			for (int childOffset = childIndices.size() - 1; childOffset >= 0; --childOffset)
			{
				if (childOffset < static_cast<int>(frame.aiNodePtr->mNumChildren))
				{
					QVector<int> childPath = frame.aiChildPath;
					childPath.append(childOffset);
					stack.append({ frame.aiNodePtr->mChildren[childOffset], childIndices[childOffset].toInt(), childPath });
				}
			}
		}
	}

	for (int animIndex = 0; animIndex < animations.size(); ++animIndex)
	{
		const QJsonObject animationObj = animations.at(animIndex).toObject();
		if (_animationData.clips.size() <= animIndex)
		{
			GltfAnimationClip clip;
			clip.name = animationObj.value("name").toString();
			if (clip.name.isEmpty())
				clip.name = QStringLiteral("Animation %1").arg(animIndex + 1);
			clip.hasSkinning = _animationData.hasSkinning;
			_animationData.clips.append(clip);
		}

		GltfAnimationClip& clip = _animationData.clips[animIndex];
		const QJsonArray samplers = animationObj.value("samplers").toArray();
		const QJsonArray channels = animationObj.value("channels").toArray();
		bool jsonHasPointerTargets = false;
		bool jsonHasNodeTransformTargets = false;

		for (const QJsonValue& channelValue : channels)
		{
			const QJsonObject targetObj = channelValue.toObject().value("target").toObject();
			const QString path = targetObj.value("path").toString();
			if (path == "pointer")
			{
				jsonHasPointerTargets = true;
			}
			else if (path == "translation" || path == "rotation" || path == "scale")
			{
				jsonHasNodeTransformTargets = true;
			}
		}

		if (jsonHasPointerTargets && !jsonHasNodeTransformTargets)
		{
			QVector<GltfAnimationChannel> pointerOnlyChannels;
			pointerOnlyChannels.reserve(clip.channels.size());
			for (const GltfAnimationChannel& channel : std::as_const(clip.channels))
			{
				if (channel.targetPath == GltfAnimationTargetPath::Pointer)
					pointerOnlyChannels.append(channel);
			}
			clip.channels = pointerOnlyChannels;
			clip.hasNodeTransforms = false;
		}

		for (const QJsonValue& channelValue : channels)
		{
			const QJsonObject channelObj = channelValue.toObject();
			const QJsonObject targetObj = channelObj.value("target").toObject();
			const QString targetPath = targetObj.value("path").toString();
			if (targetPath == "translation" || targetPath == "rotation" || targetPath == "scale")
			{
				const int samplerIndex = channelObj.value("sampler").toInt(-1);
				const int nodeIndex = targetObj.value("node").toInt(-1);
				if (samplerIndex < 0 || samplerIndex >= samplers.size() || nodeIndex < 0 || nodeIndex >= nodes.size())
					continue;

				const QJsonObject samplerObj = samplers.at(samplerIndex).toObject();
				const int inputAccessorIndex = samplerObj.value("input").toInt(-1);
				const int outputAccessorIndex = samplerObj.value("output").toInt(-1);
				if (inputAccessorIndex < 0 || outputAccessorIndex < 0)
					continue;

				QVector<float> inputTimes;
				int keyCount = 0;
				if (!readFloatAccessorData(accessors, bufferViews, bufferData, inputAccessorIndex, 1, inputTimes, &keyCount) || keyCount <= 0)
					continue;

				GltfAnimationChannel transformChannel;
				transformChannel.targetNodeIndex = nodeIndex;
				transformChannel.targetNodeName = nodeIndex < _animationData.nodeBindings.size()
					? _animationData.nodeBindings[nodeIndex].nodeName
					: nodes.at(nodeIndex).toObject().value("name").toString();

				if (targetPath == "translation" || targetPath == "scale")
				{
					QVector<float> outputValues;
					int outputCount = 0;
					if (!readFloatAccessorData(accessors, bufferViews, bufferData, outputAccessorIndex, 3, outputValues, &outputCount) ||
						outputCount != keyCount)
					{
						continue;
					}

					transformChannel.targetPath = targetPath == "translation"
						? GltfAnimationTargetPath::Translation
						: GltfAnimationTargetPath::Scale;
					transformChannel.vec3Keys.reserve(keyCount);
					for (int keyIndex = 0; keyIndex < keyCount; ++keyIndex)
					{
						transformChannel.vec3Keys.append({
							inputTimes[keyIndex],
							QVector3D(
								outputValues[keyIndex * 3],
								outputValues[keyIndex * 3 + 1],
								outputValues[keyIndex * 3 + 2])
						});
					}
				}
				else
				{
					QVector<float> outputValues;
					int outputCount = 0;
					if (!readFloatAccessorData(accessors, bufferViews, bufferData, outputAccessorIndex, 4, outputValues, &outputCount) ||
						outputCount != keyCount)
					{
						continue;
					}

					transformChannel.targetPath = GltfAnimationTargetPath::Rotation;
					transformChannel.quatKeys.reserve(keyCount);
					for (int keyIndex = 0; keyIndex < keyCount; ++keyIndex)
					{
						transformChannel.quatKeys.append({
							inputTimes[keyIndex],
							QQuaternion(
								outputValues[keyIndex * 4 + 3],
								outputValues[keyIndex * 4],
								outputValues[keyIndex * 4 + 1],
								outputValues[keyIndex * 4 + 2]).normalized()
						});
					}
				}

				if (!inputTimes.isEmpty())
					clip.durationSeconds = std::max(clip.durationSeconds, static_cast<double>(inputTimes.back()));
				clip.hasNodeTransforms = true;
				clip.channels.append(transformChannel);
				continue;
			}
			if (targetPath == "weights")
			{
				const int samplerIndex = channelObj.value("sampler").toInt(-1);
				if (samplerIndex < 0 || samplerIndex >= samplers.size())
					continue;

				const int nodeIndex = targetObj.value("node").toInt(-1);
				if (nodeIndex < 0 || nodeIndex >= nodes.size())
					continue;

				const QJsonObject samplerObj = samplers.at(samplerIndex).toObject();
				const int inputAccessorIndex = samplerObj.value("input").toInt(-1);
				const int outputAccessorIndex = samplerObj.value("output").toInt(-1);
				if (inputAccessorIndex < 0 || outputAccessorIndex < 0)
					continue;

				QVector<float> inputTimes;
				int keyCount = 0;
				if (!readFloatAccessorData(accessors, bufferViews, bufferData, inputAccessorIndex, 1, inputTimes, &keyCount) || keyCount <= 0)
					continue;

				QVector<float> outputValues;
				int outputCount = 0;
				if (!readFloatAccessorData(accessors, bufferViews, bufferData, outputAccessorIndex, 1, outputValues, &outputCount) || outputCount <= 0)
					continue;

				if (outputCount % keyCount != 0)
					continue;

				const int weightsPerKey = outputCount / keyCount;
				GltfAnimationChannel weightChannel;
				weightChannel.targetPath = GltfAnimationTargetPath::Weights;
				weightChannel.targetNodeIndex = nodeIndex;
				weightChannel.targetNodeName = nodeIndex < _animationData.nodeBindings.size()
					? _animationData.nodeBindings[nodeIndex].nodeName
					: nodes.at(nodeIndex).toObject().value("name").toString();
				weightChannel.weightKeys.reserve(keyCount);

				for (int keyIndex = 0; keyIndex < keyCount; ++keyIndex)
				{
					GltfAnimationWeightsKey key;
					key.timeSeconds = inputTimes[keyIndex];
					key.values.reserve(weightsPerKey);
					for (int weightIndex = 0; weightIndex < weightsPerKey; ++weightIndex)
						key.values.append(outputValues[keyIndex * weightsPerKey + weightIndex]);
					weightChannel.weightKeys.append(std::move(key));
				}

				if (!inputTimes.isEmpty())
					clip.durationSeconds = std::max(clip.durationSeconds, static_cast<double>(inputTimes.back()));
				clip.hasMorphAnimations = true;
				clip.channels.append(weightChannel);
				continue;
			}
			if (targetPath != "pointer")
				continue;

			const int samplerIndex = channelObj.value("sampler").toInt(-1);
			if (samplerIndex < 0 || samplerIndex >= samplers.size())
				continue;

			const QString pointer = targetObj.value("extensions").toObject()
				.value("KHR_animation_pointer").toObject()
				.value("pointer").toString();
			if (pointer.isEmpty())
				continue;

			int materialIndex = -1;
			GltfAnimationTextureTarget textureTarget = GltfAnimationTextureTarget::Unknown;
			GltfAnimationPointerProperty pointerProperty = GltfAnimationPointerProperty::None;
			const QJsonObject samplerObj = samplers.at(samplerIndex).toObject();
			const int inputAccessorIndex = samplerObj.value("input").toInt(-1);
			const int outputAccessorIndex = samplerObj.value("output").toInt(-1);
			if (inputAccessorIndex < 0 || outputAccessorIndex < 0)
				continue;

			QVector<float> inputTimes;
			int keyCount = 0;
			if (!readFloatAccessorData(accessors, bufferViews, bufferData, inputAccessorIndex, 1, inputTimes, &keyCount) || keyCount <= 0)
				continue;

			GltfAnimationChannel pointerChannel;
			pointerChannel.targetPath = GltfAnimationTargetPath::Pointer;
			pointerChannel.targetPointer = pointer;
			if (decodeAnimationPointerTarget(pointer, materialIndex, textureTarget, pointerProperty))
			{
				pointerChannel.pointerTargetKind = GltfAnimationPointerTargetKind::MaterialTextureTransform;
				pointerChannel.targetMaterialIndex = materialIndex;
				pointerChannel.textureTarget = textureTarget;
				pointerChannel.pointerProperty = pointerProperty;

				if (pointerProperty == GltfAnimationPointerProperty::Rotation)
				{
					QVector<float> outputValues;
					int outputCount = 0;
					if (!readFloatAccessorData(accessors, bufferViews, bufferData, outputAccessorIndex, 1, outputValues, &outputCount) ||
						outputCount != keyCount)
					{
						continue;
					}

					pointerChannel.floatKeys.reserve(keyCount);
					for (int keyIndex = 0; keyIndex < keyCount; ++keyIndex)
					{
						pointerChannel.floatKeys.append({
							inputTimes[keyIndex],
							outputValues[keyIndex]
						});
					}
				}
				else
				{
					QVector<float> outputValues;
					int outputCount = 0;
					if (!readFloatAccessorData(accessors, bufferViews, bufferData, outputAccessorIndex, 2, outputValues, &outputCount) ||
						outputCount != keyCount)
					{
						continue;
					}

					pointerChannel.vec2Keys.reserve(keyCount);
					for (int keyIndex = 0; keyIndex < keyCount; ++keyIndex)
					{
						pointerChannel.vec2Keys.append({
							inputTimes[keyIndex],
							QVector2D(outputValues[keyIndex * 2], outputValues[keyIndex * 2 + 1])
						});
					}
				}
			}
			else if (decodeMaterialFactorPointerTarget(pointer, materialIndex, pointerProperty))
			{
				QVector<float> outputValues;
				int outputCount = 0;
				if (!readFloatAccessorData(accessors, bufferViews, bufferData, outputAccessorIndex, 4, outputValues, &outputCount) ||
					outputCount != keyCount)
				{
					continue;
				}

				pointerChannel.pointerTargetKind = GltfAnimationPointerTargetKind::MaterialTextureTransform;
				pointerChannel.targetMaterialIndex = materialIndex;
				pointerChannel.pointerProperty = pointerProperty;
				pointerChannel.vec4Keys.reserve(keyCount);
				for (int keyIndex = 0; keyIndex < keyCount; ++keyIndex)
				{
					pointerChannel.vec4Keys.append({
						inputTimes[keyIndex],
						QVector4D(
							outputValues[keyIndex * 4],
							outputValues[keyIndex * 4 + 1],
							outputValues[keyIndex * 4 + 2],
							outputValues[keyIndex * 4 + 3])
					});
				}
			}
			else
			{
				int nodeIndex = -1;
				if (!decodeNodeVisibilityPointerTarget(pointer, nodeIndex) || nodeIndex >= nodes.size())
					continue;

				QVector<float> outputValues;
				int outputCount = 0;
				if (!readScalarAccessorDataAsFloats(accessors, bufferViews, bufferData, outputAccessorIndex, outputValues, &outputCount) ||
					outputCount != keyCount)
				{
					continue;
				}

				pointerChannel.pointerTargetKind = GltfAnimationPointerTargetKind::NodeVisibility;
				pointerChannel.pointerProperty = GltfAnimationPointerProperty::Visibility;
				pointerChannel.targetNodeIndex = nodeIndex;
				pointerChannel.targetNodeName = nodes.at(nodeIndex).toObject().value("name").toString();
				pointerChannel.boolKeys.reserve(keyCount);
				for (int keyIndex = 0; keyIndex < keyCount; ++keyIndex)
				{
					pointerChannel.boolKeys.append({
						inputTimes[keyIndex],
						outputValues[keyIndex] >= 0.5f
					});
				}
			}

			if (!inputTimes.isEmpty())
				clip.durationSeconds = std::max(clip.durationSeconds, static_cast<double>(inputTimes.back()));
			clip.hasPointerAnimations = true;
			clip.channels.append(pointerChannel);
		}

		// The channels taken from Assimp above name their node only by string. A glTF may repeat a node name (instanced
		// sub-assemblies), and a name resolves to the first node carrying it, so such a channel would pose the wrong node and
		// overwrite its static translation. The index-based channels read from the JSON cover the same nodes exactly.
		QHash<QString, int> nodeNameCount;
		for (const GltfAnimationNodeBinding& nodeBinding : std::as_const(_animationData.nodeBindings))
			++nodeNameCount[nodeBinding.nodeName];
		QVector<GltfAnimationChannel> unambiguousChannels;
		unambiguousChannels.reserve(clip.channels.size());
		for (const GltfAnimationChannel& animChannel : std::as_const(clip.channels))
		{
			const bool nodeTransform = animChannel.targetPath == GltfAnimationTargetPath::Translation ||
				animChannel.targetPath == GltfAnimationTargetPath::Rotation ||
				animChannel.targetPath == GltfAnimationTargetPath::Scale;
			if (nodeTransform && animChannel.targetNodeIndex < 0 && nodeNameCount.value(animChannel.targetNodeName) > 1)
				continue;
			unambiguousChannels.append(animChannel);
		}
		clip.channels = unambiguousChannels;
	}

	_animationData.hasNodeAnimations = false;
	_animationData.hasMorphAnimations = false;
	_animationData.hasPointerAnimations = false;
	for (const GltfAnimationClip& clip : std::as_const(_animationData.clips))
	{
		_animationData.hasNodeAnimations |= clip.hasNodeTransforms;
		_animationData.hasMorphAnimations |= clip.hasMorphAnimations;
		_animationData.hasPointerAnimations |= clip.hasPointerAnimations;
	}
}

// ---------------------------------------------------------------------------
// parseSceneCameras
//
// Populates _cameraData from aiScene::mCameras[].  Each aiCamera entry gives
// us the projection parameters (FOV, clip planes, ortho extents) and a node
// name.  The world-space position and orientation are derived by accumulating
// the transform chain from the scene root down to the matching node.
//
// glTF cameras look along the node's local -Z axis with +Y as up.
// ---------------------------------------------------------------------------

namespace
{
// Recursively find the node with the given name and accumulate its world
// transform.  Returns true and sets 'result' when found.
bool findNodeWorldTransform(const aiNode*       node,
                            const aiString&     targetName,
                            const aiMatrix4x4&  parentTransform,
                            aiMatrix4x4&        result)
{
    if (!node)
        return false;

    const aiMatrix4x4 worldTransform = parentTransform * node->mTransformation;

    if (node->mName == targetName)
    {
        result = worldTransform;
        return true;
    }

    for (unsigned int i = 0; i < node->mNumChildren; ++i)
    {
        if (findNodeWorldTransform(node->mChildren[i], targetName, worldTransform, result))
            return true;
    }
    return false;
}
} // anonymous namespace

void AssImpModelLoader::parseSceneCameras()
{
    _cameraData = GltfCameraData();

    if (!_scene || _scene->mNumCameras == 0)
        return;

    _cameraData.sourceFile = QString::fromStdString(_path);

    struct CameraNodeBinding
    {
        int nodeIndex = -1;
        int cameraIndex = -1;
        QVector<int> aiChildPath;
        aiMatrix4x4 worldTransform;
        bool hasWorldTransform = false;
    };
    QVector<CameraNodeBinding> cameraBindingsByOrdinal;
    QJsonArray cameraDefs;
    if (_scene->mRootNode)
    {
        QJsonDocument doc;
        QVector<QByteArray> bufferData;
        if (loadAnimationJsonAndBuffer(QString::fromStdString(_path), doc, bufferData, &_materialProcessor) && doc.isObject())
        {
            const QJsonObject root = doc.object();
            const QJsonArray nodes = root.value("nodes").toArray();
            const QJsonArray scenes = root.value("scenes").toArray();
            cameraDefs = root.value("cameras").toArray();

            const int sceneIdx = root.value("scene").toInt(0);
            QJsonArray rootNodeIndices;
            if (sceneIdx >= 0 && sceneIdx < scenes.size())
                rootNodeIndices = scenes[sceneIdx].toObject().value("nodes").toArray();

            struct NodeFrame
            {
                aiNode* aiNodePtr;
                int gltfNodeIdx;
                QVector<int> aiChildPath;
                aiMatrix4x4 worldTransform;
            };
            QVector<NodeFrame> stack;
            aiNode* aiRoot = _scene->mRootNode;

            if (rootNodeIndices.size() == 1)
            {
                const int rootGltfIdx = rootNodeIndices[0].toInt();
                const QString gltfRootName = (rootGltfIdx >= 0 && rootGltfIdx < nodes.size())
                    ? nodes[rootGltfIdx].toObject().value("name").toString() : QString();
                const QString aiRootName = QString::fromUtf8(aiRoot->mName.C_Str());

                if (aiRootName == gltfRootName || aiRoot->mNumMeshes > 0 || aiRoot->mNumChildren == 0)
                    stack.append({ aiRoot, rootGltfIdx, {}, aiRoot->mTransformation });
                else if (aiRoot->mNumMeshes == 0 && aiRoot->mNumChildren == 1)
                    stack.append({ aiRoot->mChildren[0], rootGltfIdx, { 0 }, aiRoot->mTransformation * aiRoot->mChildren[0]->mTransformation });
            }
            else
            {
                for (int i = rootNodeIndices.size() - 1; i >= 0; --i)
                {
                    if (i < static_cast<int>(aiRoot->mNumChildren))
                        stack.append({ aiRoot->mChildren[i], rootNodeIndices[i].toInt(), { i }, aiRoot->mTransformation * aiRoot->mChildren[i]->mTransformation });
                }
            }

            while (!stack.isEmpty())
            {
                const NodeFrame frame = stack.takeLast();
                if (!frame.aiNodePtr || frame.gltfNodeIdx < 0 || frame.gltfNodeIdx >= nodes.size())
                    continue;

                const QJsonObject nodeObj = nodes[frame.gltfNodeIdx].toObject();
                if (nodeObj.contains("camera"))
                {
                    CameraNodeBinding binding;
                    binding.nodeIndex = frame.gltfNodeIdx;
                    binding.cameraIndex = nodeObj.value("camera").toInt(-1);
                    binding.aiChildPath = frame.aiChildPath;
                    binding.worldTransform = frame.worldTransform;
                    binding.hasWorldTransform = true;
                    cameraBindingsByOrdinal.append(binding);
                }

                const QJsonArray childIndices = nodeObj.value("children").toArray();
                for (int childOffset = childIndices.size() - 1; childOffset >= 0; --childOffset)
                {
                    if (childOffset < static_cast<int>(frame.aiNodePtr->mNumChildren))
                    {
                        QVector<int> childPath = frame.aiChildPath;
                        childPath.append(childOffset);
                        aiNode* childNode = frame.aiNodePtr->mChildren[childOffset];
                        stack.append({ childNode,
                                       childIndices[childOffset].toInt(),
                                       childPath,
                                       frame.worldTransform * childNode->mTransformation });
                    }
                }
            }
        }
    }

    for (unsigned int i = 0; i < _scene->mNumCameras; ++i)
    {
        const aiCamera* cam = _scene->mCameras[i];
        if (!cam)
            continue;

        GltfCameraEntry entry;
        entry.name     = QString::fromUtf8(cam->mName.C_Str());
        // Imported glTF camera poses are already authored in the same scene
        // space as the preserved node-transform hierarchy, so they should be
        // applied directly.  Model-transform compensation is reserved for
        // MVF-restored cameras that were saved after user-driven global
        // model transforms.
        entry.needsModelTransformCompensation = false;
        // Assimp's glTF2 importer sets aiCamera::mName to the scene-node name
        // that references the camera.  That node name is the key used by the
        // animation runtime's worldTransforms map, so store it directly.
        entry.nodeName = entry.name;
        if (static_cast<int>(i) < cameraBindingsByOrdinal.size())
        {
            const CameraNodeBinding& binding = cameraBindingsByOrdinal.at(static_cast<int>(i));
            entry.nodeIndex = binding.nodeIndex;
            entry.aiChildPath = binding.aiChildPath;
            entry.hasAiChildPath = !entry.aiChildPath.isEmpty();

            if (binding.cameraIndex >= 0 && binding.cameraIndex < cameraDefs.size())
            {
                const QJsonObject cameraObj = cameraDefs.at(binding.cameraIndex).toObject();
                const QString type = cameraObj.value("type").toString();
                if (type == QLatin1String("orthographic"))
                {
                    entry.type = GltfCameraType::Orthographic;
                    const QJsonObject orthoObj = cameraObj.value("orthographic").toObject();
                    entry.xMag = static_cast<float>(orthoObj.value("xmag").toDouble(entry.xMag));
                    entry.yMag = static_cast<float>(orthoObj.value("ymag").toDouble(entry.yMag));
                    entry.zNear = static_cast<float>(orthoObj.value("znear").toDouble(entry.zNear));
                    entry.zFar = static_cast<float>(orthoObj.value("zfar").toDouble(entry.zFar));
                }
                else
                {
                    entry.type = GltfCameraType::Perspective;
                    const QJsonObject perspObj = cameraObj.value("perspective").toObject();
                    entry.fovYRadians = static_cast<float>(perspObj.value("yfov").toDouble(entry.fovYRadians));
                    entry.zNear = static_cast<float>(perspObj.value("znear").toDouble(entry.zNear));
                    entry.zFar = static_cast<float>(perspObj.value("zfar").toDouble(entry.zFar));
                }
            }
            else if (cam->mOrthographicWidth > 0.0f)
            {
                entry.type  = GltfCameraType::Orthographic;
                entry.xMag  = cam->mOrthographicWidth;
                entry.yMag  = (cam->mAspect > 0.0f)
                            ? cam->mOrthographicWidth / cam->mAspect
                            : cam->mOrthographicWidth;
                entry.zNear = cam->mClipPlaneNear;
                entry.zFar  = cam->mClipPlaneFar;
            }
            else
            {
                entry.type = GltfCameraType::Perspective;
                entry.fovYRadians = cam->mHorizontalFOV;
                entry.zNear = cam->mClipPlaneNear;
                entry.zFar  = cam->mClipPlaneFar;
            }
        }
        else
        {
            if (cam->mOrthographicWidth > 0.0f)
            {
                entry.type  = GltfCameraType::Orthographic;
                entry.xMag  = cam->mOrthographicWidth;
                entry.yMag  = (cam->mAspect > 0.0f)
                            ? cam->mOrthographicWidth / cam->mAspect
                            : cam->mOrthographicWidth;
            }
            else
            {
                entry.type = GltfCameraType::Perspective;
                entry.fovYRadians = cam->mHorizontalFOV;
            }
            entry.zNear = cam->mClipPlaneNear;
            entry.zFar  = cam->mClipPlaneFar;
        }

        aiMatrix4x4 worldMat;
        bool hasWorldMat = false;
        if (static_cast<int>(i) < cameraBindingsByOrdinal.size())
        {
            const CameraNodeBinding& binding = cameraBindingsByOrdinal.at(static_cast<int>(i));
            if (binding.hasWorldTransform)
            {
                worldMat = binding.worldTransform;
                hasWorldMat = true;
            }
        }

        // Fallback for non-glTF or malformed bindings.
        if (!hasWorldMat)
        {
            aiMatrix4x4 identity;
            hasWorldMat = findNodeWorldTransform(_scene->mRootNode, cam->mName, identity, worldMat);
        }

        if (hasWorldMat)
        {
            // World position = translation component of the 4×4 matrix
            entry.worldPosition = QVector3D(worldMat.a4, worldMat.b4, worldMat.c4);

            // glTF cameras look along -Z in local space; +Y is up.
            // Rotate these local vectors by the world rotation (3×3 submatrix).
            aiMatrix3x3 rot(worldMat);
            aiVector3D localForward(0.0f, 0.0f, -1.0f);
            aiVector3D localUp(0.0f, 1.0f, 0.0f);
            aiVector3D worldForward = (rot * localForward).Normalize();
            aiVector3D worldUp      = (rot * localUp).Normalize();

            entry.worldDirection = QVector3D(worldForward.x, worldForward.y, worldForward.z);
            entry.worldUp        = QVector3D(worldUp.x,      worldUp.y,      worldUp.z);
        }
        else
        {
            qWarning() << "parseSceneCameras: node not found for camera" << entry.name;
            // Use defaults: looking along -Z from the origin
        }

        _cameraData.cameras.append(entry);
        qDebug() << "parseSceneCameras: camera" << entry.name
                 << "pos" << entry.worldPosition
                 << "dir" << entry.worldDirection
                 << (entry.type == GltfCameraType::Perspective
                     ? QString("fovY=%1°").arg(qRadiansToDegrees(entry.fovYRadians), 0, 'f', 1)
                     : QString("ortho xMag=%1").arg(entry.xMag));
    }

    qDebug() << "parseSceneCameras: found" << _cameraData.cameras.size()
             << "camera(s) in" << _cameraData.sourceFile;
}

void AssImpModelLoader::updateAiSceneWithGltfMaterials(const QString& gltfPath, aiScene* scene)
{
	if (!scene || scene->mNumMaterials == 0)
		return;

	bool isGLB = gltfPath.endsWith(".glb", Qt::CaseInsensitive);
	bool isGLTF = gltfPath.endsWith(".gltf", Qt::CaseInsensitive);

	if (!isGLB && !isGLTF)
		return;

	QJsonDocument doc;

	// ===== READ GLTF JSON =====
	if (isGLB)
	{
		std::vector<uint8_t> glbBinaryBuffer;
		QString jsonString = MaterialProcessor::extractJsonFromGLB(gltfPath, glbBinaryBuffer);
		if (jsonString.isEmpty())
			return;

		doc = QJsonDocument::fromJson(jsonString.toUtf8());

		// Seed the per-instance cache so loadAnimationJsonAndBuffer and
		// processGltf2CoreAndExtensions can skip redundant file reads for every mesh.
		_materialProcessor.seedGlbCacheIfAbsent(gltfPath, doc, glbBinaryBuffer);
	}
	else
	{
		QFile file(gltfPath);
		if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
			return;

		doc = QJsonDocument::fromJson(file.readAll());
		file.close();
	}

	if (!doc.isObject())
		return;

	QJsonObject root = doc.object();
	QJsonArray gltfMaterials = root["materials"].toArray();
	const QJsonArray jsonNodes = root["nodes"].toArray();
	const QJsonArray jsonMeshes = root["meshes"].toArray();
	const QJsonArray jsonScenes = root["scenes"].toArray();

	if (gltfMaterials.isEmpty())
		return;

	int gltfMatCount = static_cast<int>(gltfMaterials.size());
	int aiMatCount   = static_cast<int>(scene->mNumMaterials);

	// ===== BUILD NAME→GLTF INDEX MAP =====
	// Unique glTF material names are safe fallbacks when primitive provenance is
	// unavailable. They must not override authoritative primitive-derived data.
	QMap<QString, int> nameToGltfIdx;
	QMap<QString, int> nameUseCount;
	for (int i = 0; i < gltfMatCount; ++i)
	{
		QString name = gltfMaterials[i].toObject()["name"].toString();
		if (name.isEmpty())
			continue;

		nameUseCount[name] += 1;
		if (!nameToGltfIdx.contains(name))
			nameToGltfIdx.insert(name, i);
	}

	// Unique glTF mesh names provide a second provenance layer for assets where
	// aiNode/glTF-node traversal cannot be aligned directly, but aiMesh names
	// still preserve source mesh identity (for example "tower00" or "car-12-1").
	QMap<QString, int> meshNameUseCount;
	QMap<QString, int> meshNameToUniqueIndex;
	for (int i = 0; i < jsonMeshes.size(); ++i)
	{
		const QString name = jsonMeshes.at(i).toObject().value("name").toString();
		if (name.isEmpty())
			continue;

		meshNameUseCount[name] += 1;
		if (!meshNameToUniqueIndex.contains(name))
			meshNameToUniqueIndex.insert(name, i);
	}
	for (auto it = meshNameToUniqueIndex.begin(); it != meshNameToUniqueIndex.end(); )
	{
		if (meshNameUseCount.value(it.key()) != 1)
			it = meshNameToUniqueIndex.erase(it);
		else
			++it;
	}

	// ===== BUILD AI-MESH → GLTF MATERIAL PROVENANCE =====
	// Follow the Khronos viewer's correctness model: the glTF primitive owns the
	// default material, and variants only override that primitive-local index.
	// Our job is to reconstruct that primitive→material identity before Assimp's
	// compact material slots are treated as authoritative.
	std::map<int, int> aiMeshToGltfMaterial;

	struct MaterialFrame { aiNode* aiNodePtr; int gltfNodeIdx; };
	QVector<MaterialFrame> stack;
	stack.reserve(jsonNodes.size());

	int rootSceneIndex = root.value("scene").toInt(0);
	QJsonArray rootNodeIndices;
	if (rootSceneIndex >= 0 && rootSceneIndex < jsonScenes.size())
		rootNodeIndices = jsonScenes[rootSceneIndex].toObject().value("nodes").toArray();

	if (_scene && _scene->mRootNode && !rootNodeIndices.isEmpty())
	{
		aiNode* aiSceneRoot = _scene->mRootNode;
		if (rootNodeIndices.size() == 1)
		{
			const int rootGltfIdx = rootNodeIndices[0].toInt();
			const QString gltfRootName = (rootGltfIdx >= 0 && rootGltfIdx < jsonNodes.size())
				? jsonNodes[rootGltfIdx].toObject().value("name").toString()
				: QString();
			const QString aiRootName = QString::fromUtf8(aiSceneRoot->mName.C_Str());

			if (aiRootName == gltfRootName || aiSceneRoot->mNumMeshes > 0)
				stack.append({ aiSceneRoot, rootGltfIdx });
			else if (aiSceneRoot->mNumMeshes == 0 && aiSceneRoot->mNumChildren == 1)
				stack.append({ aiSceneRoot->mChildren[0], rootGltfIdx });
		}
		else
		{
			for (int i = static_cast<int>(rootNodeIndices.size()) - 1; i >= 0; --i)
			{
				if (i < static_cast<int>(aiSceneRoot->mNumChildren))
					stack.append({ aiSceneRoot->mChildren[i], rootNodeIndices[i].toInt() });
			}
		}
	}

	while (!stack.isEmpty())
	{
		const MaterialFrame frame = stack.takeLast();
		aiNode* aiNodePtr = frame.aiNodePtr;
		const int nodeIdx = frame.gltfNodeIdx;

		if (!aiNodePtr || nodeIdx < 0 || nodeIdx >= jsonNodes.size())
			continue;

		const QJsonObject nodeObj = jsonNodes[nodeIdx].toObject();
		if (nodeObj.contains("mesh") && aiNodePtr->mNumMeshes > 0)
		{
			const int gltfMeshIdx = nodeObj.value("mesh").toInt(-1);
			if (gltfMeshIdx >= 0 && gltfMeshIdx < jsonMeshes.size())
			{
				const QJsonArray primitives =
					jsonMeshes[gltfMeshIdx].toObject().value("primitives").toArray();

				// Exact positional pairing is the safest path when Assimp preserved
				// the primitive list length for this node.
				if (primitives.size() == static_cast<int>(aiNodePtr->mNumMeshes))
				{
					for (int primIndex = 0; primIndex < primitives.size(); ++primIndex)
					{
						const QJsonObject primObj = primitives.at(primIndex).toObject();
						const int primMat = primObj.contains("material")
							? primObj.value("material").toInt(-1)
							: -1;
						const unsigned int aiMeshIdx = aiNodePtr->mMeshes[primIndex];
						aiMeshToGltfMaterial[static_cast<int>(aiMeshIdx)] = primMat;
					}
				}
			}
		}

		const QJsonArray gltfChildren = nodeObj.value("children").toArray();
		for (int i = static_cast<int>(gltfChildren.size()) - 1; i >= 0; --i)
		{
			if (i < static_cast<int>(aiNodePtr->mNumChildren))
				stack.append({ aiNodePtr->mChildren[i], gltfChildren[i].toInt() });
		}
	}

	// Assimp often preserves merged primitive provenance in aiMesh::mName
	// (for example "meshes[0]-81.meshes[0]-83..."). Use it to recover the
	// authoritative glTF material for merged meshes.
	for (unsigned int meshIdx = 0; meshIdx < scene->mNumMeshes; ++meshIdx)
	{
		if (aiMeshToGltfMaterial.find(static_cast<int>(meshIdx)) != aiMeshToGltfMaterial.end())
			continue;

		const QString directMeshName = QString::fromUtf8(scene->mMeshes[meshIdx]->mName.C_Str());
		int resolvedMaterial = -1;
		if (resolveSingleGltfMaterialFromMeshName(
			directMeshName,
			jsonMeshes,
			meshNameToUniqueIndex,
			resolvedMaterial))
		{
			aiMeshToGltfMaterial[static_cast<int>(meshIdx)] = resolvedMaterial;
			continue;
		}

		const QVector<GltfPrimitiveReference> refs = parsePrimitiveReferencesFromMeshName(directMeshName);
		if (refs.isEmpty())
			continue;

		resolvedMaterial = -1;
		if (resolveSingleGltfMaterialFromPrimitiveRefs(refs, jsonMeshes, resolvedMaterial))
		{
			aiMeshToGltfMaterial[static_cast<int>(meshIdx)] = resolvedMaterial;
		}
	}

	// ===== BUILD COMPACT→GLTF INDEX MAPPING =====
	// Derive compact aiMaterial slots from the meshes that referenced them before
	// reindexing. This preserves the glTF material identity used by variants and export.
	std::map<int, QSet<int>> compactMatCandidates;
	for (unsigned int meshIdx = 0; meshIdx < scene->mNumMeshes; ++meshIdx)
	{
		const auto meshMatIt = aiMeshToGltfMaterial.find(static_cast<int>(meshIdx));
		if (meshMatIt == aiMeshToGltfMaterial.end())
			continue;

		int compactMatIdx = static_cast<int>(scene->mMeshes[meshIdx]->mMaterialIndex);
		const auto savedIt = _meshIndexToOriginalMaterialIndex.find(static_cast<int>(meshIdx));
		if (savedIt != _meshIndexToOriginalMaterialIndex.end())
			compactMatIdx = savedIt->second;

		compactMatCandidates[compactMatIdx].insert(meshMatIt->second);
	}

	_aiMatToGltfMat.clear();
	for (int aiIdx = 0; aiIdx < aiMatCount; ++aiIdx)
	{
		int resolvedGltfIdx = -1;

		const auto compactIt = compactMatCandidates.find(aiIdx);
		if (compactIt != compactMatCandidates.end())
		{
			const QSet<int>& candidates = compactIt->second;
			if (candidates.size() == 1)
			{
				resolvedGltfIdx = *candidates.constBegin();
			}
			else if (!candidates.isEmpty())
			{
				qWarning() << "updateAiSceneWithGltfMaterials: compact aiMaterial" << aiIdx
				           << "maps to multiple glTF materials (count =" << candidates.size() << ")"
				           << "- keeping fallback resolution";
			}
		}

		// Fallback 1: unique material-name match.
		if (resolvedGltfIdx < 0)
		{
			aiString aiName;
			scene->mMaterials[aiIdx]->Get(AI_MATKEY_NAME, aiName);
			const QString name = QString::fromUtf8(aiName.C_Str());
			const auto nameIt = nameToGltfIdx.find(name);
			if (!name.isEmpty() &&
				nameIt != nameToGltfIdx.end() &&
				nameUseCount.value(name) == 1)
			{
				resolvedGltfIdx = nameIt.value();
			}
		}

		// Fallback 2: identity only when it stays inside glTF material space.
		if (resolvedGltfIdx < 0 && aiIdx < gltfMatCount)
			resolvedGltfIdx = aiIdx;

		_aiMatToGltfMat[aiIdx] = resolvedGltfIdx;
	}

	// ===== REINDEX MATERIAL ARRAY TO GLTF ORDER =====
	// Create an array of size gltfMatCount where reindexed[i] = glTF material[i].
	// Start by creating stub aiMaterials (name only) for all gltfMatCount slots,
	// then overwrite each slot with the actual Assimp-loaded aiMaterial.
	aiMaterial** reindexed = new aiMaterial*[gltfMatCount];
	std::vector<bool> slotFilled(gltfMatCount, false);

	for (int i = 0; i < gltfMatCount; ++i)
	{
		aiMaterial* stub = new aiMaterial();
		QString matName = gltfMaterials[i].toObject()["name"].toString(
			QString("material_%1").arg(i));
		aiString sn(matName.toStdString());
		stub->AddProperty(&sn, AI_MATKEY_NAME);
		reindexed[i] = stub;
	}

	// Place each compact aiMaterial at its correct glTF index position.
	for (int aiIdx = 0; aiIdx < aiMatCount; ++aiIdx)
	{
		int gltfIdx = _aiMatToGltfMat[aiIdx];
		if (gltfIdx >= 0 && gltfIdx < gltfMatCount && !slotFilled[gltfIdx])
		{
			delete reindexed[gltfIdx];                  // free the stub
			reindexed[gltfIdx] = scene->mMaterials[aiIdx];
			slotFilled[gltfIdx] = true;
		}
		else
		{
			// Duplicate name or out-of-range — the original aiMaterial is no longer needed.
			delete scene->mMaterials[aiIdx];
		}
	}

	// ===== UPDATE MESH MATERIAL REFERENCES TO GLTF INDICES =====
	for (unsigned int m = 0; m < scene->mNumMeshes; ++m)
	{
		aiMesh* mesh = scene->mMeshes[m];
		auto it = _aiMatToGltfMat.find(static_cast<int>(mesh->mMaterialIndex));
		if (it != _aiMatToGltfMat.end())
			mesh->mMaterialIndex = static_cast<unsigned int>(it->second);
	}

	// ===== REPLACE SCENE MATERIAL ARRAY =====
	delete[] scene->mMaterials;
	scene->mMaterials    = reindexed;
	scene->mNumMaterials = static_cast<unsigned int>(gltfMatCount);

	qDebug() << "updateAiSceneWithGltfMaterials: Reindexed" << aiMatCount
	         << "compact materials into" << gltfMatCount << "glTF-indexed slots"
	         << "(provenance mapped meshes:" << aiMeshToGltfMaterial.size() << ")";
}
