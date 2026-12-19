#include "LightingResources.h"
#include "LightFixtureRenderable.h"

void LightFixtureSet::create(QOpenGLShaderProgram* shader, const std::function<void(RenderableMesh*)>& registerResource)
{
	if (created())
		return;
	using Part = LightFixtureGeometry::Part;
	const auto make = [&](LightFixtureRenderable*& slot, Part part) {
		slot = new LightFixtureRenderable(shader, part);
		registerResource(slot);
	};
	make(_bulbGlass, Part::BulbGlass);
	make(_bulbBase, Part::BulbBase);
	make(_bulbHalo, Part::BulbHalo);
	make(_spotBody, Part::SpotBody);
	make(_spotLens, Part::SpotLens);
	make(_sunHead, Part::SunHead);
	make(_beamCone, Part::BeamCone);
	make(_beamRim, Part::BeamRim);
	make(_beamFill, Part::BeamFill);
	make(_lampShade, Part::LampShade);
}

void LightFixtureSet::destroy()
{
	for (LightFixtureRenderable** fixture : { &_bulbGlass, &_bulbBase, &_bulbHalo, &_spotBody, &_spotLens, &_sunHead, &_beamCone, &_beamRim, &_beamFill, &_lampShade })
	{
		delete *fixture;
		*fixture = nullptr;
	}
}