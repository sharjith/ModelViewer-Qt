#include "UsdWriter.h"

#include "ExportSession.h"
#include "UsdStageWriter.h"
#include "Usd/UsdRuntime.h"

#include <assimp/scene.h>

#include <QFileInfo>

#include <cmath>

ExportResult UsdWriter::write(const ExportRequest& request) const
{
    const bool binary = request.formatId == QLatin1String("usdc");
    if (!binary && request.formatId != QLatin1String("usda"))
        return ExportResult::fail(QStringLiteral("UsdWriter does not write the format \"%1\"").arg(request.formatId));
    if (!request.scene || !request.scene->mRootNode)
        return ExportResult::fail(QStringLiteral("there is no scene to export"));
    if (!UsdRuntime::available())
        return ExportResult::fail(QStringLiteral("OpenUSD is not available in this installation: %1").arg(QString::fromStdString(UsdRuntime::unavailableReason())));

    ExportSession session(binary ? QStringLiteral("usdc") : QStringLiteral("usda"));

    UsdExport::Options options;
    options.path = request.outputPath.toUtf8().toStdString();
    options.upAxis = request.upAxis == 'Z' ? 'Z' : 'Y';
    options.worldTransform = request.worldTransform;

    // The stage declares one unit: the one all exported files share. Mixed units are written as metres, unknown ones as millimetres, with the
    // coordinates unchanged.
    double metres = 0.0;
    bool mixed = false;
    for (const double m : request.metresPerSceneUnit)
    {
        if (!(m > 0.0))
            continue;
        if (metres == 0.0)
            metres = m;
        else if (std::fabs(m - metres) > metres * 1e-6)
            mixed = true;
    }
    if (mixed)
    {
        session.warn(QStringLiteral("the files in the scene use different length units; the USD declares metres per unit 1 and the coordinates are unchanged"));
        metres = 1.0;
    }
    else if (metres == 0.0)
    {
        // The viewer's own fallback for a scene without a recorded unit is millimetres (LengthUnits.h), as in the 3MF writer; STEP, IGES and BREP
        // imports, for one, record none although the file says millimetres.
        session.warn(QStringLiteral("the length unit of the scene is not known; the USD declares millimetres (metres per unit 0.001) and the coordinates are unchanged"));
        metres = 0.001;
    }
    options.metersPerUnit = metres;

    // The extension picks the encoding in OpenUSD; a name typed with another extension still gets what the format id says.
    const QString suffix = QFileInfo(request.outputPath).suffix().toLower();
    if (suffix != QLatin1String("usda") && suffix != QLatin1String("usdc") && suffix != QLatin1String("usd"))
        session.warn(QStringLiteral("the file name does not end in .usda, .usdc or .usd; OpenUSD may not read it back by name"));
    else if ((binary && suffix == QLatin1String("usda")) || (!binary && suffix == QLatin1String("usdc")))
        session.warn(QStringLiteral("the file extension (.%1) decides the encoding, not the selected format").arg(suffix));

    session.phase("1 prepare");
    const UsdExport::Result result = UsdExport::write(request.scene, options);
    session.phase(binary ? "2 usdc" : "2 usda");
    for (const std::string& w : result.warnings)
        session.warn(QString::fromStdString(w));
    if (!result.success)
        return ExportResult::fail(QString::fromStdString(result.message), session.warnings());
    return ExportResult::ok(session.warnings());
}
