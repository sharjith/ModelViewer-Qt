#pragma once

// USD export core (research/usd/USD_RESEARCH.md, section 4.4, steps U5 and U6): an aiScene becomes a USD stage written as .usda (text) or
// .usdc (binary crate) with OpenUSD, optionally packed into a .usdz.
//
// Plain C++ on purpose: no Qt, no pxr include (pxr and the Qt keyword macros clash, see UsdRuntime.h). The Qt side is UsdWriter.
// Only call write() after UsdRuntime::available() said yes.
//
// What is written: the node tree as Xform prims (xformOp:transform), every mesh as a Mesh prim with points, face counts and indices,
// normals, the first UV set as primvars:st, vertex colours as displayColor / displayOpacity (or the material's base colour as one constant
// colour when the mesh has none), the stage's up axis and metersPerUnit. Step U7f writes skins and animation as UsdSkel: a Skeleton with its
// joints, skinned meshes with joint influences, a SkelAnimation per clip (a variant set when a skeleton has several) and matrix samples on
// moving nodes. Step U6 adds materials: a UsdPreviewSurface per material with its
// textures (UsdUVTexture), bound to the meshes; the Qt side describes them (Material below) and writes the image files. Lines and points are
// left out with a warning.

#include <assimp/matrix4x4.h>

#include <string>
#include <vector>

struct aiScene;

namespace UsdExport
{
// One texture lookup feeding a UsdPreviewSurface input.
struct TextureRef
{
    int image = -1;                       // index into Options::imageAssetPaths; -1: no texture
    char channel = 0;                     // 'r', 'g', 'b' or 'a': one channel feeds a scalar input; 0: the three colour channels
    float scale[4] = { 1, 1, 1, 1 };      // the UsdUVTexture scale and bias (value * scale + bias), per channel
    float bias[4] = { 0, 0, 0, 0 };
    bool srgb = false;                    // colour data (sRGB); false: raw data
    char wrapS = 'r', wrapT = 'r';        // 'r' repeat, 'c' clamp, 'm' mirror
    int uvSet = 0;                        // 0: the primvar "st" (first UV set); 1: "st1" (second UV set)
    float uvScale[2] = { 1, 1 };          // a texture coordinate transform in UsdTransform2d terms (scale, then CCW rotation, then translation, in V-up
    float uvTranslation[2] = { 0, 0 };    // texture space); the identity writes no node
    float uvRotationDegrees = 0;
};

// What UsdPreviewSurface can say about one scene material. A constant is written when its input has no texture.
struct Material
{
    std::string name;
    float diffuse[3] = { 0.8f, 0.8f, 0.8f };
    float opacity = 1.0f;
    float opacityThreshold = 0.0f;        // above 0 the opacity is a cut-out mask
    float metallic = 0.0f;
    float roughness = 0.5f;
    float emissive[3] = { 0, 0, 0 };
    float clearcoat = 0.0f;
    float clearcoatRoughness = 0.01f;
    float ior = 1.5f;
    bool doubleSided = false;
    TextureRef diffuseTexture, opacityTexture, metallicTexture, roughnessTexture, occlusionTexture, normalTexture, emissiveTexture;
    TextureRef clearcoatTexture, clearcoatRoughnessTexture; // clear coat intensity (red) and roughness (green)
};

// Material variants: in variant `variant` the mesh `mesh` (scene mesh index) is bound to the material `material` (an index into
// Options::materials, which may run beyond the scene's own materials).
struct MeshVariant
{
    unsigned mesh = 0;
    int variant = 0;
    unsigned material = 0;
};

// Variants that show or hide a mesh: in variant `variant` the mesh `mesh` (scene mesh index) is visible or not.
struct MeshVisibilityVariant
{
    unsigned mesh = 0;
    int variant = 0;
    bool visible = true;
};

// One variant set: the variants [first, first + count) of Options::variantNames; `selected` (an index within the set, -1: the file's own
// selection) is the variant the viewer had chosen.
struct VariantSetSpec
{
    std::string name;
    size_t first = 0;
    size_t count = 0;
    int selected = -1;
};

struct Options
{
    std::string path;                     // UTF-8 path of the file; its extension (.usda or .usdc) selects the encoding
    char upAxis = 'Y';                    // the up axis the written geometry has ('Y' or 'Z'), declared in the stage
    double metersPerUnit = 1.0;           // declared in the stage
    aiMatrix4x4 worldTransform;           // applied above the scene's root node (turns the scene's up axis into upAxis)

    // Step U6. Materials in the order of the scene's materials (an entry that was not described stays at the defaults, flagged unused);
    // only the ones a mesh uses are written.
    std::vector<Material> materials;
    std::vector<bool> materialDescribed;
    std::vector<std::string> imageAssetPaths; // the image files, as asset paths relative to the layer (for example "./name_textures/a.png")
    std::string usdzPath;                 // not empty: after saving the layer at `path`, pack it and its images into this .usdz

    // Material variants: a variant set on the root prim (no variant is selected: the meshes keep their own materials until one is chosen).
    std::string variantSetName = "materialVariant";
    std::vector<std::string> variantNames;
    std::vector<MeshVariant> meshVariants;
    std::vector<MeshVisibilityVariant> visibilityVariants; // variants that hide or show meshes (step V4b)
    std::vector<VariantSetSpec> variantSets;               // empty: the whole variantNames list is one set called variantSetName
};

struct Result
{
    bool success = false;
    std::string message;                  // the reason when !success
    std::vector<std::string> warnings;    // what the file could not represent
    size_t meshes = 0, triangles = 0, nodes = 0, materials = 0;
    size_t skeletons = 0, joints = 0, skinnedMeshes = 0, clips = 0, movingNodes = 0; // step U7f
    size_t blendShapes = 0, blendShapeMeshes = 0, blendShapeChannels = 0; // step B4: BlendShape prims, the meshes that carry them, animated weight series
    size_t variants = 0;                  // material variants written
};

Result write(const aiScene* scene, const Options& options);
}
