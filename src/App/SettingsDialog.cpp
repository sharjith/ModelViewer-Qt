#include "LanguageManager.h"
#include "Logger.h"
#include "PathUtils.h"
#include "SettingsDialog.h"
#include "ModelViewerApplication.h"
#include "ui_SettingsDialog.h"
#include <algorithm>
#include <QApplication>
#include <QColorDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QTimer>

namespace
{
// Index of the highest entry whose value (item data) does not exceed `limit`: the default for MSAA and anisotropic
// filtering is 4x, or the best the GPU offers below that. The lists only hold supported levels, so "None"/"1x" is
// the fallback when nothing else qualifies.
int defaultLevelIndex(const QComboBox* combo, double limit)
{
    int best = 0;
    double bestValue = -1.0;
    for (int i = 0; i < combo->count(); ++i)
    {
        const double value = combo->itemData(i).toDouble();
        if (value <= limit && value > bestValue)
        {
            best = i;
            bestValue = value;
        }
    }
    return best;
}

// A stored index counts only while it still points at an entry of the (GPU-dependent) list.
// Status line under the Parasolid schema folder field: what the importer will find in it.
QString xtSchemaStatusText(const QString& folders)
{
    const QStringList parts = folders.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    if (parts.size() > 1) {
        QStringList lines;
        for (const QString& part : parts)
            lines << QDir::toNativeSeparators(part.trimmed()) + QStringLiteral(": ") + xtSchemaStatusText(part.trimmed());
        return lines.join(QLatin1Char(10));
    }
    const QString text = folders.trimmed().remove(QLatin1Char(';'));
    if (text.isEmpty())
        return QObject::tr("Automatic: the schema folder next to the application, or MODELVIEWER_XT_SCHEMA_DIR.");
    const QDir dir(text);
    if (!dir.exists())
        return QObject::tr("This folder does not exist.");
    const QStringList files = dir.entryList({QStringLiteral("sch_*.sch_txt"), QStringLiteral("SCH_*.SCH_TXT")}, QDir::Files);
    if (files.isEmpty())
        return QObject::tr("No sch_<number>.sch_txt schema files in this folder.");
    const bool base = QFileInfo(dir.filePath(QStringLiteral("sch_13006.sch_txt"))).isFile() ||
                      QFileInfo(dir.filePath(QStringLiteral("SCH_13006.SCH_TXT"))).isFile();
    if (!base)
        return QObject::tr("%1 schema files found, but sch_13006.sch_txt (the base schema) is missing.").arg(files.size());
    return QObject::tr("%1 schema files found.").arg(files.size());
}

int storedOrDefaultIndex(const QSettings& settings, const char* key, const QComboBox* combo, double defaultLimit)
{
    const int fallback = defaultLevelIndex(combo, defaultLimit);
    if (!settings.contains(key))
        return fallback;
    const int stored = settings.value(key).toInt();
    return (stored >= 0 && stored < combo->count()) ? stored : fallback;
}
} // namespace

namespace
{
constexpr int kCornerTrihedronTopLeft = 0;
constexpr int kCornerTrihedronTopRight = 1;
constexpr int kCornerTrihedronBottomLeft = 2;
constexpr int kCornerTrihedronBottomRight = 3;

int normalizeCornerTrihedronPositionValue(int value)
{
    return std::clamp(value, kCornerTrihedronTopLeft, kCornerTrihedronBottomRight);
}

void configureCornerTrihedronPositionCombo(QComboBox* comboBox)
{
    if (!comboBox)
        return;

    comboBox->setItemData(0, kCornerTrihedronTopLeft);
    comboBox->setItemData(1, kCornerTrihedronTopRight);
    comboBox->setItemData(2, kCornerTrihedronBottomLeft);
    comboBox->setItemData(3, kCornerTrihedronBottomRight);
}

void setCornerTrihedronPositionSelection(QComboBox* comboBox, int positionValue)
{
    if (!comboBox)
        return;

    const int normalizedValue = normalizeCornerTrihedronPositionValue(positionValue);
    const int index = comboBox->findData(normalizedValue);
    comboBox->setCurrentIndex(index >= 0 ? index : 1);
}

int currentCornerTrihedronPositionValue(const QComboBox* comboBox)
{
    if (!comboBox)
        return kCornerTrihedronTopRight;

    const QVariant data = comboBox->currentData();
    if (data.isValid())
        return normalizeCornerTrihedronPositionValue(data.toInt());

    return normalizeCornerTrihedronPositionValue(comboBox->currentIndex());
}

bool isViewCubeAvailableForCornerPosition(int positionValue)
{
    return normalizeCornerTrihedronPositionValue(positionValue) != kCornerTrihedronBottomRight;
}
}

SettingsDialog::SettingsDialog(QWidget *parent) :
    QDialog(parent),
    ui(new Ui::SettingsDialog),
    _themeManager(new ThemeManager(this))
{
    ui->setupUi(this);
    configureCornerTrihedronPositionCombo(ui->comboBoxCornerTrihedronPosition);

    // Attach the stable preset key to each Default Material entry (see
    // MaterialProcessor::setDefaultMaterial for the matching lookup).
    static const QString kDefaultMaterialKeys[] = {
        QString(),          // "Default (Neutral)"
        "WHITE_PLASTIC",     // "Plastic (White)"
        "METAL_ALUMINUM",    // "Metal (Aluminum)"
        "GLASS",             // "Glass"
        "BLACK_RUBBER",      // "Rubber (Black)"
        "WOOD"                // "Wood"
    };
    const int kDefaultMaterialKeyCount =
        static_cast<int>(sizeof(kDefaultMaterialKeys) / sizeof(kDefaultMaterialKeys[0]));
    for (int i = 0; i < ui->comboBoxDefaultMaterial->count() && i < kDefaultMaterialKeyCount; ++i)
        ui->comboBoxDefaultMaterial->setItemData(i, kDefaultMaterialKeys[i]);

    // Populate the Default Skybox combos by scanning the same preset folders
    // VisualizationEnvironmentPanel::reloadSkyBoxPresets() uses. Folder name is used
    // as both display text and itemData so the setting persists by name, not index.
    {
        const QString envmapRoot = PathUtils::getDataDirectory() + "/textures/envmap/skyboxes";
        QDir hdriDir(envmapRoot + "/HDRI");
        for (const QString& folderName : hdriDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
            ui->comboBoxDefaultSkyboxHDRI->addItem(folderName, folderName);
        QDir ldriDir(envmapRoot + "/LDRI");
        for (const QString& folderName : ldriDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
            ui->comboBoxDefaultSkyboxLDRI->addItem(folderName, folderName);
    }

    retranslateUI();

    // Connect to specific buttons
    QPushButton *okButton = ui->buttonBox->button(QDialogButtonBox::Ok); // Get the "OK" button
    if (okButton) {
        connect(okButton, &QPushButton::clicked, this, &SettingsDialog::onOkClicked);
    }

    QPushButton *cancelButton = ui->buttonBox->button(QDialogButtonBox::Cancel); // Get the "Cancel" button
    if (cancelButton) {
        connect(cancelButton, &QPushButton::clicked, this, &SettingsDialog::onCancelClicked);
    }

    QPushButton *applyButton = ui->buttonBox->button(QDialogButtonBox::Apply); // Get the "Cancel" button
    if (applyButton) {
        connect(applyButton, &QPushButton::clicked, this, &SettingsDialog::onApplyClicked);
    }

    QPushButton* restoreButton = ui->buttonBox->button(QDialogButtonBox::RestoreDefaults);
    if (restoreButton) {
        connect(restoreButton, &QPushButton::clicked, this, &SettingsDialog::onRestoreDefaults);
    }

    loadSettings();

    connect(ui->xtSchemaDirAddButton, &QPushButton::clicked, this, [this]() {
        QListWidget* list = ui->xtSchemaDirList;
        const QString start = list->count() > 0 ? list->item(list->count() - 1)->text() : QDir::homePath();
        const QString chosen = QFileDialog::getExistingDirectory(this, tr("Add Parasolid Schema Folder"), start);
        if (chosen.isEmpty())
            return;
        const QString native = QDir::toNativeSeparators(chosen);
        if (list->findItems(native, Qt::MatchFixedString).isEmpty())
            list->addItem(native);
        list->setCurrentRow(list->count() - 1);
        refreshXtSchemaStatus();
    });
    connect(ui->xtSchemaDirRemoveButton, &QPushButton::clicked, this, [this]() {
        delete ui->xtSchemaDirList->takeItem(ui->xtSchemaDirList->currentRow());
        refreshXtSchemaStatus();
    });
    auto moveSchemaFolder = [this](int delta) {
        QListWidget* list = ui->xtSchemaDirList;
        const int row = list->currentRow();
        const int target = row + delta;
        if (row < 0 || target < 0 || target >= list->count())
            return;
        list->insertItem(target, list->takeItem(row));
        list->setCurrentRow(target);
        refreshXtSchemaStatus();
    };
    connect(ui->xtSchemaDirUpButton, &QPushButton::clicked, this, [moveSchemaFolder]() { moveSchemaFolder(-1); });
    connect(ui->xtSchemaDirDownButton, &QPushButton::clicked, this, [moveSchemaFolder]() { moveSchemaFolder(1); });

    connect(ui->tabWidget, &QTabWidget::currentChanged, this, [this]() {
        updateSettingsHint();
    });
    updateSettingsHint();

    connect(&LanguageManager::instance(), &LanguageManager::languageChanged, this, [this]() {
        ui->retranslateUi(this);
        retranslateUI();
        // Second pass: QDialogButtonBox handles QEvent::LanguageChange internally
        // and overwrites our button texts after this slot returns. A deferred call
        // ensures retranslateUI() runs after those events settle.
        // Safe: 'this' as context prevents firing if the dialog is destroyed.
        QTimer::singleShot(0, this, [this]() {
            retranslateUI();
        });
    });
}

SettingsDialog::~SettingsDialog()
{
	blockSignals(true);
    delete ui;
}

void SettingsDialog::retranslateUI()
{
    // Dialog buttons
    if (ui->buttonBox->button(QDialogButtonBox::Ok))
        ui->buttonBox->button(QDialogButtonBox::Ok)->setText(QCoreApplication::translate("SettingsDialog", "OK"));
    if (ui->buttonBox->button(QDialogButtonBox::Cancel))
        ui->buttonBox->button(QDialogButtonBox::Cancel)->setText(QCoreApplication::translate("SettingsDialog", "Cancel"));
    if (ui->buttonBox->button(QDialogButtonBox::Apply))
        ui->buttonBox->button(QDialogButtonBox::Apply)->setText(QCoreApplication::translate("SettingsDialog", "Apply"));
    if (ui->buttonBox->button(QDialogButtonBox::RestoreDefaults))
        ui->buttonBox->button(QDialogButtonBox::RestoreDefaults)->setText(QCoreApplication::translate("SettingsDialog", "Defaults"));
    // The MSAA / anisotropy combos are filled at run time (the entries depend on the GPU), so uic's retranslateUi() does not
    // know them. Their first entry is the only translatable one ("2x", "4x" ... are the same in every language); only the
    // text is replaced, so the stored selection and item data are untouched.
    if (ui->msaaComboBox->count() > 0)
        ui->msaaComboBox->setItemText(0, tr("None"));
    if (ui->anisotropyComboBox->count() > 0)
        ui->anisotropyComboBox->setItemText(0, tr("1x (None)"));
    updateSettingsHint();

    ui->buttonBox->updateGeometry();
    ui->buttonBox->update();
    ui->buttonBox->repaint();
    this->update();
    this->repaint();
    // MSAA ComboBox
    //setMaxMSAASamples(/* pass current maxSamples value here */);

    // Anisotropy ComboBox
    //setMaxAnisotropy(/* pass current maxAnisotropy value here */);

    // If there are other dynamically set texts, add them here.
}

void SettingsDialog::refreshViewCubeAvailability()
{
    const bool viewCubeAvailable = isViewCubeAvailableForCornerPosition(
        currentCornerTrihedronPositionValue(ui->comboBoxCornerTrihedronPosition));
    ui->showViewCubeCheckBox->setEnabled(viewCubeAvailable);
    if (!viewCubeAvailable)
        ui->showViewCubeCheckBox->setChecked(false);
}

void SettingsDialog::setMaxMSAASamples(int maxSamples)
{
    bool oldState = ui->msaaComboBox->blockSignals(true);
    ui->msaaComboBox->clear();
    ui->msaaComboBox->addItem(tr("None"), 0);
    if (maxSamples >= 2) ui->msaaComboBox->addItem("2x", 2);
    if (maxSamples >= 4) ui->msaaComboBox->addItem("4x", 4);
    if (maxSamples >= 8) ui->msaaComboBox->addItem("8x", 8);
    if (maxSamples >= 16) ui->msaaComboBox->addItem("16x", 16);
    if (maxSamples >= 32) ui->msaaComboBox->addItem("32x", 32);

	QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
    ui->msaaComboBox->setCurrentIndex(storedOrDefaultIndex(settings, "msaaComboBox", ui->msaaComboBox, 4.0));
    ui->msaaComboBox->blockSignals(oldState);
}

void SettingsDialog::setMaxAnisotropy(int maxAnisotropy)
{
    bool oldState = ui->anisotropyComboBox->blockSignals(true);
    ui->anisotropyComboBox->clear();
    ui->anisotropyComboBox->addItem(tr("1x (None)"), 1.0f);
    if (maxAnisotropy >= 2) ui->anisotropyComboBox->addItem("2x", 2.0f);
    if (maxAnisotropy >= 4) ui->anisotropyComboBox->addItem("4x", 4.0f);
    if (maxAnisotropy >= 8) ui->anisotropyComboBox->addItem("8x", 8.0f);
    if (maxAnisotropy >= 16) ui->anisotropyComboBox->addItem("16x", 16.0f);
    QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
    ui->anisotropyComboBox->setCurrentIndex(storedOrDefaultIndex(settings, "anisotropyComboBox", ui->anisotropyComboBox, 4.0));
    ui->anisotropyComboBox->blockSignals(oldState);
}


void SettingsDialog::onOkClicked()
{
	applySettings();
    QDialog::accept();
}

void SettingsDialog::onCancelClicked()
{
	QDialog::reject();
}

void SettingsDialog::onApplyClicked()
{
	applySettings();
}

void SettingsDialog::onRestoreDefaults()
{
    blockAllChildWidgetSignals(true);
	setDefaultValues();
    blockAllChildWidgetSignals(false);
    syncStateFromUi();
    QMessageBox::information(this, tr("Defaults Staged"), tr("Default settings are loaded in the dialog. Click Apply or OK to save them."));
}


void SettingsDialog::applySettings()
{
    syncStateFromUi();

    const bool themeChanged = (_appliedThemeIndex != general_themeIndex);
    const bool languageChanged = (_appliedLanguageIndex != general_languageIndex);
    const bool fileLoggingChanged = (_appliedDebugEnableLogging != debug_enableLogging);
    const bool consoleLoggingChanged = (_appliedDebugEnableConsoleOutput != debug_enableConsoleOutput);
    const bool logLevelChanged = (_appliedDebugLogLevelIndex != debug_logLevelIndex);
    const bool consoleBufferLinesChanged = (_appliedDebugConsoleBufferLines != debug_consoleBufferLines);

    // Apply the settings of the UI elements
    QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());

    // General tab
    settings.setValue("comboBoxTheme", general_themeIndex);
    settings.setValue("comboBoxLanguage", general_languageIndex);

    QString langCode = "en"; // Default to English 
    if (general_languageIndex == 0)
        langCode = "en"; // English
    else if (general_languageIndex == 1)
        langCode = "fr"; // French
    else if (general_languageIndex == 2)
        langCode = "de"; // German
    else if (general_languageIndex == 3)
        langCode = "es"; // Spanish
    else if (general_languageIndex == 4)
        langCode = "it"; // Italian    
    settings.setValue("App/Language", langCode);

    if (themeChanged)
    {
        _themeManager->setTheme(static_cast<ThemeManager::Theme>(general_themeIndex));
    }
    if (languageChanged)
    {
        // Defer past QDialog::accept() so the dialog is safely closed before
        // retranslation fires — prevents re-entrant UI modification and
        // timer callbacks racing with dialog destruction.
        QTimer::singleShot(0, [langCode]() {
            LanguageManager::instance().loadLanguage(langCode);
        });
    }

    settings.setValue("checkRestoreLastFile", general_restoreLastFile);
    settings.setValue("checkTooltips", general_showTooltips);
    settings.setValue("checkConfirmExit", general_confirmExit);
    settings.setValue("checkTutorialLaunch", general_showTutorialLauncher);
	settings.setValue("spinBoxUndoLimit", general_undoLimit);
	settings.setValue("spinBoxRecentFilesLimit", general_recentFilesLimit);
    settings.setValue("checkProgressiveLoading", general_progressiveLoading);
    settings.setValue("checkAnimateProgressiveFit", general_animateProgressiveFit);
    settings.setValue("checkPurgeRedundantNodes", general_purgeRedundantNodes);
    settings.setValue("spinBoxNavigationTreeFontSize", general_navigationTreeFontSize);

    // Camera tab
    settings.setValue("comboProjectionMode", camera_projectionModeIndex);
    settings.setValue("comboDefaultView", camera_defaultViewIndex);
    settings.setValue("comboDefaultProjection", camera_defaultProjectionIndex);
    settings.setValue("comboCameraUpAxis", camera_defaultUpAxisIndex);
    settings.setValue("checkInvertZoom", camera_invertZoom);

    // Background tab
    settings.setValue("Background/StyleIndex", background_styleIndex);
    settings.setValue("Background/GradientStyle", background_gradientStyleIndex);
    settings.setValue("Background/TopColor", background_topColor);
    settings.setValue("Background/BottomColor", background_bottomColor);

    // Display tab
    settings.setValue("showBoundingBoxCheckBox", display_showBoundingBox);
    settings.setValue("showCornerTrihedronCheckBox", display_showCornerTrihedron);
    settings.setValue("showViewCubeCheckBox", display_showViewCube);
    settings.setValue("comboBoxCornerTrihedronPosition", display_cornerTrihedronPosition);
    settings.setValue("showVertexNormalsCheckBox", display_showVertexNormals);
    settings.setValue("showFaceNormalsCheckBox", display_showFaceNormals);
    settings.setValue("showWireframeCheckBox", display_showWireframe);
    settings.setValue("fieldOfViewSpinBox", display_fieldOfView);
    settings.setValue("showCenterTrihedronCheckBox", display_showCenterTrihedron);
    settings.setValue("comboBoxHoverHighlightMode", static_cast<int>(display_hoverHighlightMode));
    settings.setValue("vsyncCheckBox", display_vsync);
    settings.setValue("comboBoxDefaultSkyboxHDRI", display_defaultSkyboxHDRI);
    settings.setValue("comboBoxDefaultSkyboxLDRI", display_defaultSkyboxLDRI);
    settings.setValue("doubleSpinBoxOverlayTextScale", display_overlayTextScale);

    // Navigation group
    settings.setValue("navigationModeComboBox", navigation_modeIndex);
    settings.setValue("mouseSensitivitySlider", navigation_mouseSensitivity);
    settings.setValue("wheelSensitivitySlider", navigation_wheelSensitivity);
    settings.setValue("invertYAxisCheckBox", navigation_invertYAxis);
    settings.setValue("smoothNavigationCheckBox", navigation_smoothNavigation);

    // Rendering tab
    settings.setValue("comboShadingMode", rendering_shadingModeIndex);
    settings.setValue("checkBackfaceCulling", rendering_backfaceCulling);
    settings.setValue("shaderModelComboBox", rendering_shaderModelIndex);
    settings.setValue("shadingNormalComboBox", rendering_shadingNormalIndex);
    settings.setValue("msaaComboBox", rendering_msaaIndex);
    settings.setValue("anisotropyComboBox", rendering_anisotropyIndex);

    // Section Capping
    settings.setValue("sectionCappingMode", sectionCapping_modeIndex);
    settings.setValue("sectionCappingHatchPattern", sectionCapping_hatchPatternIndex);
    settings.setValue("sectionCappingHatchTiling", sectionCapping_hatchTiling);
    settings.setValue("sectionCappingHatchSpacingMode", sectionCapping_hatchSpacingModeIndex);
    settings.setValue("sectionCappingHatchSpacingPx", sectionCapping_hatchSpacingPx);
    settings.setValue("sectionCappingHatchSpacingModelUnits", sectionCapping_hatchSpacingModel);
    settings.setValue("sectionCappingHatchWidthPx", sectionCapping_hatchWidth);
    settings.setValue("sectionCappingHatchIntensity", sectionCapping_hatchIntensity);
    settings.setValue("sectionCappingTextureTiling", sectionCapping_textureTiling);
    settings.setValue("sectionCappingTextureBlend", sectionCapping_textureBlend);
    settings.setValue("sectionCappingHatchLineColor", sectionCapping_hatchLineColor);

    // Lighting
    settings.setValue("enableLightingCheckBox", lighting_enableLighting);
    settings.setValue("enableShadowsCheckBox", lighting_enableShadows);
    settings.setValue("ambientLightSlider", lighting_ambient);
    settings.setValue("diffuseLightSlider", lighting_diffuse);
    settings.setValue("specularLightSlider", lighting_specular);

    // Materials
    settings.setValue("comboBoxDefaultMaterial", materials_defaultMaterialKey);
    settings.setValue("lineEditTextureDir", materials_textureDir);

    // UV Generation Tab
    // angleThreshold/preserveAspectRatio/enableRelaxation/enablePacking are the exact
    // keys UVGenerationDialog itself reads/writes — this tab edits its defaults directly.
    settings.setValue("UVMethod", uv_methodIndex);
    settings.setValue("angleThreshold", static_cast<float>(uv_angleThreshold));
    settings.setValue("preserveAspectRatio", uv_preserveUVs);
    settings.setValue("enablePacking", uv_autoPackUVs);
    settings.setValue("enableRelaxation", uv_relaxUVs);
    settings.setValue("RememberUVMethod", uv_rememberUV);

    // Import/Export Tab - OpenCascade
    settings.setValue("linearDeflectionSpinBox", import_linearDeflection);
    settings.setValue("angularDeflectionSpinBox", import_angularDeflection);
    settings.setValue("healUntessellatedFacesCheckBox", import_healFaces);
    settings.setValue("keepColorGroupsSeparateCheckBox", import_keepColorGroupsSeparate);

    // Import/Export Tab - Assimp
    settings.setValue("assimpGenNormalsCheckBox", import_assimpGenNormals);
    settings.setValue("assimpSmoothNormalsCheckBox", import_assimpSmoothNormals);
    settings.setValue("assimpCalcTangentsCheckBox", import_assimpCalcTangents);
    settings.setValue("assimpOptimizeMeshCheckBox", import_assimpOptimizeMesh);
    settings.setValue("assimpRemoveDuplicatesCheckBox", import_assimpRemoveDuplicates);
    settings.setValue("assimpAutoOrientCheckBox", import_assimpAutoOrientModel);
    settings.setValue("assimpAutoScaleCheckBox", import_assimpAutoScaleModel);

	// Import/Export Tab - Export
	settings.setValue("radioButtonExportScene", export_exportScene);
	settings.setValue("radioButtonExportMeshes", export_exportMeshes);

    // Debug Tab
    settings.setValue("enableLoggingCheckBox", debug_enableLogging);
	settings.setValue("enableConsoleCheckBox", debug_enableConsoleOutput);
    settings.setValue("logLevelComboBox", debug_logLevelIndex);
    settings.setValue("consoleBufferLinesSpinBox", debug_consoleBufferLines);
    settings.setValue("profileRenderingCheckBox", debug_profileRendering);
    settings.setValue("showTextureDebugPanelCheckBox", debug_showTextureDebugPanel);

    // Debug Tab - performance, import diagnostics and importer tuning. These are read where they are used
    // (ViewportWidget, ImportDiagnostics, JT/3DXML importers) with the same keys; an environment variable of
    // the same purpose still takes precedence there.
    settings.setValue("importDiagnostics", ui->importDiagnosticsCheckBox->isChecked());
    settings.setValue("importDiagnosticsMaxMB", ui->importDiagnosticsMaxMbSpinBox->value());
    settings.setValue("interactionFastPathMB", ui->interactionFastPathMbSpinBox->value());
    settings.setValue("smallPartCullPixels", ui->smallPartCullSpinBox->value());
    settings.setValue("batchedDrawing", ui->batchedDrawingCheckBox->isChecked());
    settings.setValue("batchMinMeshes", ui->batchMinMeshesSpinBox->value());
    settings.setValue("lodMinTriangles", ui->lodMinTrianglesSpinBox->value());
    settings.setValue("jtMergePartMeshes", ui->jtMergePartMeshesCheckBox->isChecked());
    settings.setValue("jtDecodeThreads", ui->jtDecodeThreadsSpinBox->value());
    settings.setValue("jtBudgetGiB", ui->jtBudgetGibSpinBox->value());
    settings.setValue("jtPrefetchMin", ui->jtPrefetchMinSpinBox->value());
    settings.setValue("jtDetailLevel", ui->jtDetailLevelComboBox->currentIndex());
    settings.setValue("jtLodMaterialVariants", ui->jtLodMaterialVariantsCheckBox->isChecked());
    settings.setValue("jtExactBRep", ui->jtExactBRepCheckBox->isChecked());
    settings.setValue("jtStrict", ui->jtStrictCheckBox->isChecked());
    settings.setValue("threeDxmlStrict", ui->threeDxmlStrictCheckBox->isChecked());
    settings.setValue("threeDxmlThreads", ui->threeDxmlThreadsSpinBox->value());
    settings.setValue("threeDxmlParallelMin", ui->threeDxmlParallelMinSpinBox->value());
    settings.setValue("inventorStrict", ui->inventorStrictCheckBox->isChecked());
    settings.setValue("usdMaxVariantMeshes", ui->usdMaxVariantMeshesSpinBox->value());
    settings.setValue("xtSchemaDir", xtSchemaFolderList().join(QLatin1Char(';')));

    if (general_showTutorialLauncher)
    {
        settings.setValue("tutorial/displayMode", "ask");
    }

    if (fileLoggingChanged)
    {
        Logger::instance().setFileEnabled(debug_enableLogging);
    }
    if (consoleLoggingChanged)
    {
        Logger::instance().setConsoleEnabled(debug_enableConsoleOutput);
    }
    if (logLevelChanged)
    {
        Logger::instance().setMinimumLevel(static_cast<Logger::LogLevel>(debug_logLevelIndex));
    }
    if (consoleBufferLinesChanged)
    {
        Logger::instance().setConsoleBufferLines(debug_consoleBufferLines);
    }

    captureAppliedState();

    // Notify other parts of the application about the settings change
	emit settingsChanged();

}

void SettingsDialog::setDefaultValues()
{
    // General tab
    ui->checkRestoreLastFile->setChecked(false);  // No 'checked' property found
    ui->checkTooltips->setChecked(true);          // Explicitly set to true
    ui->comboBoxTheme->setCurrentIndex(0);        // Default: "System Default"
    ui->comboBoxLanguage->setCurrentIndex(0);     // Default: "English"
    ui->checkConfirmExit->setChecked(false);      // No 'checked' property found
	ui->checkTutorialLaunch->setChecked(true);    // Explicitly set to true
	ui->spinBoxUndoLimit->setValue(50);           // Explicitly set
	ui->spinBoxRecentFilesLimit->setValue(15);
    ui->checkProgressiveLoading->setChecked(false);
    ui->checkAnimateProgressiveFit->setChecked(true);
    ui->checkPurgeRedundantNodes->setChecked(true);
    // Matches whatever the app is ACTUALLY currently showing rather than a
    // hardcoded guess - there's no prior explicit override anywhere in this
    // codebase (SceneTreeWidget never calls setFont() today), so "the
    // current default" is just whatever QApplication::font() resolves to.
    ui->spinBoxNavigationTreeFontSize->setValue(QApplication::font().pointSize());

    // Camera tab
    ui->comboProjectionMode->setCurrentIndex(0);       // "Orthographic"
    ui->comboDefaultView->setCurrentIndex(0);          // "Isometric"
    ui->comboDefaultProjection->setCurrentIndex(0);    // "Isometric"
    ui->comboCameraUpAxis->setCurrentIndex(0);         // "Z-Up"
    ui->checkInvertZoom->setChecked(false);            // No 'checked' property found

    // Background tab
    ui->comboBoxBackgroundStyle->setCurrentIndex(0);   // "Gradient"
    ui->comboBoxGradientStyle->setCurrentIndex(0);     // "Vertical"
    {
        // Must match ViewportWidget::loadBgColorSettings()'s own no-saved-value fallback
        // exactly - that's the real default a fresh document actually renders, so this
        // dialog's "restored" swatches need to be the same color, not an independently
        // chosen pair that happened to drift from it.
        const QColor topDefault = QColor::fromRgbF(0.45f, 0.45f, 0.45f, 1.0f);
        ui->pushButtonTopColor->setProperty("color", topDefault);
        ui->pushButtonTopColor->setStyleSheet(QString("background-color: %1").arg(topDefault.name()));
        const QColor bottomDefault = QColor::fromRgbF(0.9f, 0.9f, 0.9f, 1.0f);
        ui->pushButtonBottomColor->setProperty("color", bottomDefault);
        ui->pushButtonBottomColor->setStyleSheet(QString("background-color: %1").arg(bottomDefault.name()));
    }

    // Display tab
    ui->showBoundingBoxCheckBox->setChecked(true);     // Explicitly set to true
    ui->showCornerTrihedronCheckBox->setChecked(true); // Explicitly set to true
    ui->showViewCubeCheckBox->setChecked(true);        // Explicitly set to true
	ui->showCenterTrihedronCheckBox->setChecked(true); // Explicitly set to true
    setCornerTrihedronPositionSelection(ui->comboBoxCornerTrihedronPosition, kCornerTrihedronTopRight);
    refreshViewCubeAvailability();
    ui->showVertexNormalsCheckBox->setChecked(true);   // Explicitly set to true
    ui->showFaceNormalsCheckBox->setChecked(true);     // Explicitly set to true
    ui->showWireframeCheckBox->setChecked(true);       // Explicitly set to true
    ui->fieldOfViewSpinBox->setValue(45);              // Explicitly set
    if (ui->comboBoxHoverHighlightMode)
        ui->comboBoxHoverHighlightMode->setCurrentIndex(0); // Default: Disabled
    ui->vsyncCheckBox->setChecked(true);
    if (ui->comboBoxDefaultSkyboxHDRI->count() > 0)
        ui->comboBoxDefaultSkyboxHDRI->setCurrentIndex(0);
    if (ui->comboBoxDefaultSkyboxLDRI->count() > 0)
        ui->comboBoxDefaultSkyboxLDRI->setCurrentIndex(0);
    ui->doubleSpinBoxOverlayTextScale->setValue(1.0);

    // Navigation group
    ui->navigationModeComboBox->setCurrentIndex(0);          // "Orbit"
    ui->mouseSensitivitySlider->setValue(5);                 // Explicitly set
    ui->zoomSensitivitySlider->setValue(5);                  // Explicitly set
    ui->invertYAxisCheckBox->setChecked(false);              // Not set
    ui->smoothNavigationCheckBox->setChecked(true);          // Explicitly set

    // Rendering tab
    ui->comboShadingMode->setCurrentIndex(0);                // "Shaded"
    ui->checkBackfaceCulling->setChecked(false);             // Not set
    ui->shaderModelComboBox->setCurrentIndex(0);             // "Blinn-Phong (ADS)"
    ui->shadingNormalComboBox->setCurrentIndex(0);           // "Smooth"
    	
    // 4x, or the best the GPU supports below that (the lists only hold supported levels).
    ui->msaaComboBox->setCurrentIndex(defaultLevelIndex(ui->msaaComboBox, 4.0));
    ui->anisotropyComboBox->setCurrentIndex(defaultLevelIndex(ui->anisotropyComboBox, 4.0));

    // Section Capping - same hardcoded defaults SceneRenderController's own
    // member initializers used before this tab existed (PROCEDURAL,
    // Diagonal 45, 100, 0.05, 1.0, black).
    ui->comboBoxSectionCappingMode->setCurrentIndex(0);          // "Procedural"
    ui->comboBoxSectionCappingHatchPattern->setCurrentIndex(0);  // "Diagonal 45"
    ui->spinBoxSectionCappingHatchTiling->setValue(100);
    ui->comboBoxSectionCappingHatchSpacingMode->setCurrentIndex(0);  // "Screen-constant"
    ui->doubleSpinBoxSectionCappingHatchSpacingPx->setValue(11.0);
    ui->doubleSpinBoxSectionCappingHatchSpacingModel->setValue(2.0);
    ui->doubleSpinBoxSectionCappingHatchWidth->setValue(1.0);
    on_comboBoxSectionCappingHatchSpacingMode_currentIndexChanged(); // refresh which spacing value is editable
    ui->doubleSpinBoxSectionCappingHatchIntensity->setValue(1.0);
    ui->spinBoxSectionCappingTextureTiling->setValue(3);
    ui->doubleSpinBoxSectionCappingTextureBlend->setValue(0.25);
    {
        const QColor hatchColorDefault(0, 0, 0);
        ui->pushButtonSectionCappingHatchColor->setProperty("color", hatchColorDefault);
        ui->pushButtonSectionCappingHatchColor->setStyleSheet(QString("background-color: %1").arg(hatchColorDefault.name()));
    }

    // Lighting
    ui->enableLightingCheckBox->setChecked(true);
    ui->enableShadowsCheckBox->setChecked(false);
    ui->ambientLightSlider->setValue(20);
    ui->diffuseLightSlider->setValue(80);
    ui->specularLightSlider->setValue(50);

    // Materials
    ui->comboBoxDefaultMaterial->setCurrentIndex(0);     // "Default (Neutral)"
    ui->lineEditTextureDir->clear();                     // Default: empty

    // --- UV Generation Tab ---
    ui->comboUVMethod->setCurrentIndex(0);               // "Angle-Based Smart UV"
    ui->spinAngleThreshold->setValue(60.0);
    ui->checkPreserveUVs->setChecked(true);
    ui->checkAutoPackUVs->setChecked(true);
    ui->checkRelaxUVs->setChecked(false);
    ui->checkRememberUV->setChecked(false);

    // --- Import/Export Tab ---
    // OpenCascade settings
    ui->linearDeflectionSpinBox->setValue(0.1);
    ui->angularDeflectionSpinBox->setValue(0.3);
    ui->healUntessellatedFacesCheckBox->setChecked(true);
    ui->keepColorGroupsSeparateCheckBox->setChecked(false);

    // Assimp settings
    ui->assimpGenNormalsCheckBox->setChecked(true);
    ui->assimpSmoothNormalsCheckBox->setChecked(true);
    ui->assimpCalcTangentsCheckBox->setChecked(true);
    ui->assimpOptimizeMeshCheckBox->setChecked(true);
    ui->assimpRemoveDuplicatesCheckBox->setChecked(true);
	ui->assimpAutoOrientCheckBox->setChecked(true);
	ui->assimpAutoScaleCheckBox->setChecked(true);

    // Import/Export Tab - Export
    ui->radioButtonExportScene->setChecked(true);
    ui->radioButtonExportMeshes->setChecked(false);

    // --- Debug Tab ---
    ui->enableLoggingCheckBox->setChecked(false);
	ui->enableConsoleCheckBox->setChecked(false);
    ui->logLevelComboBox->setCurrentText("Warning");
    ui->consoleBufferLinesSpinBox->setValue(20000);
    ui->profileRenderingCheckBox->setChecked(false);
    ui->showTextureDebugPanelCheckBox->setChecked(false);
    ui->importDiagnosticsCheckBox->setChecked(false);
    ui->importDiagnosticsMaxMbSpinBox->setValue(32);
    ui->interactionFastPathMbSpinBox->setValue(50);
    ui->smallPartCullSpinBox->setValue(4.0);
    ui->batchedDrawingCheckBox->setChecked(true);
    ui->batchMinMeshesSpinBox->setValue(3000);
    ui->lodMinTrianglesSpinBox->setValue(2000);
    ui->jtMergePartMeshesCheckBox->setChecked(true);
    ui->jtDecodeThreadsSpinBox->setValue(0);
    ui->jtBudgetGibSpinBox->setValue(16);
    ui->jtPrefetchMinSpinBox->setValue(16);
    ui->jtDetailLevelComboBox->setCurrentIndex(0);
    ui->jtLodMaterialVariantsCheckBox->setChecked(false);
    ui->jtExactBRepCheckBox->setChecked(false);
    ui->jtStrictCheckBox->setChecked(false);
    ui->threeDxmlStrictCheckBox->setChecked(false);
    ui->threeDxmlThreadsSpinBox->setValue(0);
    ui->threeDxmlParallelMinSpinBox->setValue(8);
    ui->inventorStrictCheckBox->setChecked(false);
    ui->usdMaxVariantMeshesSpinBox->setValue(4000);
    ui->xtSchemaDirList->clear();
    refreshXtSchemaStatus();
}

void SettingsDialog::captureAppliedState()
{
    _appliedThemeIndex = general_themeIndex;
    _appliedLanguageIndex = general_languageIndex;
    _appliedDebugEnableLogging = debug_enableLogging;
    _appliedDebugEnableConsoleOutput = debug_enableConsoleOutput;
    _appliedDebugLogLevelIndex = debug_logLevelIndex;
    _appliedDebugConsoleBufferLines = debug_consoleBufferLines;
}

void SettingsDialog::updateSettingsHint()
{
    if (!ui || !ui->label_5 || !ui->tabWidget)
        return;

    QString hint = QCoreApplication::translate("SettingsDialog",
        "Some settings apply immediately. Others take effect only for newly opened documents or after restarting the application.");

    QWidget* currentTab = ui->tabWidget->currentWidget();
    if (currentTab == ui->tabDisplay || currentTab == ui->tabRendering || currentTab == ui->tabDebug)
    {
        hint = QCoreApplication::translate("SettingsDialog",
            "Most settings on this tab apply immediately. MSAA and some graphics options may still require restarting the application.");
    }
    else if (currentTab == ui->tabImportExport)
    {
        hint = QCoreApplication::translate("SettingsDialog",
            "These settings are primarily used for newly opened documents and future imports/exports. They may not affect models that are already loaded.");
    }
    else if (currentTab == ui->tabCamera || currentTab == ui->tabUVGeneration)
    {
        hint = QCoreApplication::translate("SettingsDialog",
            "These settings are mainly used as defaults for future actions and newly opened documents.");
    }

    ui->label_5->setText(hint);
}

void SettingsDialog::blockAllChildWidgetSignals(bool block)
{
    const auto widgets = this->findChildren<QWidget*>();
    for (QWidget* widget : widgets)
        widget->blockSignals(block);
}

void SettingsDialog::syncStateFromUi()
{
    // General tab
    general_themeIndex = ui->comboBoxTheme->currentIndex();
    general_languageIndex = ui->comboBoxLanguage->currentIndex();
    general_restoreLastFile = ui->checkRestoreLastFile->isChecked();
    general_showTooltips = ui->checkTooltips->isChecked();
    general_confirmExit = ui->checkConfirmExit->isChecked();
    general_showTutorialLauncher = ui->checkTutorialLaunch->isChecked();
    general_undoLimit = ui->spinBoxUndoLimit->value();
    general_recentFilesLimit = ui->spinBoxRecentFilesLimit->value();
    general_progressiveLoading = ui->checkProgressiveLoading->isChecked();
    general_animateProgressiveFit = ui->checkAnimateProgressiveFit->isChecked();
    general_purgeRedundantNodes = ui->checkPurgeRedundantNodes->isChecked();
    general_navigationTreeFontSize = ui->spinBoxNavigationTreeFontSize->value();

    // Camera tab
    camera_projectionModeIndex = ui->comboProjectionMode->currentIndex();
    camera_defaultViewIndex = ui->comboDefaultView->currentIndex();
    camera_defaultProjectionIndex = ui->comboDefaultProjection->currentIndex();
    camera_defaultUpAxisIndex = ui->comboCameraUpAxis->currentIndex();
    camera_invertZoom = ui->checkInvertZoom->isChecked();

    // Background tab
    background_styleIndex = ui->comboBoxBackgroundStyle->currentIndex();
    background_gradientStyleIndex = ui->comboBoxGradientStyle->currentIndex();
    background_topColor = ui->pushButtonTopColor->property("color").value<QColor>();
    background_bottomColor = ui->pushButtonBottomColor->property("color").value<QColor>();

    // Display tab
    display_showBoundingBox = ui->showBoundingBoxCheckBox->isChecked();
    display_showCornerTrihedron = ui->showCornerTrihedronCheckBox->isChecked();
    display_cornerTrihedronPosition = currentCornerTrihedronPositionValue(ui->comboBoxCornerTrihedronPosition);
    display_showViewCube = isViewCubeAvailableForCornerPosition(display_cornerTrihedronPosition)
        && ui->showViewCubeCheckBox->isChecked();
    display_showVertexNormals = ui->showVertexNormalsCheckBox->isChecked();
    display_showFaceNormals = ui->showFaceNormalsCheckBox->isChecked();
    display_showWireframe = ui->showWireframeCheckBox->isChecked();
    display_fieldOfView = ui->fieldOfViewSpinBox->value();
    display_showCenterTrihedron = ui->showCenterTrihedronCheckBox->isChecked();
    if (ui->comboBoxHoverHighlightMode) {
        display_hoverHighlightMode = static_cast<HoverHighlightMode>(ui->comboBoxHoverHighlightMode->currentIndex());
    }
    display_vsync = ui->vsyncCheckBox->isChecked();
    display_defaultSkyboxHDRI = ui->comboBoxDefaultSkyboxHDRI->currentData().toString();
    display_defaultSkyboxLDRI = ui->comboBoxDefaultSkyboxLDRI->currentData().toString();
    display_overlayTextScale = ui->doubleSpinBoxOverlayTextScale->value();

    // Navigation group
    navigation_modeIndex = ui->navigationModeComboBox->currentIndex();
    navigation_mouseSensitivity = ui->mouseSensitivitySlider->value();
    navigation_wheelSensitivity = ui->zoomSensitivitySlider->value();
    navigation_invertYAxis = ui->invertYAxisCheckBox->isChecked();
    navigation_smoothNavigation = ui->smoothNavigationCheckBox->isChecked();

    // Rendering tab
    rendering_shadingModeIndex = ui->comboShadingMode->currentIndex();
    rendering_backfaceCulling = ui->checkBackfaceCulling->isChecked();
    rendering_shaderModelIndex = ui->shaderModelComboBox->currentIndex();
    rendering_shadingNormalIndex = ui->shadingNormalComboBox->currentIndex();
    rendering_msaaIndex = ui->msaaComboBox->currentIndex();
    rendering_anisotropyIndex = ui->anisotropyComboBox->currentIndex();

    // Section Capping
    sectionCapping_modeIndex = ui->comboBoxSectionCappingMode->currentIndex();
    sectionCapping_hatchPatternIndex = ui->comboBoxSectionCappingHatchPattern->currentIndex();
    sectionCapping_hatchTiling = ui->spinBoxSectionCappingHatchTiling->value();
    sectionCapping_hatchSpacingModeIndex = ui->comboBoxSectionCappingHatchSpacingMode->currentIndex();
    sectionCapping_hatchSpacingPx = ui->doubleSpinBoxSectionCappingHatchSpacingPx->value();
    sectionCapping_hatchSpacingModel = ui->doubleSpinBoxSectionCappingHatchSpacingModel->value();
    sectionCapping_hatchWidth = ui->doubleSpinBoxSectionCappingHatchWidth->value();
    sectionCapping_hatchIntensity = ui->doubleSpinBoxSectionCappingHatchIntensity->value();
    sectionCapping_textureTiling = ui->spinBoxSectionCappingTextureTiling->value();
    sectionCapping_textureBlend = ui->doubleSpinBoxSectionCappingTextureBlend->value();
    sectionCapping_hatchLineColor = ui->pushButtonSectionCappingHatchColor->property("color").value<QColor>();

    // Lighting
    lighting_enableLighting = ui->enableLightingCheckBox->isChecked();
    lighting_enableShadows = ui->enableShadowsCheckBox->isChecked();
    lighting_ambient = ui->ambientLightSlider->value();
    lighting_diffuse = ui->diffuseLightSlider->value();
    lighting_specular = ui->specularLightSlider->value();

    // Materials
    materials_defaultMaterialKey = ui->comboBoxDefaultMaterial->currentData().toString();
    materials_textureDir = ui->lineEditTextureDir->text();

    // UV Generation Tab
    uv_methodIndex = ui->comboUVMethod->currentIndex();
    uv_angleThreshold = ui->spinAngleThreshold->value();
    uv_preserveUVs = ui->checkPreserveUVs->isChecked();
    uv_autoPackUVs = ui->checkAutoPackUVs->isChecked();
    uv_relaxUVs = ui->checkRelaxUVs->isChecked();
    uv_rememberUV = ui->checkRememberUV->isChecked();

    // Import/Export Tab
    import_linearDeflection = ui->linearDeflectionSpinBox->value();
    import_angularDeflection = ui->angularDeflectionSpinBox->value();
    import_healFaces = ui->healUntessellatedFacesCheckBox->isChecked();
    import_keepColorGroupsSeparate = ui->keepColorGroupsSeparateCheckBox->isChecked();
    import_assimpGenNormals = ui->assimpGenNormalsCheckBox->isChecked();
    import_assimpSmoothNormals = ui->assimpSmoothNormalsCheckBox->isChecked();
    import_assimpCalcTangents = ui->assimpCalcTangentsCheckBox->isChecked();
    import_assimpOptimizeMesh = ui->assimpOptimizeMeshCheckBox->isChecked();
    import_assimpRemoveDuplicates = ui->assimpRemoveDuplicatesCheckBox->isChecked();
    import_assimpAutoOrientModel = ui->assimpAutoOrientCheckBox->isChecked();
    import_assimpAutoScaleModel = ui->assimpAutoScaleCheckBox->isChecked();
    export_exportScene = ui->radioButtonExportScene->isChecked();
    export_exportMeshes = ui->radioButtonExportMeshes->isChecked();

    // Debug Tab
    debug_enableLogging = ui->enableLoggingCheckBox->isChecked();
    debug_enableConsoleOutput = ui->enableConsoleCheckBox->isChecked();
    debug_logLevelIndex = ui->logLevelComboBox->currentIndex();
    debug_consoleBufferLines = ui->consoleBufferLinesSpinBox->value();
    debug_profileRendering = ui->profileRenderingCheckBox->isChecked();
    debug_showTextureDebugPanel = ui->showTextureDebugPanelCheckBox->isChecked();
}

QStringList SettingsDialog::xtSchemaFolderList() const
{
    QStringList folders;
    for (int i = 0; i < ui->xtSchemaDirList->count(); ++i)
        folders << ui->xtSchemaDirList->item(i)->text();
    return folders;
}

void SettingsDialog::refreshXtSchemaStatus()
{
    ui->xtSchemaDirStatusLabel->setText(xtSchemaStatusText(xtSchemaFolderList().join(QLatin1Char(';'))));
}

void SettingsDialog::loadSettings()
{
    blockAllChildWidgetSignals(true);

	qDebug() << "Loading settings from QSettings...";
    QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
    int iVal = settings.value("comboBoxTheme", ui->comboBoxTheme->currentIndex()).toInt();
    ui->comboBoxTheme->setCurrentIndex(iVal);
    iVal = settings.value("comboBoxLanguage", ui->comboBoxLanguage->currentIndex()).toInt();
    ui->comboBoxLanguage->setCurrentIndex(iVal);
    bool bVal = settings.value("checkRestoreLastFile", ui->checkRestoreLastFile->isChecked()).toBool();
    ui->checkRestoreLastFile->setChecked(bVal);
    bVal = settings.value("checkTooltips", ui->checkTooltips->isChecked()).toBool();
    ui->checkTooltips->setChecked(bVal);
    bVal = settings.value("checkConfirmExit", ui->checkConfirmExit->isChecked()).toBool();
    ui->checkConfirmExit->setChecked(bVal);
	bVal = settings.value("checkTutorialLaunch", ui->checkTutorialLaunch->isChecked()).toBool();
	ui->checkTutorialLaunch->setChecked(bVal);
	iVal = settings.value("spinBoxUndoLimit", ui->spinBoxUndoLimit->value()).toInt();
	ui->spinBoxUndoLimit->setValue(iVal);
	iVal = settings.value("spinBoxRecentFilesLimit", ui->spinBoxRecentFilesLimit->value()).toInt();
	ui->spinBoxRecentFilesLimit->setValue(iVal);
    bVal = settings.value("checkProgressiveLoading", ui->checkProgressiveLoading->isChecked()).toBool();
    ui->checkProgressiveLoading->setChecked(bVal);
    bVal = settings.value("checkAnimateProgressiveFit", ui->checkAnimateProgressiveFit->isChecked()).toBool();
    ui->checkAnimateProgressiveFit->setChecked(bVal);
    ui->checkPurgeRedundantNodes->setChecked(settings.value("checkPurgeRedundantNodes", true).toBool());
    // Fallback is the live QApplication font size, not ui->spinBoxNavigationTreeFontSize->value()
    // (the .ui file's static design-time placeholder) - setDefaultValues() is only ever invoked
    // from the "Restore Defaults" button, never at construction, so on a fresh install (no saved
    // key yet) that placeholder would otherwise silently become the permanent default the moment
    // the user opens Settings and clicks Apply/OK for any reason.
    iVal = settings.value("spinBoxNavigationTreeFontSize", QApplication::font().pointSize()).toInt();
    ui->spinBoxNavigationTreeFontSize->setValue(iVal);
    iVal = settings.value("comboProjectionMode", ui->comboProjectionMode->currentIndex()).toInt();
    ui->comboProjectionMode->setCurrentIndex(iVal);
    iVal = settings.value("comboDefaultView", ui->comboDefaultView->currentIndex()).toInt();
    ui->comboDefaultView->setCurrentIndex(iVal);
    iVal = settings.value("comboDefaultProjection", ui->comboDefaultProjection->currentIndex()).toInt();
    ui->comboDefaultProjection->setCurrentIndex(iVal);
    iVal = settings.value("comboCameraUpAxis", ui->comboCameraUpAxis->currentIndex()).toInt();
    ui->comboCameraUpAxis->setCurrentIndex(iVal);
    bVal = settings.value("checkInvertZoom", ui->checkInvertZoom->isChecked()).toBool();
    ui->checkInvertZoom->setChecked(bVal);
    iVal = settings.value("Background/StyleIndex", ui->comboBoxBackgroundStyle->currentIndex()).toInt();
    ui->comboBoxBackgroundStyle->setCurrentIndex(iVal);
    iVal = settings.value("Background/GradientStyle", ui->comboBoxGradientStyle->currentIndex()).toInt();
    ui->comboBoxGradientStyle->setCurrentIndex(iVal);
    {
        // Same fallback as setDefaultValues() / ViewportWidget::loadBgColorSettings() - see
        // that comment for why these three must stay in lockstep.
        QColor topColor = settings.value("Background/TopColor",
            QColor::fromRgbF(0.45f, 0.45f, 0.45f, 1.0f)).value<QColor>();
        ui->pushButtonTopColor->setProperty("color", topColor);
        ui->pushButtonTopColor->setStyleSheet(QString("background-color: %1").arg(topColor.name()));
        QColor bottomColor = settings.value("Background/BottomColor",
            QColor::fromRgbF(0.9f, 0.9f, 0.9f, 1.0f)).value<QColor>();
        ui->pushButtonBottomColor->setProperty("color", bottomColor);
        ui->pushButtonBottomColor->setStyleSheet(QString("background-color: %1").arg(bottomColor.name()));
    }
    bVal = settings.value("showBoundingBoxCheckBox", ui->showBoundingBoxCheckBox->isChecked()).toBool();
    ui->showBoundingBoxCheckBox->setChecked(bVal);
    bVal = settings.value("showVertexNormalsCheckBox", ui->showVertexNormalsCheckBox->isChecked()).toBool();
    ui->showVertexNormalsCheckBox->setChecked(bVal);
    bVal = settings.value("showFaceNormalsCheckBox", ui->showFaceNormalsCheckBox->isChecked()).toBool();
    ui->showFaceNormalsCheckBox->setChecked(bVal);
    bVal = settings.value("showCornerTrihedronCheckBox", ui->showCornerTrihedronCheckBox->isChecked()).toBool();
    ui->showCornerTrihedronCheckBox->setChecked(bVal);
    bVal = settings.value("showViewCubeCheckBox", ui->showViewCubeCheckBox->isChecked()).toBool();
    ui->showViewCubeCheckBox->setChecked(bVal);
    iVal = settings.value("comboBoxCornerTrihedronPosition", kCornerTrihedronTopRight).toInt();
    setCornerTrihedronPositionSelection(ui->comboBoxCornerTrihedronPosition, iVal);
    refreshViewCubeAvailability();
    iVal = settings.value("fieldOfViewSpinBox", ui->fieldOfViewSpinBox->value()).toInt();
    ui->fieldOfViewSpinBox->setValue(iVal);
    bVal = settings.value("showWireframeCheckBox", ui->showWireframeCheckBox->isChecked()).toBool();
    ui->showWireframeCheckBox->setChecked(bVal);
    bVal = settings.value("showCenterTrihedronCheckBox", ui->showCenterTrihedronCheckBox->isChecked()).toBool();
    ui->showCenterTrihedronCheckBox->setChecked(bVal);
    if (ui->comboBoxHoverHighlightMode) {
        iVal = settings.value("comboBoxHoverHighlightMode", ui->comboBoxHoverHighlightMode->currentIndex()).toInt();
        ui->comboBoxHoverHighlightMode->setCurrentIndex(iVal);
    }
    bVal = settings.value("vsyncCheckBox", ui->vsyncCheckBox->isChecked()).toBool();
    ui->vsyncCheckBox->setChecked(bVal);
    {
        const QString hdriName = settings.value("comboBoxDefaultSkyboxHDRI", QString()).toString();
        const int hdriIdx = ui->comboBoxDefaultSkyboxHDRI->findData(hdriName);
        if (hdriIdx >= 0)
            ui->comboBoxDefaultSkyboxHDRI->setCurrentIndex(hdriIdx);

        const QString ldriName = settings.value("comboBoxDefaultSkyboxLDRI", QString()).toString();
        const int ldriIdx = ui->comboBoxDefaultSkyboxLDRI->findData(ldriName);
        if (ldriIdx >= 0)
            ui->comboBoxDefaultSkyboxLDRI->setCurrentIndex(ldriIdx);
    }
    {
        const double overlayTextScale = settings.value("doubleSpinBoxOverlayTextScale", ui->doubleSpinBoxOverlayTextScale->value()).toDouble();
        ui->doubleSpinBoxOverlayTextScale->setValue(overlayTextScale);
    }
    iVal = settings.value("navigationModeComboBox", ui->navigationModeComboBox->currentIndex()).toInt();
    ui->navigationModeComboBox->setCurrentIndex(iVal);
    iVal = settings.value("mouseSensitivitySlider", ui->mouseSensitivitySlider->value()).toInt();
    ui->mouseSensitivitySlider->setValue(iVal);
    iVal = settings.value("wheelSensitivitySlider", ui->zoomSensitivitySlider->value()).toInt();
    ui->zoomSensitivitySlider->setValue(iVal);
    bVal = settings.value("invertYAxisCheckBox", ui->invertYAxisCheckBox->isChecked()).toBool();
    ui->invertYAxisCheckBox->setChecked(bVal);
    bVal = settings.value("smoothNavigationCheckBox", ui->smoothNavigationCheckBox->isChecked()).toBool();
    ui->smoothNavigationCheckBox->setChecked(bVal);
    iVal = settings.value("comboShadingMode", ui->comboShadingMode->currentIndex()).toInt();
    ui->comboShadingMode->setCurrentIndex(iVal);
    bVal = settings.value("checkBackfaceCulling", ui->checkBackfaceCulling->isChecked()).toBool();
    ui->checkBackfaceCulling->setChecked(bVal);
    iVal = settings.value("shaderModelComboBox", ui->shaderModelComboBox->currentIndex()).toInt();
    ui->shaderModelComboBox->setCurrentIndex(iVal);
    iVal = settings.value("shadingNormalComboBox", ui->shadingNormalComboBox->currentIndex()).toInt();
    ui->shadingNormalComboBox->setCurrentIndex(iVal);
    iVal = settings.value("msaaComboBox", ui->msaaComboBox->currentIndex()).toInt();
    ui->msaaComboBox->setCurrentIndex(iVal);
    iVal = settings.value("anisotropyComboBox", ui->anisotropyComboBox->currentIndex()).toInt();
    ui->anisotropyComboBox->setCurrentIndex(iVal);
    iVal = settings.value("sectionCappingMode", ui->comboBoxSectionCappingMode->currentIndex()).toInt();
    ui->comboBoxSectionCappingMode->setCurrentIndex(iVal);
    iVal = settings.value("sectionCappingHatchPattern", ui->comboBoxSectionCappingHatchPattern->currentIndex()).toInt();
    ui->comboBoxSectionCappingHatchPattern->setCurrentIndex(iVal);
    iVal = settings.value("sectionCappingHatchTiling", ui->spinBoxSectionCappingHatchTiling->value()).toInt();
    ui->spinBoxSectionCappingHatchTiling->setValue(iVal);
    {
        ui->comboBoxSectionCappingHatchSpacingMode->setCurrentIndex(
            settings.value("sectionCappingHatchSpacingMode", ui->comboBoxSectionCappingHatchSpacingMode->currentIndex()).toInt());
        ui->doubleSpinBoxSectionCappingHatchSpacingPx->setValue(
            settings.value("sectionCappingHatchSpacingPx", ui->doubleSpinBoxSectionCappingHatchSpacingPx->value()).toDouble());
        ui->doubleSpinBoxSectionCappingHatchSpacingModel->setValue(
            settings.value("sectionCappingHatchSpacingModelUnits", ui->doubleSpinBoxSectionCappingHatchSpacingModel->value()).toDouble());
        ui->doubleSpinBoxSectionCappingHatchWidth->setValue(
            settings.value("sectionCappingHatchWidthPx", ui->doubleSpinBoxSectionCappingHatchWidth->value()).toDouble());
        on_comboBoxSectionCappingHatchSpacingMode_currentIndexChanged();
        const double hatchIntensity = settings.value("sectionCappingHatchIntensity", ui->doubleSpinBoxSectionCappingHatchIntensity->value()).toDouble();
        ui->doubleSpinBoxSectionCappingHatchIntensity->setValue(hatchIntensity);
        ui->spinBoxSectionCappingTextureTiling->setValue(
            settings.value("sectionCappingTextureTiling", ui->spinBoxSectionCappingTextureTiling->value()).toInt());
        ui->doubleSpinBoxSectionCappingTextureBlend->setValue(
            settings.value("sectionCappingTextureBlend", ui->doubleSpinBoxSectionCappingTextureBlend->value()).toDouble());
        const QColor hatchColor = settings.value("sectionCappingHatchLineColor", QColor(0, 0, 0)).value<QColor>();
        ui->pushButtonSectionCappingHatchColor->setProperty("color", hatchColor);
        ui->pushButtonSectionCappingHatchColor->setStyleSheet(QString("background-color: %1").arg(hatchColor.name()));
    }
    bVal = settings.value("enableLightingCheckBox", ui->enableLightingCheckBox->isChecked()).toBool();
    ui->enableLightingCheckBox->setChecked(bVal);
    bVal = settings.value("enableShadowsCheckBox", ui->enableShadowsCheckBox->isChecked()).toBool();
    ui->enableShadowsCheckBox->setChecked(bVal);
    iVal = settings.value("ambientLightSlider", ui->ambientLightSlider->value()).toInt();
    ui->ambientLightSlider->setValue(iVal);
    iVal = settings.value("diffuseLightSlider", ui->diffuseLightSlider->value()).toInt();
    ui->diffuseLightSlider->setValue(iVal);
    iVal = settings.value("specularLightSlider", ui->specularLightSlider->value()).toInt();
    ui->specularLightSlider->setValue(iVal);
    QString sval = settings.value("lineEditTextureDir", ui->lineEditTextureDir->text()).toString();
    ui->lineEditTextureDir->setText(sval);
    sval = settings.value("comboBoxDefaultMaterial", ui->comboBoxDefaultMaterial->currentData().toString()).toString();
    {
        const int idx = ui->comboBoxDefaultMaterial->findData(sval);
        ui->comboBoxDefaultMaterial->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    iVal = settings.value("UVMethod", ui->comboUVMethod->currentIndex()).toInt();
    ui->comboUVMethod->setCurrentIndex(iVal);
    double dVal = settings.value("angleThreshold", ui->spinAngleThreshold->value()).toDouble();
    ui->spinAngleThreshold->setValue(dVal);
    bVal = settings.value("preserveAspectRatio", ui->checkPreserveUVs->isChecked()).toBool();
    ui->checkPreserveUVs->setChecked(bVal);
    bVal = settings.value("enablePacking", ui->checkAutoPackUVs->isChecked()).toBool();
    ui->checkAutoPackUVs->setChecked(bVal);
    bVal = settings.value("enableRelaxation", ui->checkRelaxUVs->isChecked()).toBool();
    ui->checkRelaxUVs->setChecked(bVal);
    bVal = settings.value("RememberUVMethod", ui->checkRememberUV->isChecked()).toBool();
    ui->checkRememberUV->setChecked(bVal);
    dVal = settings.value("linearDeflectionSpinBox", ui->linearDeflectionSpinBox->value()).toDouble();
    ui->linearDeflectionSpinBox->setValue(dVal);
    dVal = settings.value("angularDeflectionSpinBox", ui->angularDeflectionSpinBox->value()).toDouble();
    ui->angularDeflectionSpinBox->setValue(dVal);
    bVal = settings.value("healUntessellatedFacesCheckBox", ui->healUntessellatedFacesCheckBox->isChecked()).toBool();
    ui->healUntessellatedFacesCheckBox->setChecked(bVal);
    bVal = settings.value("keepColorGroupsSeparateCheckBox", ui->keepColorGroupsSeparateCheckBox->isChecked()).toBool();
    ui->keepColorGroupsSeparateCheckBox->setChecked(bVal);
    bVal = settings.value("assimpGenNormalsCheckBox", ui->assimpGenNormalsCheckBox->isChecked()).toBool();
    ui->assimpGenNormalsCheckBox->setChecked(bVal);
    bVal = settings.value("assimpSmoothNormalsCheckBox", ui->assimpSmoothNormalsCheckBox->isChecked()).toBool();
    ui->assimpSmoothNormalsCheckBox->setChecked(bVal);
    bVal = settings.value("assimpCalcTangentsCheckBox", ui->assimpCalcTangentsCheckBox->isChecked()).toBool();
    ui->assimpCalcTangentsCheckBox->setChecked(bVal);
    bVal = settings.value("assimpOptimizeMeshCheckBox", ui->assimpOptimizeMeshCheckBox->isChecked()).toBool();
    ui->assimpOptimizeMeshCheckBox->setChecked(bVal);
    bVal = settings.value("assimpRemoveDuplicatesCheckBox", ui->assimpRemoveDuplicatesCheckBox->isChecked()).toBool();
    ui->assimpRemoveDuplicatesCheckBox->setChecked(bVal);
    bVal = settings.value("assimpAutoOrientCheckBox", ui->assimpAutoOrientCheckBox->isChecked()).toBool();
    ui->assimpAutoOrientCheckBox->setChecked(bVal);
    bVal = settings.value("assimpAutoScaleCheckBox", ui->assimpAutoScaleCheckBox->isChecked()).toBool();
    ui->assimpAutoScaleCheckBox->setChecked(bVal);
	bVal = settings.value("radioButtonExportScene", ui->radioButtonExportScene->isChecked()).toBool();
	ui->radioButtonExportScene->setChecked(bVal);
	bVal = settings.value("radioButtonExportMeshes", ui->radioButtonExportMeshes->isChecked()).toBool();
	ui->radioButtonExportMeshes->setChecked(bVal);
    bVal = settings.value("enableLoggingCheckBox", ui->enableLoggingCheckBox->isChecked()).toBool();
    ui->enableLoggingCheckBox->setChecked(bVal);
	bVal = settings.value("enableConsoleCheckBox", ui->enableConsoleCheckBox->isChecked()).toBool();
	ui->enableConsoleCheckBox->setChecked(bVal);
    iVal = settings.value("logLevelComboBox", ui->logLevelComboBox->currentIndex()).toInt();
    ui->logLevelComboBox->setCurrentIndex(iVal);
    iVal = settings.value("consoleBufferLinesSpinBox", ui->consoleBufferLinesSpinBox->value()).toInt();
    ui->consoleBufferLinesSpinBox->setValue(iVal);
    bVal = settings.value("profileRenderingCheckBox", ui->profileRenderingCheckBox->isChecked()).toBool();
    ui->profileRenderingCheckBox->setChecked(bVal);
    bVal = settings.value("showTextureDebugPanelCheckBox", ui->showTextureDebugPanelCheckBox->isChecked()).toBool();
    ui->showTextureDebugPanelCheckBox->setChecked(bVal);
    ui->importDiagnosticsCheckBox->setChecked(settings.value("importDiagnostics", false).toBool());
    ui->importDiagnosticsMaxMbSpinBox->setValue(settings.value("importDiagnosticsMaxMB", 32).toInt());
    ui->interactionFastPathMbSpinBox->setValue(settings.value("interactionFastPathMB", 50).toInt());
    ui->smallPartCullSpinBox->setValue(settings.value("smallPartCullPixels", 4.0).toDouble());
    ui->batchedDrawingCheckBox->setChecked(settings.value("batchedDrawing", true).toBool());
    ui->batchMinMeshesSpinBox->setValue(settings.value("batchMinMeshes", 3000).toInt());
    ui->lodMinTrianglesSpinBox->setValue(settings.value("lodMinTriangles", 2000).toInt());
    ui->jtMergePartMeshesCheckBox->setChecked(settings.value("jtMergePartMeshes", true).toBool());
    ui->jtDecodeThreadsSpinBox->setValue(settings.value("jtDecodeThreads", 0).toInt());
    ui->jtBudgetGibSpinBox->setValue(settings.value("jtBudgetGiB", 16).toInt());
    ui->jtPrefetchMinSpinBox->setValue(settings.value("jtPrefetchMin", 16).toInt());
    ui->jtDetailLevelComboBox->setCurrentIndex(qBound(0, settings.value("jtDetailLevel", 0).toInt(), 3));
    ui->jtLodMaterialVariantsCheckBox->setChecked(settings.value("jtLodMaterialVariants", false).toBool());
    ui->jtExactBRepCheckBox->setChecked(settings.value("jtExactBRep", false).toBool());
    ui->jtStrictCheckBox->setChecked(settings.value("jtStrict", false).toBool());
    ui->threeDxmlStrictCheckBox->setChecked(settings.value("threeDxmlStrict", false).toBool());
    ui->threeDxmlThreadsSpinBox->setValue(settings.value("threeDxmlThreads", 0).toInt());
    ui->threeDxmlParallelMinSpinBox->setValue(settings.value("threeDxmlParallelMin", 8).toInt());
    ui->inventorStrictCheckBox->setChecked(settings.value("inventorStrict", false).toBool());
    ui->usdMaxVariantMeshesSpinBox->setValue(settings.value("usdMaxVariantMeshes", 4000).toInt());
    ui->xtSchemaDirList->clear();
    for (const QString& folder : settings.value("xtSchemaDir").toString().split(QLatin1Char(';'), Qt::SkipEmptyParts))
        if (!folder.trimmed().isEmpty())
            ui->xtSchemaDirList->addItem(QDir::toNativeSeparators(folder.trimmed()));
    refreshXtSchemaStatus();

    blockAllChildWidgetSignals(false);
    syncStateFromUi();
    captureAppliedState();
}

void SettingsDialog::restoreDefaults()
{
    qDebug() << "Restoring default settings...";
    // Helper lambda to safely restore widget values
    auto restoreWidget = [](QWidget* widget, const QVariant& defaultValue) {
        if (!widget || !defaultValue.isValid()) return;

        // Handle different widget types appropriately
        if (auto* comboBox = qobject_cast<QComboBox*>(widget))
        {
            int index = defaultValue.toInt();
            if (index >= 0 && index < comboBox->count())
            {
                comboBox->setCurrentIndex(index);
            }
        }
        else if (auto* checkBox = qobject_cast<QCheckBox*>(widget))
        {
            checkBox->setChecked(defaultValue.toBool());
        }
        else if (auto* spinBox = qobject_cast<QSpinBox*>(widget))
        {
            spinBox->setValue(defaultValue.toInt());
        }
        else if (auto* doubleSpinBox = qobject_cast<QDoubleSpinBox*>(widget))
        {
            doubleSpinBox->setValue(defaultValue.toDouble());
        }
        else if (auto* slider = qobject_cast<QSlider*>(widget))
        {
            slider->setValue(defaultValue.toInt());
        }
        else if (auto* lineEdit = qobject_cast<QLineEdit*>(widget))
        {
            lineEdit->setText(defaultValue.toString());
        }
        else if (auto* pushButton = qobject_cast<QPushButton*>(widget))
        {
            // For color buttons, restore the color property
            if (widget->objectName().contains("Color"))
            {
                QColor color = defaultValue.value<QColor>();
                if (color.isValid())
                {
                    widget->setStyleSheet(QString("background-color: %1").arg(color.name()));
                    widget->setProperty("color", color);
                }
            }
        }
        };

    // List of all widgets that need to be restored
    QList<QWidget*> widgetsToRestore = {
        ui->comboBoxTheme, ui->comboBoxLanguage,
		ui->checkRestoreLastFile, ui->checkTooltips, ui->checkConfirmExit, ui->checkTutorialLaunch, ui->spinBoxUndoLimit, ui->spinBoxRecentFilesLimit,
		ui->checkProgressiveLoading,
        ui->checkPurgeRedundantNodes,
        ui->comboProjectionMode, ui->comboDefaultView, ui->comboDefaultProjection,
        ui->comboCameraUpAxis,
        ui->checkInvertZoom,
        ui->comboBoxBackgroundStyle, ui->pushButtonTopColor, ui->pushButtonBottomColor,
        ui->comboBoxGradientStyle, ui->comboBoxDefaultSkyboxHDRI, ui->comboBoxDefaultSkyboxLDRI, ui->vsyncCheckBox,
        ui->showBoundingBoxCheckBox, ui->showVertexNormalsCheckBox,
        ui->showFaceNormalsCheckBox, ui->showCornerTrihedronCheckBox,
        ui->showViewCubeCheckBox,
        ui->comboBoxCornerTrihedronPosition, ui->fieldOfViewSpinBox,
        ui->showWireframeCheckBox, ui->showCenterTrihedronCheckBox,
        ui->navigationModeComboBox, ui->mouseSensitivitySlider, ui->zoomSensitivitySlider,
        ui->invertYAxisCheckBox, ui->smoothNavigationCheckBox, ui->comboShadingMode,
        ui->checkBackfaceCulling, ui->shaderModelComboBox,
        ui->shadingNormalComboBox,
        ui->msaaComboBox, ui->anisotropyComboBox, ui->enableLightingCheckBox,
        ui->enableShadowsCheckBox, ui->ambientLightSlider, ui->diffuseLightSlider,
        ui->specularLightSlider, ui->lineEditTextureDir, ui->comboBoxDefaultMaterial,
        ui->comboUVMethod, ui->spinAngleThreshold, ui->checkPreserveUVs,
        ui->checkAutoPackUVs, ui->checkRelaxUVs,
        ui->checkRememberUV, ui->buttonResetUVPrompt,
        ui->linearDeflectionSpinBox, ui->angularDeflectionSpinBox, ui->healUntessellatedFacesCheckBox,
        ui->keepColorGroupsSeparateCheckBox,
        ui->assimpGenNormalsCheckBox, ui->assimpSmoothNormalsCheckBox,
        ui->assimpCalcTangentsCheckBox, ui->assimpOptimizeMeshCheckBox, ui->assimpRemoveDuplicatesCheckBox,
		ui->assimpAutoOrientCheckBox,
		ui->assimpAutoScaleCheckBox,
        ui->radioButtonExportScene, ui->radioButtonExportMeshes,
        ui->enableLoggingCheckBox, ui->enableConsoleCheckBox, ui->logLevelComboBox,
        ui->consoleBufferLinesSpinBox,
        ui->profileRenderingCheckBox,
        ui->showTextureDebugPanelCheckBox,
        ui->importDiagnosticsCheckBox, ui->importDiagnosticsMaxMbSpinBox, ui->interactionFastPathMbSpinBox,
        ui->smallPartCullSpinBox, ui->batchedDrawingCheckBox, ui->batchMinMeshesSpinBox, ui->lodMinTrianglesSpinBox, ui->jtMergePartMeshesCheckBox, ui->jtDecodeThreadsSpinBox,
        ui->jtBudgetGibSpinBox, ui->jtPrefetchMinSpinBox, ui->jtDetailLevelComboBox, ui->jtLodMaterialVariantsCheckBox, ui->jtExactBRepCheckBox, ui->jtStrictCheckBox, ui->threeDxmlStrictCheckBox,
        ui->threeDxmlThreadsSpinBox, ui->threeDxmlParallelMinSpinBox, ui->inventorStrictCheckBox, ui->usdMaxVariantMeshesSpinBox,
        ui->clearCacheButton
    };

    // Restore all widgets using the helper function
    for (QWidget* widget : widgetsToRestore)
    {
        if (widget)
        {
            restoreWidget(widget, widget->property("defaultValue"));
        }
    }

    qDebug() << "Default settings restored successfully.";
}

// General tab
void SettingsDialog::on_comboBoxTheme_currentIndexChanged()
{
    general_themeIndex = ui->comboBoxTheme->currentIndex();
}

void SettingsDialog::on_comboBoxLanguage_currentIndexChanged()
{
    general_languageIndex = ui->comboBoxLanguage->currentIndex();    
}

void SettingsDialog::on_checkRestoreLastFile_stateChanged()
{
    general_restoreLastFile = ui->checkRestoreLastFile->isChecked();
}

void SettingsDialog::on_checkTooltips_stateChanged()
{
    general_showTooltips = ui->checkTooltips->isChecked();
}

void SettingsDialog::on_checkConfirmExit_stateChanged()
{
    general_confirmExit = ui->checkConfirmExit->isChecked();
}

void SettingsDialog::on_checkTutorialLaunch_stateChanged()
{
	general_showTutorialLauncher = ui->checkTutorialLaunch->isChecked();
}

void SettingsDialog::on_spinBoxUndoLimit_valueChanged()
{
	general_undoLimit = ui->spinBoxUndoLimit->value();
}

void SettingsDialog::on_spinBoxRecentFilesLimit_valueChanged()
{
	general_recentFilesLimit = ui->spinBoxRecentFilesLimit->value();
}

// Camera tab
void SettingsDialog::on_comboProjectionMode_currentIndexChanged()
{
    camera_projectionModeIndex = ui->comboProjectionMode->currentIndex();
}

void SettingsDialog::on_comboDefaultView_currentIndexChanged()
{
    camera_defaultViewIndex = ui->comboDefaultView->currentIndex();
}

void SettingsDialog::on_comboDefaultProjection_currentIndexChanged()
{
    camera_defaultProjectionIndex = ui->comboDefaultProjection->currentIndex();
}

void SettingsDialog::on_comboCameraUpAxis_currentIndexChanged()
{
    camera_defaultUpAxisIndex = ui->comboCameraUpAxis->currentIndex();
}

void SettingsDialog::on_checkInvertZoom_stateChanged()
{
    camera_invertZoom = ui->checkInvertZoom->isChecked();
}

// Background tab
void SettingsDialog::on_comboBoxBackgroundStyle_currentIndexChanged()
{
    background_styleIndex = ui->comboBoxBackgroundStyle->currentIndex();
}

void SettingsDialog::on_pushButtonTopColor_clicked()
{
    QColor current = ui->pushButtonTopColor->property("color").value<QColor>();
    QColor chosen = QColorDialog::getColor(current.isValid() ? current : QColor(128, 128, 128), this, tr("Select Top Color"));
    if (chosen.isValid())
    {
        ui->pushButtonTopColor->setProperty("color", chosen);
        ui->pushButtonTopColor->setStyleSheet(QString("background-color: %1").arg(chosen.name()));
        background_topColor = chosen;
    }
}

void SettingsDialog::on_pushButtonBottomColor_clicked()
{
    QColor current = ui->pushButtonBottomColor->property("color").value<QColor>();
    QColor chosen = QColorDialog::getColor(current.isValid() ? current : QColor(64, 64, 64), this, tr("Select Bottom Color"));
    if (chosen.isValid())
    {
        ui->pushButtonBottomColor->setProperty("color", chosen);
        ui->pushButtonBottomColor->setStyleSheet(QString("background-color: %1").arg(chosen.name()));
        background_bottomColor = chosen;
    }
}

void SettingsDialog::on_comboBoxGradientStyle_currentIndexChanged()
{
    background_gradientStyleIndex = ui->comboBoxGradientStyle->currentIndex();
}

// Display tab
void SettingsDialog::on_showBoundingBoxCheckBox_stateChanged()
{
    display_showBoundingBox = ui->showBoundingBoxCheckBox->isChecked();
}

void SettingsDialog::on_showCornerTrihedronCheckBox_stateChanged()
{
    display_showCornerTrihedron = ui->showCornerTrihedronCheckBox->isChecked();
}

void SettingsDialog::on_showViewCubeCheckBox_stateChanged()
{
    display_showViewCube = ui->showViewCubeCheckBox->isChecked();
}

void SettingsDialog::on_comboBoxCornerTrihedronPosition_currentIndexChanged()
{
    display_cornerTrihedronPosition = currentCornerTrihedronPositionValue(ui->comboBoxCornerTrihedronPosition);
    refreshViewCubeAvailability();
    display_showViewCube = ui->showViewCubeCheckBox->isChecked();
}

void SettingsDialog::on_fieldOfViewSpinBox_valueChanged()
{
    display_fieldOfView = ui->fieldOfViewSpinBox->value();
}

void SettingsDialog::on_showVertexNormalsCheckBox_stateChanged()
{
    display_showVertexNormals = ui->showVertexNormalsCheckBox->isChecked();
}

void SettingsDialog::on_showFaceNormalsCheckBox_stateChanged()
{
    display_showFaceNormals = ui->showFaceNormalsCheckBox->isChecked();
}

void SettingsDialog::on_showWireframeCheckBox_stateChanged()
{
    display_showWireframe = ui->showWireframeCheckBox->isChecked();
}

void SettingsDialog::on_showCenterTrihedronCheckBox_stateChanged()
{
    display_showCenterTrihedron = ui->showCenterTrihedronCheckBox->isChecked();
}

// Navigation group
void SettingsDialog::on_navigationModeComboBox_currentIndexChanged()
{
    navigation_modeIndex = ui->navigationModeComboBox->currentIndex();
}

void SettingsDialog::on_mouseSensitivitySlider_valueChanged()
{
    navigation_mouseSensitivity = ui->mouseSensitivitySlider->value();
}

void SettingsDialog::on_zoomSensitivitySlider_valueChanged()
{
    navigation_wheelSensitivity = ui->zoomSensitivitySlider->value();
}

void SettingsDialog::on_invertYAxisCheckBox_stateChanged()
{
    navigation_invertYAxis = ui->invertYAxisCheckBox->isChecked();
}

void SettingsDialog::on_smoothNavigationCheckBox_stateChanged()
{
    navigation_smoothNavigation = ui->smoothNavigationCheckBox->isChecked();
}

// Rendering tab
void SettingsDialog::on_comboShadingMode_currentIndexChanged()
{
    rendering_shadingModeIndex = ui->comboShadingMode->currentIndex();
}

void SettingsDialog::on_checkBackfaceCulling_stateChanged()
{
    rendering_backfaceCulling = ui->checkBackfaceCulling->isChecked();
}

void SettingsDialog::on_shaderModelComboBox_currentIndexChanged()
{
    rendering_shaderModelIndex = ui->shaderModelComboBox->currentIndex();
}

void SettingsDialog::on_shadingNormalComboBox_currentIndexChanged()
{
    rendering_shadingNormalIndex = ui->shadingNormalComboBox->currentIndex();
}

void SettingsDialog::on_msaaComboBox_currentIndexChanged()
{
    rendering_msaaIndex = ui->msaaComboBox->currentIndex();    
    QMessageBox::information(this, tr("MSAA Change"), tr("Please restart the application for the MSAA change to take effect."));
}

void SettingsDialog::on_anisotropyComboBox_currentIndexChanged()
{
    rendering_anisotropyIndex = ui->anisotropyComboBox->currentIndex();
}

// Section Capping
void SettingsDialog::on_comboBoxSectionCappingMode_currentIndexChanged()
{
    sectionCapping_modeIndex = ui->comboBoxSectionCappingMode->currentIndex();
    on_comboBoxSectionCappingHatchSpacingMode_currentIndexChanged(); // refresh which hatch controls apply
}

void SettingsDialog::on_comboBoxSectionCappingHatchPattern_currentIndexChanged()
{
    sectionCapping_hatchPatternIndex = ui->comboBoxSectionCappingHatchPattern->currentIndex();
}

void SettingsDialog::on_spinBoxSectionCappingHatchTiling_valueChanged()
{
    sectionCapping_hatchTiling = ui->spinBoxSectionCappingHatchTiling->value();
}

void SettingsDialog::on_comboBoxSectionCappingHatchSpacingMode_currentIndexChanged()
{
    sectionCapping_hatchSpacingModeIndex = ui->comboBoxSectionCappingHatchSpacingMode->currentIndex();
    // The hatch controls only apply to the Procedural cap fill and the texture controls to the Textured one; within the
    // procedural fill only the spacing value that the chosen spacing mode uses is shown. Inapplicable rows are hidden.
    const bool procedural = ui->comboBoxSectionCappingMode->currentIndex() == 0;
    const auto show = [](QWidget* label, QWidget* field, bool visible)
    {
        label->setVisible(visible);
        field->setVisible(visible);
    };
    show(ui->labelSectionCappingHatchPattern, ui->comboBoxSectionCappingHatchPattern, procedural);
    show(ui->labelSectionCappingHatchSpacingMode, ui->comboBoxSectionCappingHatchSpacingMode, procedural);
    show(ui->labelSectionCappingHatchSpacingPx, ui->doubleSpinBoxSectionCappingHatchSpacingPx,
        procedural && sectionCapping_hatchSpacingModeIndex == 0);
    show(ui->labelSectionCappingHatchSpacingModel, ui->doubleSpinBoxSectionCappingHatchSpacingModel,
        procedural && sectionCapping_hatchSpacingModeIndex == 1);
    show(ui->labelSectionCappingHatchTiling, ui->spinBoxSectionCappingHatchTiling,
        procedural && sectionCapping_hatchSpacingModeIndex == 2);
    show(ui->labelSectionCappingHatchWidth, ui->doubleSpinBoxSectionCappingHatchWidth, procedural);
    show(ui->labelSectionCappingHatchIntensity, ui->doubleSpinBoxSectionCappingHatchIntensity, procedural);
    show(ui->labelSectionCappingHatchColor, ui->pushButtonSectionCappingHatchColor, procedural);
    show(ui->labelSectionCappingTextureTiling, ui->spinBoxSectionCappingTextureTiling, !procedural);
    show(ui->labelSectionCappingTextureBlend, ui->doubleSpinBoxSectionCappingTextureBlend, !procedural);
}

void SettingsDialog::on_doubleSpinBoxSectionCappingHatchSpacingPx_valueChanged()
{
    sectionCapping_hatchSpacingPx = ui->doubleSpinBoxSectionCappingHatchSpacingPx->value();
}

void SettingsDialog::on_doubleSpinBoxSectionCappingHatchSpacingModel_valueChanged()
{
    sectionCapping_hatchSpacingModel = ui->doubleSpinBoxSectionCappingHatchSpacingModel->value();
}

void SettingsDialog::on_doubleSpinBoxSectionCappingHatchWidth_valueChanged()
{
    sectionCapping_hatchWidth = ui->doubleSpinBoxSectionCappingHatchWidth->value();
}

void SettingsDialog::on_spinBoxSectionCappingTextureTiling_valueChanged()
{
    sectionCapping_textureTiling = ui->spinBoxSectionCappingTextureTiling->value();
}

void SettingsDialog::on_doubleSpinBoxSectionCappingTextureBlend_valueChanged()
{
    sectionCapping_textureBlend = ui->doubleSpinBoxSectionCappingTextureBlend->value();
}

void SettingsDialog::on_doubleSpinBoxSectionCappingHatchIntensity_valueChanged()
{
    sectionCapping_hatchIntensity = ui->doubleSpinBoxSectionCappingHatchIntensity->value();
}

void SettingsDialog::on_pushButtonSectionCappingHatchColor_clicked()
{
    QColor current = ui->pushButtonSectionCappingHatchColor->property("color").value<QColor>();
    QColor chosen = QColorDialog::getColor(current.isValid() ? current : QColor(0, 0, 0), this, tr("Select Hatch Line Color"));
    if (chosen.isValid())
    {
        ui->pushButtonSectionCappingHatchColor->setProperty("color", chosen);
        ui->pushButtonSectionCappingHatchColor->setStyleSheet(QString("background-color: %1").arg(chosen.name()));
        sectionCapping_hatchLineColor = chosen;
    }
}

// Lighting
void SettingsDialog::on_enableLightingCheckBox_stateChanged()
{
    lighting_enableLighting = ui->enableLightingCheckBox->isChecked();
}

void SettingsDialog::on_enableShadowsCheckBox_stateChanged()
{
    lighting_enableShadows = ui->enableShadowsCheckBox->isChecked();
}

void SettingsDialog::on_ambientLightSlider_valueChanged()
{
    lighting_ambient = ui->ambientLightSlider->value();
}

void SettingsDialog::on_diffuseLightSlider_valueChanged()
{
    lighting_diffuse = ui->diffuseLightSlider->value();
}

void SettingsDialog::on_specularLightSlider_valueChanged()
{
    lighting_specular = ui->specularLightSlider->value();
}

// Materials
void SettingsDialog::on_comboBoxDefaultMaterial_currentIndexChanged()
{
    materials_defaultMaterialKey = ui->comboBoxDefaultMaterial->currentData().toString();
}

void SettingsDialog::on_lineEditTextureDir_textChanged()
{
    materials_textureDir = ui->lineEditTextureDir->text();
}

// UV Generation Tab
void SettingsDialog::on_comboUVMethod_currentIndexChanged()
{
    uv_methodIndex = ui->comboUVMethod->currentIndex();
}

void SettingsDialog::on_spinAngleThreshold_valueChanged()
{
    uv_angleThreshold = ui->spinAngleThreshold->value();
}

void SettingsDialog::on_checkPreserveUVs_stateChanged()
{
    uv_preserveUVs = ui->checkPreserveUVs->isChecked();
}

void SettingsDialog::on_checkAutoPackUVs_stateChanged()
{
    uv_autoPackUVs = ui->checkAutoPackUVs->isChecked();
}

void SettingsDialog::on_checkRelaxUVs_stateChanged()
{
    uv_relaxUVs = ui->checkRelaxUVs->isChecked();
}

void SettingsDialog::on_checkRememberUV_stateChanged()
{
    uv_rememberUV = ui->checkRememberUV->isChecked();
}

void SettingsDialog::on_buttonResetUVPrompt_clicked()
{
    QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
    settings.remove("UVMethod");
    settings.remove("RememberUVMethod");

    qDebug() << "UV Prompt settings have been reset.";
    QMessageBox::information(this, tr("Settings Reset"), tr("UV Prompt settings have been cleared."));
}

// Import/Export Tab - OpenCascade
void SettingsDialog::on_linearDeflectionSpinBox_valueChanged()
{
    import_linearDeflection = ui->linearDeflectionSpinBox->value();
}

void SettingsDialog::on_angularDeflectionSpinBox_valueChanged()
{
    import_angularDeflection = ui->angularDeflectionSpinBox->value();
}

void SettingsDialog::on_healUntessellatedFacesCheckBox_stateChanged()
{
    import_healFaces = ui->healUntessellatedFacesCheckBox->isChecked();
}

void SettingsDialog::on_keepColorGroupsSeparateCheckBox_stateChanged()
{
    import_keepColorGroupsSeparate = ui->keepColorGroupsSeparateCheckBox->isChecked();
}

// Import/Export Tab - Assimp
void SettingsDialog::on_assimpGenNormalsCheckBox_stateChanged()
{
    import_assimpGenNormals = ui->assimpGenNormalsCheckBox->isChecked();
}

void SettingsDialog::on_assimpSmoothNormalsCheckBox_stateChanged()
{
    import_assimpSmoothNormals = ui->assimpSmoothNormalsCheckBox->isChecked();
}

void SettingsDialog::on_assimpCalcTangentsCheckBox_stateChanged()
{
    import_assimpCalcTangents = ui->assimpCalcTangentsCheckBox->isChecked();
}

void SettingsDialog::on_assimpOptimizeMeshCheckBox_stateChanged()
{
    import_assimpOptimizeMesh = ui->assimpOptimizeMeshCheckBox->isChecked();
}

void SettingsDialog::on_assimpRemoveDuplicatesCheckBox_stateChanged()
{
    import_assimpRemoveDuplicates = ui->assimpRemoveDuplicatesCheckBox->isChecked();
}

void SettingsDialog::on_assimpAutoOrientCheckBox_stateChanged()
{
	import_assimpAutoOrientModel = ui->assimpAutoOrientCheckBox->isChecked();
}

void SettingsDialog::on_assimpAutoScaleCheckBox_stateChanged()
{
	import_assimpAutoScaleModel = ui->assimpAutoScaleCheckBox->isChecked();
}

void SettingsDialog::on_radioButtonExportScene_toggled(bool checked)
{
	export_exportScene = checked;
}

void SettingsDialog::on_radioButtonExportMeshes_toggled(bool checked)
{
	export_exportMeshes = checked;
}

void SettingsDialog::on_checkProgressiveLoading_stateChanged()
{
    general_progressiveLoading = ui->checkProgressiveLoading->isChecked();
}

void SettingsDialog::on_checkAnimateProgressiveFit_stateChanged()
{
    general_animateProgressiveFit = ui->checkAnimateProgressiveFit->isChecked();
}

void SettingsDialog::on_checkPurgeRedundantNodes_stateChanged()
{
    general_purgeRedundantNodes = ui->checkPurgeRedundantNodes->isChecked();
}

void SettingsDialog::on_spinBoxNavigationTreeFontSize_valueChanged()
{
    general_navigationTreeFontSize = ui->spinBoxNavigationTreeFontSize->value();
}

void SettingsDialog::on_vsyncCheckBox_stateChanged()
{
    display_vsync = ui->vsyncCheckBox->isChecked();
}

void SettingsDialog::on_doubleSpinBoxOverlayTextScale_valueChanged()
{
    display_overlayTextScale = ui->doubleSpinBoxOverlayTextScale->value();
}

void SettingsDialog::on_comboBoxDefaultSkyboxHDRI_currentIndexChanged()
{
    display_defaultSkyboxHDRI = ui->comboBoxDefaultSkyboxHDRI->currentData().toString();
}

void SettingsDialog::on_comboBoxDefaultSkyboxLDRI_currentIndexChanged()
{
    display_defaultSkyboxLDRI = ui->comboBoxDefaultSkyboxLDRI->currentData().toString();
}

// Debug Tab
void SettingsDialog::on_enableLoggingCheckBox_stateChanged()
{
    debug_enableLogging = ui->enableLoggingCheckBox->isChecked();
}

void SettingsDialog::on_enableConsoleCheckBox_stateChanged()
{
	debug_enableConsoleOutput = ui->enableConsoleCheckBox->isChecked();
}

void SettingsDialog::on_logLevelComboBox_currentIndexChanged()
{
    debug_logLevelIndex = ui->logLevelComboBox->currentIndex();
}

void SettingsDialog::on_consoleBufferLinesSpinBox_valueChanged()
{
    debug_consoleBufferLines = ui->consoleBufferLinesSpinBox->value();
}

void SettingsDialog::on_profileRenderingCheckBox_stateChanged()
{
    debug_profileRendering = ui->profileRenderingCheckBox->isChecked();
}

void SettingsDialog::on_showTextureDebugPanelCheckBox_stateChanged()
{
    debug_showTextureDebugPanel = ui->showTextureDebugPanelCheckBox->isChecked();
    emit textureDebugPanelVisibilityChanged(debug_showTextureDebugPanel);
}

void SettingsDialog::on_clearCacheButton_clicked()
{
    emit clearCachesRequested();
}

