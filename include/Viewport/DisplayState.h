#pragma once
#include "RenderEnums.h"
#include <QVector3D>
#include <algorithm>

enum class DisplayMode { SHADED, HOLLOW_MESH, MESH_EDGES, WIREFRAME, SHADED_WITH_EDGES };

// How a viewport shows its models: the display mode (shaded, hollow, edges, wireframe), the realism switch and smooth/flat shading normals. It
// holds the choices and what follows from them; the viewport applies them to the shaders and the toolbar.
class DisplayState
{
public:
	DisplayMode mode() const { return _mode; }
	void setMode(DisplayMode mode) { _mode = mode; }
	bool isShaded() const { return _mode == DisplayMode::SHADED; }

	// The value main_scene.frag expects: 0 = shaded, 1 = hollow, 2 = wire-shaded. Wireframe and shaded-with-edges use 0; the flat-shading and
	// realism switches are separate uniforms.
	int shaderMode() const
	{
		switch (_mode)
		{
		case DisplayMode::HOLLOW_MESH: return 1;
		case DisplayMode::MESH_EDGES:  return 2;
		default:                       return 0;
		}
	}
	// The name the render diagnostics report for the mode.
	const char* diagnosticName() const
	{
		switch (_mode)
		{
		case DisplayMode::SHADED:            return "Shaded";
		case DisplayMode::HOLLOW_MESH:       return "HollowMesh";
		case DisplayMode::MESH_EDGES:        return "MeshEdges";
		case DisplayMode::WIREFRAME:         return "Wireframe";
		case DisplayMode::SHADED_WITH_EDGES: return "ShadedWithEdges";
		}
		return "other";
	}

	bool realism() const { return _realism; }
	void setRealism(bool enabled) { _realism = enabled; }

	ShadingNormalMode normalMode() const { return _normalMode; }
	void setNormalMode(ShadingNormalMode mode) { _normalMode = mode; }
	bool flatNormals() const { return _normalMode == ShadingNormalMode::FLAT; }

private:
	DisplayMode _mode = DisplayMode::SHADED;
	bool _realism = false;
	ShadingNormalMode _normalMode = ShadingNormalMode::SMOOTH;
};

// The background behind the lines of a wireframe, as the last background draw painted it, so the wire shader can keep its lines apart from it.
class WireBackground
{
public:
	void set(const QVector3D& top, const QVector3D& bottom, int style) { _top = top; _bottom = bottom; _style = style; }
	void setUniform(const QVector3D& colour) { _top = _bottom = colour; }
	const QVector3D& top() const { return _top; }
	const QVector3D& bottom() const { return _bottom; }
	int style() const { return _style; }

	static float luma(const QVector3D& c) { return 0.2126f * c.x() + 0.7152f * c.y() + 0.0722f * c.z(); }
	float topLuma() const { return luma(_top); }
	float bottomLuma() const { return luma(_bottom); }
	// A gradient that spans mid-grey (dark end below 0.35, light end above 0.65) leaves no single line colour that contrasts along the whole
	// line, so lines get a halo underlay instead of the per-fragment push.
	bool spansMidGrey() const { return std::min(topLuma(), bottomLuma()) < 0.35f && std::max(topLuma(), bottomLuma()) > 0.65f; }
	// One side for the whole screen. Lines are mostly darker than a mid-grey background, so those backgrounds push darker (the 0.4 limit; at
	// exactly 0.5 the lines used to sit on the wrong side and stayed dull).
	bool pushDarker() const { return (topLuma() + bottomLuma()) * 0.5f > 0.4f; }

	// The widest line the GL context draws (0 = not queried yet); a context that only draws thin lines cannot show the halo (needs about 3 px).
	bool maxLineWidthKnown() const { return _maxLineWidth > 0.0f; }
	void setMaxLineWidth(float width) { _maxLineWidth = std::max(width, 1.0f); }
	void forgetMaxLineWidth() { _maxLineWidth = 0.0f; }
	bool canDrawHalo() const { return _maxLineWidth >= 3.0f; }

private:
	QVector3D _top{0.45f, 0.45f, 0.45f};
	QVector3D _bottom{0.9f, 0.9f, 0.9f};
	int _style = 0;
	float _maxLineWidth = 0.0f;
};