#pragma once
#include <QVector3D>
#include <cmath>
#include <algorithm>
#include <functional>

class LightFixtureRenderable;
class QOpenGLShaderProgram;
class RenderableMesh;

// What the shadow map was last rendered from: the light position and the scene bounds its frustum is fitted to. The light position follows the
// floor and the bounds, which change after the first shadow pass of a new model, so the viewport asks whether the current values differ and
// renders again when they do. Radius < 0 means nothing has been rendered yet.
class ShadowInputs
{
public:
	bool stale(const QVector3D& light, const QVector3D& center, float radius) const
	{
		const auto differs = [](const QVector3D& a, const QVector3D& b, float scale) { return (a - b).length() > 1e-4f * std::max(1.0f, scale); };
		return _radius < 0.0f || differs(light, _light, light.length()) || differs(center, _center, radius)
			|| std::fabs(radius - _radius) > 1e-4f * std::max(1.0f, radius);
	}
	void record(const QVector3D& light, const QVector3D& center, float radius) { _light = light; _center = center; _radius = radius; }

	const QVector3D& light() const { return _light; }
	float radius() const { return _radius; }

private:
	QVector3D _light;
	QVector3D _center;
	float _radius = -1.0f;
};

// The fixture gizmos of the punctual lights (bulb, spot, sun, beam and shade parts): one renderable per part, created on first use and deleted
// explicitly with the GL context current (destroy()), never by the destructor.
class LightFixtureSet
{
public:
	LightFixtureSet() = default;
	LightFixtureSet(const LightFixtureSet&) = delete;
	LightFixtureSet& operator=(const LightFixtureSet&) = delete;

	bool created() const { return _bulbGlass != nullptr; }
	// Builds every part with the fixture shader; `registerResource` lets the viewport track each one for GL-context recreation.
	void create(QOpenGLShaderProgram* shader, const std::function<void(RenderableMesh*)>& registerResource);
	void destroy();

	LightFixtureRenderable* bulbGlass() const { return _bulbGlass; }
	LightFixtureRenderable* bulbBase() const { return _bulbBase; }
	LightFixtureRenderable* bulbHalo() const { return _bulbHalo; }
	LightFixtureRenderable* spotBody() const { return _spotBody; }
	LightFixtureRenderable* spotLens() const { return _spotLens; }
	LightFixtureRenderable* sunHead() const { return _sunHead; }
	LightFixtureRenderable* beamCone() const { return _beamCone; }
	LightFixtureRenderable* beamRim() const { return _beamRim; }
	LightFixtureRenderable* beamFill() const { return _beamFill; }
	LightFixtureRenderable* lampShade() const { return _lampShade; }

private:
	LightFixtureRenderable* _bulbGlass = nullptr;
	LightFixtureRenderable* _bulbBase = nullptr;
	LightFixtureRenderable* _bulbHalo = nullptr;
	LightFixtureRenderable* _spotBody = nullptr;
	LightFixtureRenderable* _spotLens = nullptr;
	LightFixtureRenderable* _sunHead = nullptr;
	LightFixtureRenderable* _beamCone = nullptr;
	LightFixtureRenderable* _beamRim = nullptr;
	LightFixtureRenderable* _beamFill = nullptr;
	LightFixtureRenderable* _lampShade = nullptr;
};