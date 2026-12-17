#include "SimulationPanel.h"

#include "InspectorDensity.h"
#include "LengthUnits.h"
#include "ResultUnits.h"
#include "SimulationGlyphs.h"
#include "SimulationVolume.h"
#include "SimulationTransferFunctionWidget.h"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QDoubleSpinBox>
#include <QDoubleValidator>
#include <QLabel>
#include <QLocale>
#include <QSignalBlocker>
#include <QPushButton>
#include <QScrollArea>
#include <QPointer>
#include <QTimer>
#include <QSettings>
#include <QSpinBox>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace
{
	// QDoubleSpinBox rejects scientific notation while typing ("1e9" is not accepted), but stress values are
	// naturally written that way. This subclass validates and parses through a QDoubleValidator in scientific
	// notation, and shows values with significant digits ('g'), so 2.2e9 reads "2.2035e+09" and 0.75 stays "0.75".
	class ScientificSpinBox : public QDoubleSpinBox
	{
	public:
		using QDoubleSpinBox::QDoubleSpinBox;

		QValidator::State validate(QString& text, int& pos) const override
		{
			QDoubleValidator validator(minimum(), maximum(), 1000);
			validator.setNotation(QDoubleValidator::ScientificNotation);
			validator.setLocale(locale());
			return validator.validate(text, pos);
		}

		double valueFromText(const QString& text) const override
		{
			bool ok = false;
			double v = locale().toDouble(text.trimmed(), &ok);
			if (!ok)
				v = QLocale::c().toDouble(text.trimmed(), &ok); // also accept '.' as the decimal separator
			return ok ? v : value();
		}

		QString textFromValue(double v) const override
		{
			QLocale loc = locale();
			loc.setNumberOptions(QLocale::OmitGroupSeparator);
			return loc.toString(v, 'g', 7);
		}
	};

	// Contour band counts offered next to "Smooth".
	const int kBandChoices[] = { 4, 6, 8, 10, 12, 16, 20, 24, 32, 64 };

	// Decimals that give the range spin boxes about four significant digits of a range spanning `span`.
	int decimalsForSpan(double span)
	{
		if (!(span > 0.0) || !std::isfinite(span))
			return 3;
		return std::clamp(4 - static_cast<int>(std::floor(std::log10(span))), 2, 12);
	}

	// Rounded outward so a custom range prefilled from the data range never clips the data.
	double roundDown(double v, int decimals)
	{
		const double p = std::pow(10.0, decimals);
		return std::floor(v * p) / p;
	}
	double roundUp(double v, int decimals)
	{
		const double p = std::pow(10.0, decimals);
		return std::ceil(v * p) / p;
	}
}

SimulationPanel::SimulationPanel(QWidget* parent)
	: QWidget(parent)
{
	buildUi();
	setSession(nullptr);
}

void SimulationPanel::fitControlHeights()
{
	// The floor is recomputed from scratch each time: a stale floor from the font before the theme was applied would be too low, one from
	// a larger font too high.
	auto preserveControlHeight = [](QWidget* control) {
		control->setMinimumHeight(0);
		control->ensurePolished();
		control->setMinimumHeight(control->sizeHint().height());
		QSizePolicy policy = control->sizePolicy();
		policy.setVerticalPolicy(QSizePolicy::Fixed);
		control->setSizePolicy(policy);
		control->updateGeometry();
	};
	for (QAbstractButton* button : findChildren<QAbstractButton*>())
		preserveControlHeight(button);
	for (QComboBox* combo : findChildren<QComboBox*>())
		preserveControlHeight(combo);
	for (QAbstractSpinBox* spin : findChildren<QAbstractSpinBox*>())
		preserveControlHeight(spin);
}

void SimulationPanel::changeEvent(QEvent* event)
{
	QWidget::changeEvent(event);
	if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange || event->type() == QEvent::ScreenChangeInternal)
	{
		fitControlHeights();
		if (layout())
			layout()->invalidate();
	}
}

void SimulationPanel::retranslate()
{
	// Every control is a child of this panel (or of its layout): drop them, build them again with the new strings, and show them (children added to a visible
	// parent are not shown by themselves).
	const QList<QWidget*> children = findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly);
	qDeleteAll(children);
	delete layout();
	_dataset.reset();
	buildUi();
	setSession(nullptr);
	for (QWidget* child : findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly))
		child->show();
}

void SimulationPanel::buildUi()
{
	auto* root = new QVBoxLayout(this);
	root->setContentsMargins(6, 6, 6, 6);

	auto* openButton = new QPushButton(tr("Add Result..."), this);
	openButton->setToolTip(tr("Add a simulation result (.vtu, .vtk, .frd, .foam) to this\n"
	                          "document, shown as its outer surface coloured by a result\n"
	                          "field.\n"
	                          "To open a result in its own document, use File > Open."));
	connect(openButton, &QPushButton::clicked, this, &SimulationPanel::openRequested);
	root->addWidget(openButton);

	_stack = new QStackedWidget(this);
	root->addWidget(_stack, 1);

	// ---- Page 0: empty state ---------------------------------------------------------------------------------
	auto* emptyPage = new QWidget(_stack);
	auto* emptyLayout = new QVBoxLayout(emptyPage);
	auto* hint = new QLabel(
		tr("No simulation result in this document.\n\nUse File > Open to open a .vtu, .vtk, .frd or OpenFOAM .foam result in its own "
		   "document, or \"Add Result...\" to add one to this document. A result is shown as its outer surface, "
		   "coloured by a result field; the controls for the field, range, colormap and contours appear here."),
		emptyPage);
	hint->setWordWrap(true);
	hint->setAlignment(Qt::AlignTop | Qt::AlignLeft);
	emptyLayout->addWidget(hint);
	emptyLayout->addStretch(1);
	_stack->addWidget(emptyPage);

	// ---- Page 1: controls ------------------------------------------------------------------------------------
	auto* scroll = new QScrollArea(_stack);
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	auto* content = new QWidget(scroll);
	// The controls are grouped into sections (collapsible in the Workbench layout, see InspectorDensity); each section
	// is its own form and `form` always points at the current one, so the rows below are added unchanged.
	auto* sections = new QVBoxLayout(content);
	sections->setContentsMargins(0, 0, 0, 0);
	sections->setSizeConstraint(QLayout::SetMinimumSize);
	QFormLayout* form = nullptr;
	const auto beginSection = [&](const QString& id, const QString& title, bool open) {
		auto* box = new QGroupBox(title, content);
		box->setObjectName(QStringLiteral("simulationSection_") + id);
		box->setFlat(true);
		sections->addWidget(box);
		form = new QFormLayout(box);
		form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
		// This panel can be docked very narrowly and is also used with themes/translations whose controls have larger
		// size hints. Never let the scroll area's resizable widget squeeze the form below its real minimum: once the
		// minimum is reached, scrolling is preferable to controls sharing or painting over the same space.
		form->setRowWrapPolicy(QFormLayout::WrapLongRows);
		form->setSizeConstraint(QLayout::SetMinimumSize);
		form->setHorizontalSpacing(std::max(8, form->horizontalSpacing()));
		form->setVerticalSpacing(std::max(6, form->verticalSpacing()));
		InspectorDensity::makeCollapsible(box, open);
	};
	content->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Minimum);

	beginSection(QStringLiteral("result"), tr("Result"), true);
	// ---- Which result: a document can hold several. Picking one selects its mesh; it can be hidden or closed.
	_resultCombo = new QComboBox(content);
	_resultCombo->setToolTip(tr("The simulation results in this document. Selecting one\n"
	                            "here selects its mesh; selecting a result mesh in the\n"
	                            "scene tree switches this panel to it."));
	_resultVisibleCheck = new QCheckBox(tr("Visible"), content);
	_resultCloseButton = new QToolButton(content);
	_resultCloseButton->setText(tr("Close"));
	_resultCloseButton->setToolTip(tr("Remove this result from the document (can be undone)"));
	auto* resultRow = new QHBoxLayout();
	resultRow->addWidget(_resultCombo, 1);
	resultRow->addWidget(_resultVisibleCheck);
	resultRow->addWidget(_resultCloseButton);
	form->addRow(tr("Result:"), resultRow);

	// ---- Compare: the active result next to another one, two panes with one camera.
	_compareCombo = new QComboBox(content);
	_compareCombo->setToolTip(tr("Show the selected result next to this one, in two panes\n"
	                             "that share one camera."));
	_compareButton = new QPushButton(tr("Compare"), content);
	auto* compareRow = new QHBoxLayout();
	compareRow->addWidget(_compareCombo, 1);
	compareRow->addWidget(_compareButton);
	form->addRow(tr("Compare with:"), compareRow);
	_compareStackedCheck = new QCheckBox(tr("Stacked (top / bottom)"), content);
	_compareSharedCheck = new QCheckBox(tr("Same colour range for both"), content);
	_compareSharedCheck->setToolTip(tr("Use one colour range covering both results, so equal\n"
	                                   "colours mean equal values (only while both show the same\n"
	                                   "unit)."));
	form->addRow(_compareStackedCheck);
	form->addRow(_compareSharedCheck);
	_compareLinkCheck = new QCheckBox(tr("Link the cameras"), content);
	_compareLinkCheck->setToolTip(tr("Off: every pane has its own camera - orbit (middle\n"
	                                 "button), pan (right button) and zoom (wheel) act on the\n"
	                                 "pane under the cursor. On: they move all panes together.\n"
	                                 "Fit restores each result to its own pane."));
	_compareLinkCheck->setChecked(QSettings().value(QStringLiteral("Simulation/compareLinkCameras"), false).toBool());
	form->addRow(_compareLinkCheck);

	beginSection(QStringLiteral("source"), tr("Source and field"), true);
	_fileLabel = new QLabel(content);
	_fileLabel->setWordWrap(true);
	_fileLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
	form->addRow(tr("File:"), _fileLabel);

	_infoLabel = new QLabel(content);
	_infoLabel->setWordWrap(true);
	form->addRow(tr("Mesh:"), _infoLabel);

	// The unit the model's coordinates are written in. Result files often do not say (VTK, CalculiX, Exodus), and Mass
	// Properties / Surface Analysis need it to report real volumes and areas.
	_lengthUnitCombo = new QComboBox(content);
	_lengthUnitCombo->addItem(tr("Not specified (assumed mm)"), QString());
	_lengthUnitCombo->addItem(tr("Millimetres (mm)"), QStringLiteral("mm"));
	_lengthUnitCombo->addItem(tr("Centimetres (cm)"), QStringLiteral("cm"));
	_lengthUnitCombo->addItem(tr("Metres (m)"), QStringLiteral("m"));
	_lengthUnitCombo->addItem(tr("Inches (in)"), QStringLiteral("in"));
	_lengthUnitCombo->addItem(tr("Feet (ft)"), QStringLiteral("ft"));
	_lengthUnitCombo->setToolTip(tr("The length unit of the model's coordinates. Mass\n"
	                                "Properties and Surface Analysis use it to convert to\n"
	                                "millimetres. Set from the file when it states one."));
	form->addRow(tr("Model unit:"), _lengthUnitCombo);
	_sizeLabel = new QLabel(content);
	_sizeLabel->setWordWrap(true);
	form->addRow(tr("Model size:"), _sizeLabel);

	_fieldCombo = new QComboBox(content);
	form->addRow(tr("Field:"), _fieldCombo);

	_componentLabel = new QLabel(tr("Component:"), content);
	_componentCombo = new QComboBox(content);
	form->addRow(_componentLabel, _componentCombo);

	// ---- Units of the current field. Result files carry no units, so the file unit starts as a labelled guess;
	// "Show in" converts. See ResultUnits.h.
	_kindCombo = new QComboBox(content);
	form->addRow(tr("Quantity:"), _kindCombo);
	_fileUnitCombo = new QComboBox(content);
	form->addRow(tr("Values are in:"), _fileUnitCombo);
	_displayUnitCombo = new QComboBox(content);
	form->addRow(tr("Show in:"), _displayUnitCombo);
	_unitStatusLabel = new QLabel(content);
	_unitStatusLabel->setWordWrap(true);
	form->addRow(_unitStatusLabel);

	beginSection(QStringLiteral("range"), tr("Colour range"), true);
	_rangeModeCombo = new QComboBox(content);
	_rangeModeCombo->addItem(tr("Automatic (data range)"), 1);
	_rangeModeCombo->addItem(tr("Custom"), 2);
	form->addRow(tr("Range:"), _rangeModeCombo);

	// Adaptive stepping makes the arrows and the wheel step relative to the current value, which suits ranges from
	// 1e-6 to 1e9; keyboard tracking off so a value is applied on Enter/focus-out, not on every typed digit.
	auto makeRangeSpin = [content]() {
		auto* spin = new ScientificSpinBox(content);
		spin->setRange(-1.0e30, 1.0e30);
		spin->setDecimals(3);
		spin->setKeyboardTracking(false);
		spin->setStepType(QAbstractSpinBox::AdaptiveDecimalStepType);
		spin->setAccelerated(true);
		return spin;
	};
	_minSpin = makeRangeSpin();
	_minLabel = new QLabel(tr("Minimum:"), content);
	form->addRow(_minLabel, _minSpin);
	_maxSpin = makeRangeSpin();
	_maxLabel = new QLabel(tr("Maximum:"), content);
	form->addRow(_maxLabel, _maxSpin);

	_colormapCombo = new QComboBox(content);
	_colormapCombo->addItem(tr("Rainbow (sequential)"), 0);
	_colormapCombo->addItem(tr("Blue - white - red (diverging)"), 1);
	form->addRow(tr("Colormap:"), _colormapCombo);

	_bandsCombo = new QComboBox(content);
	_bandsCombo->addItem(tr("Smooth"), 0);
	for (int bands : kBandChoices)
		_bandsCombo->addItem(tr("%1 bands").arg(bands), bands);
	form->addRow(tr("Contours:"), _bandsCombo);

	_markersCheck = new QCheckBox(tr("Mark minimum and maximum"), content);
	_markersCheck->setToolTip(tr("Label the smallest and largest value on the visible\n"
	                             "surface. The true extreme can lie inside the volume, where\n"
	                             "it cannot be shown."));
	form->addRow(_markersCheck);

	_averageCellsCheck = new QCheckBox(tr("Average cell data to nodes"), content);
	_averageCellsCheck->setToolTip(tr("A cell (element) field has one value per cell and is drawn flat.\n"
	                                  "Averaging it onto the nodes (weighted by cell size) draws it smooth.\n"
	                                  "Charts, volume rendering and iso-surfaces always use the averaged\n"
	                                  "values. Only applies to a cell field."));
	form->addRow(_averageCellsCheck);

	beginSection(QStringLiteral("deform"), tr("Deformed shape"), false);
	// ---- Deformed shape: the displacement field times a scale factor added to the geometry.
	_deformCheck = new QCheckBox(tr("Show deformed shape"), content);
	form->addRow(_deformCheck);
	_deformScaleSpin = new ScientificSpinBox(content);
	_deformScaleSpin->setRange(1.0e-9, 1.0e12);
	_deformScaleSpin->setDecimals(6);
	_deformScaleSpin->setKeyboardTracking(false);
	_deformScaleSpin->setStepType(QAbstractSpinBox::AdaptiveDecimalStepType);
	_deformScaleSpin->setAccelerated(true);
	_deformScaleSpin->setToolTip(tr("Factor applied to the displacements. 1 is the true\n"
	                                "deformation; results are usually exaggerated so that it is\n"
	                                "visible."));
	_deformAutoButton = new QPushButton(tr("Auto"), content);
	_deformAutoButton->setToolTip(tr("Choose a factor that makes the largest displacement about\n"
	                                 "a tenth of the model size"));
	auto* scaleRow = new QHBoxLayout();
	scaleRow->addWidget(_deformScaleSpin, 1);
	scaleRow->addWidget(_deformAutoButton);
	form->addRow(tr("Scale factor:"), scaleRow);
	_deformInfoLabel = new QLabel(content);
	_deformInfoLabel->setWordWrap(true);
	form->addRow(_deformInfoLabel);

	beginSection(QStringLiteral("arrows"), tr("Vector arrows"), false);
	// ---- Vector arrows: one arrow per sampled point of the surface along a 3-component field, coloured by magnitude.
	_glyphCheck = new QCheckBox(tr("Show vector arrows"), content);
	_glyphCheck->setToolTip(tr("Draw an arrow along a vector field (velocity, displacement\n"
	                           "...) at sampled points of the surface, coloured by the\n"
	                           "vector's magnitude."));
	form->addRow(_glyphCheck);
	_glyphFieldCombo = new QComboBox(content);
	form->addRow(tr("Arrow field:"), _glyphFieldCombo);
	_glyphScaleSpin = new QDoubleSpinBox(content);
	_glyphScaleSpin->setRange(0.1, 20.0);
	_glyphScaleSpin->setDecimals(2);
	_glyphScaleSpin->setSingleStep(0.1);
	_glyphScaleSpin->setKeyboardTracking(false);
	_glyphScaleSpin->setToolTip(tr("Relative arrow size on screen. Arrows remain stable while zooming."));
	form->addRow(tr("Arrow size:"), _glyphScaleSpin);
	_glyphCountSpin = new QSpinBox(content);
	_glyphCountSpin->setRange(20, 50000);
	_glyphCountSpin->setSingleStep(100);
	_glyphCountSpin->setKeyboardTracking(false);
	_glyphCountSpin->setToolTip(tr("About this many arrows, spread evenly over the surface."));
	form->addRow(tr("Arrow count:"), _glyphCountSpin);
	// ---- Line cells (beams, pipes) are drawn as tubes: their thickness.
	_lineRadiusLabel = new QLabel(tr("Line thickness:"), content);
	_lineRadiusSpin = new QDoubleSpinBox(content);
	_lineRadiusSpin->setRange(0.1, 10.0);
	_lineRadiusSpin->setDecimals(1);
	_lineRadiusSpin->setSingleStep(0.1);
	_lineRadiusSpin->setSuffix(QStringLiteral(" %"));
	_lineRadiusSpin->setKeyboardTracking(false);
	_lineRadiusSpin->setToolTip(tr("The radius of the tubes drawn around the lines (beams, pipes)\n"
	                               "of this result, in percent of the model size."));
	form->addRow(_lineRadiusLabel, _lineRadiusSpin);
	_lineRadiusLabel->hide();
	_lineRadiusSpin->hide();
	_glyphMagnitudeCheck = new QCheckBox(tr("Scale arrows by magnitude"), content);
	_glyphMagnitudeCheck->setToolTip(tr("Off: every arrow has the same length and only the colour\n"
	                                    "shows the magnitude."));
	form->addRow(_glyphMagnitudeCheck);
	_glyphInfoLabel = new QLabel(content);
	_glyphInfoLabel->setWordWrap(true);
	form->addRow(_glyphInfoLabel);

	beginSection(QStringLiteral("tensor"), tr("Tensor glyphs"), false);
	// ---- Tensor glyphs: one ellipsoid per sampled point along a 6-component symmetric tensor field (stress),
	// coloured by its von Mises equivalent. Field, size and count are chosen here like the vector arrows' (the field
	// defaults to chooseDefaultTensorField).
	_tensorGlyphCheck = new QCheckBox(tr("Show stress ellipsoids"), content);
	_tensorGlyphCheck->setToolTip(tr("Draw an ellipsoid at sampled points of the surface, oriented\n"
	                                 "and shaped by the principal directions and magnitudes of a\n"
	                                 "symmetric tensor field (stress), coloured by von Mises."));
	form->addRow(_tensorGlyphCheck);
	_tensorGlyphFieldCombo = new QComboBox(content);
	_tensorGlyphFieldCombo->setToolTip(tr("The symmetric tensor field (stress) the ellipsoids show."));
	form->addRow(tr("Tensor field:"), _tensorGlyphFieldCombo);
	_tensorGlyphScaleSpin = new QDoubleSpinBox(content);
	_tensorGlyphScaleSpin->setRange(0.1, 20.0);
	_tensorGlyphScaleSpin->setDecimals(2);
	_tensorGlyphScaleSpin->setSingleStep(0.1);
	_tensorGlyphScaleSpin->setKeyboardTracking(false);
	_tensorGlyphScaleSpin->setToolTip(tr("Relative ellipsoid size on screen. Ellipsoids remain stable while zooming."));
	form->addRow(tr("Ellipsoid size:"), _tensorGlyphScaleSpin);
	_tensorGlyphCountSpin = new QSpinBox(content);
	_tensorGlyphCountSpin->setRange(20, 5000);
	_tensorGlyphCountSpin->setSingleStep(50);
	_tensorGlyphCountSpin->setKeyboardTracking(false);
	_tensorGlyphCountSpin->setToolTip(tr("About this many ellipsoids, spread evenly over the surface.\n"
	                                     "An ellipsoid is heavier to draw than an arrow, so the most is 5000."));
	form->addRow(tr("Ellipsoid count:"), _tensorGlyphCountSpin);
	_tensorGlyphInfoLabel = new QLabel(content);
	_tensorGlyphInfoLabel->setWordWrap(true);
	form->addRow(_tensorGlyphInfoLabel);
	connect(_tensorGlyphCheck, &QCheckBox::toggled, this, [this](bool) {
		updateTensorGlyphEnabled();
		if (!_updating)
			emitState();
	});
	connect(_tensorGlyphFieldCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { if (!_updating) emitState(); });
	connect(_tensorGlyphCountSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) { if (!_updating) emitState(); });
	connect(_tensorGlyphScaleSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { if (!_updating) emitState(); });

	beginSection(QStringLiteral("volume"), tr("Volume rendering"), false);
	// ---- Direct volume rendering: regular-grid resampling of a node scalar followed by GPU ray marching.
	_volumeCheck = new QCheckBox(tr("Show as volume"), content);
	_volumeCheck->setToolTip(tr("Show the field throughout the model as a translucent cloud.\n"
	                            "The visible surface is replaced while this is enabled."));
	form->addRow(_volumeCheck);
	_volumeFieldCombo = new QComboBox(content);
	form->addRow(tr("Volume field:"), _volumeFieldCombo);
	_volumeResolutionCombo = new QComboBox(content);
	_volumeResolutionCombo->addItem(tr("Low (32)"), 32);
	_volumeResolutionCombo->addItem(tr("Medium (64)"), 64);
	_volumeResolutionCombo->addItem(tr("High (96)"), 96);
	_volumeResolutionCombo->addItem(tr("Very high (128)"), 128);
	_volumeResolutionCombo->setToolTip(tr("Voxels along the longest model axis. Higher values show finer detail\n"
	                                      "but take longer to rebuild when the field, step or shape changes."));
	form->addRow(tr("Volume quality:"), _volumeResolutionCombo);
	_volumeTransferWidget = new SimulationTransferFunctionWidget(content);
	form->addRow(tr("Opacity:"), _volumeTransferWidget);
	_volumeInfoLabel = new QLabel(content);
	_volumeInfoLabel->setWordWrap(true);
	form->addRow(_volumeInfoLabel);

	beginSection(QStringLiteral("cuts"), tr("Cuts and iso-surfaces"), false);
	// ---- Cutting the volume: the field on the cut of the Clipping Planes, and iso-surfaces of a node field.
	_sectionCheck = new QCheckBox(tr("Colour the Clipping Plane cut with the field"), content);
	_sectionCheck->setToolTip(tr("Switch on a Clipping Plane (the Clipping Planes editor);\n"
	                             "the model is cut open there and the cut through the volume\n"
	                             "is drawn coloured with the shown field. It follows the\n"
	                             "plane as you move it. It is opaque, so switch it off to\n"
	                             "see iso-surfaces behind it."));
	form->addRow(_sectionCheck);
	_isoCheck = new QCheckBox(tr("Show iso-surfaces"), content);
	_isoCheck->setToolTip(tr("Surfaces inside the volume where a node field has a given\n"
	                         "value, evenly spaced between its smallest and largest\n"
	                         "value at the shown step. They lie inside the model: cut it\n"
	                         "with a Clipping Plane to see them."));
	form->addRow(_isoCheck);
	_isoFieldCombo = new QComboBox(content);
	form->addRow(tr("Iso-surface field:"), _isoFieldCombo);
	_isoLevelsSpin = new QSpinBox(content);
	_isoLevelsSpin->setRange(1, 20);
	_isoLevelsSpin->setKeyboardTracking(false);
	form->addRow(tr("Iso-surface levels:"), _isoLevelsSpin);
	_sliceInfoLabel = new QLabel(content);
	_sliceInfoLabel->setWordWrap(true);
	form->addRow(_sliceInfoLabel);

	beginSection(QStringLiteral("streams"), tr("Streamlines"), false);
	// ---- Streamlines: curves along a node vector field through the volume.
	_streamCheck = new QCheckBox(tr("Show streamlines"), content);
	_streamCheck->setToolTip(tr("Curves that follow a vector field (velocity ...) through the\n"
	                            "volume, in both directions from each seed point, coloured by\n"
	                            "the field's magnitude. They lie inside the model: cut it with\n"
	                            "a Clipping Plane to see them. Only node fields are traced."));
	form->addRow(_streamCheck);
	_streamFieldCombo = new QComboBox(content);
	form->addRow(tr("Streamline field:"), _streamFieldCombo);
	_streamSeedsSpin = new QSpinBox(content);
	_streamSeedsSpin->setRange(1, 500);
	_streamSeedsSpin->setKeyboardTracking(false);
	_streamSeedsSpin->setToolTip(tr("How many seed points. A seed outside the mesh, or where\n"
	                                "the field is zero, gives no line."));
	form->addRow(tr("Streamline seeds:"), _streamSeedsSpin);
	_streamPlaneCheck = new QCheckBox(tr("Seed on the Clipping Plane"), content);
	_streamPlaneCheck->setToolTip(tr("Start the lines on the cut of the Clipping Planes instead\n"
	                                 "of at random points through the whole volume."));
	form->addRow(_streamPlaneCheck);
	_streamArrowsCheck = new QCheckBox(tr("Arrowheads"), content);
	_streamArrowsCheck->setToolTip(tr("Small cones along the lines that show the direction of the flow."));
	form->addRow(_streamArrowsCheck);
	_streamInfoLabel = new QLabel(content);
	_streamInfoLabel->setWordWrap(true);
	form->addRow(_streamInfoLabel);

	beginSection(QStringLiteral("charts"), tr("Notes and charts"), true);
	_noteLabel = new QLabel(content);
	_noteLabel->setWordWrap(true);
	form->addRow(_noteLabel);

	// Charts: plot over time (a point's history across every step), plot over line (a spatial profile through the
	// volume at the current step), and a field distribution histogram - see SimulationCharts.h/SimulationChartWidget.
	auto* chartsRow = new QWidget(content);
	// The dock can be narrow. A horizontal row allowed QPushButton below its useful text width, clipping all three
	// captions. Stack them so each receives the full form-field width and remains readable at the minimum dock size.
	auto* chartsLayout = new QVBoxLayout(chartsRow);
	chartsLayout->setContentsMargins(0, 0, 0, 0);
	_plotOverTimeButton = new QPushButton(tr("Plot Over Time..."), chartsRow);
	_plotOverTimeButton->setToolTip(tr("Click a point on the model, then plot the current field's\n"
	                                   "value at that point across every step."));
	_plotOverLineButton = new QPushButton(tr("Plot Over Line..."), chartsRow);
	_plotOverLineButton->setToolTip(tr("Click two points on the model, then plot the current field's\n"
	                                   "value along the straight line between them, at the step shown."));
	_histogramButton = new QPushButton(tr("Distribution..."), chartsRow);
	_histogramButton->setToolTip(tr("A histogram of the current field's values at the step shown:\n"
	                                "how many nodes/cells fall in each range of values."));
	for (QPushButton* button : { _plotOverTimeButton, _plotOverLineButton, _histogramButton })
	{
		button->ensurePolished();
		button->setMinimumHeight(button->sizeHint().height());
		button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	}
	chartsLayout->addWidget(_plotOverTimeButton);
	chartsLayout->addWidget(_plotOverLineButton);
	chartsLayout->addWidget(_histogramButton);
	form->addRow(tr("Charts:"), chartsRow);
	connect(_plotOverTimeButton, &QPushButton::clicked, this, [this]() { emit plotOverTimeRequested(); });
	connect(_plotOverLineButton, &QPushButton::clicked, this, [this]() { emit plotOverLineRequested(); });
	connect(_histogramButton, &QPushButton::clicked, this, [this]() { emit histogramRequested(); });

	auto* units = new QLabel(
		tr("Result files do not store units. The unit above is a guess from the field name and the file type until "
		   "you confirm it; choosing a different \"Show in\" unit converts the values and the legend."), content);
	units->setWordWrap(true);
	form->addRow(units);

	// A layout may legally shrink controls below sizeHint() unless their minimum says otherwise. That can clip or
	// overlap text after a theme/font/DPI change, particularly in compound form rows. Polish first so stylesheet
	// metrics are included, then make the resulting height a hard floor. Width remains flexible and is handled by
	// the form's wrapping plus the scroll area's horizontal scrollbar.
	sections->addStretch(1);
	fitControlHeights();

	scroll->setWidget(content);
	_stack->addWidget(scroll);

	// ---- Signals ----------------------------------------------------------------------------------------------
	connect(_fieldCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onFieldChanged(); });
	connect(_componentCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
		if (_updating)
			return;
		refreshRangeEdits();
		emitState();
	});
	connect(_rangeModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onRangeModeChanged(); });
	connect(_kindCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onKindEdited(); });
	connect(_fileUnitCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onUnitEdited(); });
	connect(_displayUnitCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onUnitEdited(); });
	connect(_minSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { if (!_updating) emitState(); });
	connect(_maxSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { if (!_updating) emitState(); });
	connect(_colormapCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
		_volumeTransferWidget->setColormap(_colormapCombo->currentData().toInt());
		if (!_updating) emitState();
	});
	connect(_bandsCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { if (!_updating) emitState(); });
	connect(_resultCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
		if (!_updating && _resultCombo->currentData().isValid())
			emit resultActivated(_resultCombo->currentData().toUuid());
	});
	connect(_resultVisibleCheck, &QCheckBox::toggled, this, [this](bool on) {
		if (!_updating && _resultCombo->currentData().isValid())
			emit resultVisibilityChanged(_resultCombo->currentData().toUuid(), on);
	});
	connect(_compareButton, &QPushButton::clicked, this, [this]() {
		if (_compareActive)
			emit compareStopRequested();
		else if (_compareCombo->currentData().isValid())
			emit compareStartRequested(_compareCombo->currentData().toUuid(), _compareStackedCheck->isChecked(), _compareSharedCheck->isChecked());
	});
	connect(_compareStackedCheck, &QCheckBox::toggled, this, [this](bool) {
		if (!_updating && _compareActive)
			emit compareOptionsChanged(_compareStackedCheck->isChecked(), _compareSharedCheck->isChecked());
	});
	connect(_compareLinkCheck, &QCheckBox::toggled, this, [this](bool linked) {
		QSettings().setValue(QStringLiteral("Simulation/compareLinkCameras"), linked);
		if (!_updating && _compareActive)
			emit compareOptionsChanged(_compareStackedCheck->isChecked(), _compareSharedCheck->isChecked());
	});
	connect(_compareSharedCheck, &QCheckBox::toggled, this, [this](bool) {
		if (!_updating && _compareActive)
			emit compareOptionsChanged(_compareStackedCheck->isChecked(), _compareSharedCheck->isChecked());
	});
	connect(_resultCloseButton, &QToolButton::clicked, this, [this]() {
		if (_resultCombo->currentData().isValid())
			emit resultCloseRequested(_resultCombo->currentData().toUuid());
	});
	connect(_markersCheck, &QCheckBox::toggled, this, [this](bool) { if (!_updating) emitState(); });
	connect(_averageCellsCheck, &QCheckBox::toggled, this, [this](bool) { if (!_updating) emitState(); });
	connect(_deformCheck, &QCheckBox::toggled, this, [this](bool on) {
		_deformScaleSpin->setEnabled(on && _deformCheck->isEnabled());
		_deformAutoButton->setEnabled(on && _deformCheck->isEnabled());
		if (!_updating)
			emitState();
	});
	connect(_deformScaleSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { if (!_updating) emitState(); });
	connect(_lengthUnitCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
		if (!_updating)
			emit lengthUnitChanged(_lengthUnitCombo->currentData().toString());
	});
	connect(_sectionCheck, &QCheckBox::toggled, this, [this](bool) { if (!_updating) emitState(); });
	connect(_isoCheck, &QCheckBox::toggled, this, [this](bool) {
		updateSliceEnabled();
		if (!_updating)
			emitState();
	});
	connect(_isoFieldCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { if (!_updating) emitState(); });
	connect(_isoLevelsSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) { if (!_updating) emitState(); });
	connect(_streamCheck, &QCheckBox::toggled, this, [this](bool) {
		updateStreamEnabled();
		if (!_updating)
			emitState();
	});
	connect(_streamFieldCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { if (!_updating) emitState(); });
	connect(_streamSeedsSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) { if (!_updating) emitState(); });
	connect(_streamPlaneCheck, &QCheckBox::toggled, this, [this](bool) { if (!_updating) emitState(); });
	connect(_streamArrowsCheck, &QCheckBox::toggled, this, [this](bool) { if (!_updating) emitState(); });
	connect(_glyphCheck, &QCheckBox::toggled, this, [this](bool) {
		updateGlyphEnabled();
		if (!_updating)
			emitState();
	});
	connect(_glyphFieldCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { if (!_updating) emitState(); });
	connect(_glyphScaleSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { if (!_updating) emitState(); });
	connect(_glyphCountSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) { if (!_updating) emitState(); });
	connect(_glyphMagnitudeCheck, &QCheckBox::toggled, this, [this](bool) { if (!_updating) emitState(); });
	connect(_lineRadiusSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) { if (!_updating) emitState(); });
	connect(_volumeCheck, &QCheckBox::toggled, this, [this](bool on) {
		_volumeFieldCombo->setEnabled(_volumeCheck->isEnabled() && on);
		_volumeResolutionCombo->setEnabled(_volumeCheck->isEnabled() && on);
		_volumeTransferWidget->setEnabled(_volumeCheck->isEnabled() && on);
		if (!_updating) emitState();
	});
	connect(_volumeFieldCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { if (!_updating) emitState(); });
	connect(_volumeResolutionCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { if (!_updating) emitState(); });
	connect(_volumeTransferWidget, &SimulationTransferFunctionWidget::pointsChanged, this, [this]() { if (!_updating) emitState(); });
	connect(_deformAutoButton, &QPushButton::clicked, this, [this]() {
		_deformScaleSpin->setValue(_autoDeformScale); // emits through valueChanged (unless it already is that value)
	});
}

void SimulationPanel::setResults(const QVector<SimulationResultItem>& items, const QUuid& activeMeshUuid)
{
	const bool wasUpdating = _updating;
	_updating = true;
	{
		const QSignalBlocker block(_resultCombo);
		_resultCombo->clear();
		int activeIndex = 0;
		for (int i = 0; i < items.size(); ++i)
		{
			_resultCombo->addItem(items[i].visible ? items[i].name : tr("%1 (hidden)").arg(items[i].name), items[i].meshUuid);
			if (items[i].meshUuid == activeMeshUuid)
				activeIndex = i;
		}
		_resultCombo->setCurrentIndex(items.isEmpty() ? -1 : activeIndex);
		const QSignalBlocker blockVisible(_resultVisibleCheck);
		_resultVisibleCheck->setChecked(items.isEmpty() || items[activeIndex].visible);
	}
	_resultVisibleCheck->setEnabled(!items.isEmpty());
	_resultCloseButton->setEnabled(!items.isEmpty());

	// The Compare choices: every other result of the document.
	{
		const QSignalBlocker block(_compareCombo);
		_compareCombo->clear();
		for (const SimulationResultItem& item : items)
			if (item.meshUuid != activeMeshUuid)
				_compareCombo->addItem(item.name, item.meshUuid);
	}
	_updating = wasUpdating;
}

void SimulationPanel::setCompareState(bool active, bool stacked, bool sharedRange)
{
	const bool wasUpdating = _updating;
	_updating = true;
	_compareActive = active;
	_compareStackedCheck->setChecked(stacked);
	_compareSharedCheck->setChecked(sharedRange);
	_compareButton->setText(active ? tr("Exit Compare") : tr("Compare"));
	// Starting needs a second result; while comparing the partner is fixed (exit first to choose another).
	_compareCombo->setEnabled(!active && _compareCombo->count() > 0);
	_compareButton->setEnabled(active || _compareCombo->count() > 0);
	_compareStackedCheck->setEnabled(true);
	_compareSharedCheck->setEnabled(true);
	_updating = wasUpdating;
}

void SimulationPanel::setSession(const SimulationSession* session)
{
	_updating = true;
	if (!session || !session->dataset)
	{
		_dataset.reset();
		_stack->setCurrentIndex(0);
		_updating = false;
		return;
	}

	_dataset = session->dataset;
	const SimulationViewState& state = session->state;
	_fileLabel->setText(QFileInfo(session->filePath).fileName());
	_fileLabel->setToolTip(session->filePath);
	_infoLabel->setText(tr("%1 nodes, %2 cells, %3 surface triangles")
		.arg(_dataset->nodeCount()).arg(_dataset->cellCount()).arg(session->surface ? session->surface->triangleCount() : 0));

	{
		const LengthUnit unit = lengthUnitFromString(_dataset->lengthUnit, LengthUnit::Unknown);
		_lengthUnitCombo->setCurrentIndex(std::max(0, _lengthUnitCombo->findData(unit == LengthUnit::Unknown ? QString() : lengthUnitToString(unit))));
		const QString unitText = unit == LengthUnit::Unknown ? tr("(unit not specified)") : lengthUnitToString(unit);
		if (session->extentsValid)
			_sizeLabel->setText(tr("%1 x %2 x %3 %4").arg(session->extents[0], 0, 'g', 5).arg(session->extents[1], 0, 'g', 5)
			                        .arg(session->extents[2], 0, 'g', 5).arg(unitText));
		else
			_sizeLabel->clear();
		_sizeLabel->setVisible(session->extentsValid);
	}
	populateFields(state.fieldIndex);
	populateComponents(_fieldCombo->currentData().toInt(), state.component);
	populateUnits(_fieldCombo->currentData().toInt());

	_step = state.step;
	populateRangeModes(_dataset->stepCount() > 1, state);
	_colormapCombo->setCurrentIndex(std::max(0, _colormapCombo->findData(state.colormap)));
	_bandsCombo->setCurrentIndex(std::max(0, _bandsCombo->findData(state.bands)));

	_markersCheck->setChecked(state.markExtrema);
	_averageCellsCheck->setChecked(state.averageCellData);

	const bool canDeform = session->displacementField >= 0;
	_autoDeformScale = session->autoDeformScale;
	_deformCheck->setEnabled(canDeform);
	_deformCheck->setChecked(canDeform && state.deform);
	_deformScaleSpin->setValue(std::max(1.0e-9, state.deformScale));
	_deformScaleSpin->setEnabled(canDeform && state.deform);
	_deformAutoButton->setEnabled(canDeform && state.deform);
	_deformInfoLabel->setText(canDeform
		? (session->modal
			? tr("Displacement field: %1. Mode shapes have no physical amplitude, so each mode is drawn with its largest "
			     "displacement at a tenth of the model size; the factor scales that (1 = a tenth).")
			: tr("Displacement field: %1 (applied in the file's own length unit)"))
			.arg(_dataset->fields[static_cast<std::size_t>(session->displacementField)].name)
		: tr("This result has no displacement field, so it cannot be shown deformed."));

	populateIsoFields(state.isoField >= 0 ? state.isoField : state.fieldIndex);
	_sectionCheck->setChecked(state.sectionFill);
	_isoCheck->setChecked(_isoFieldCombo->isEnabled() && state.iso);
	_isoLevelsSpin->setValue(state.isoLevels);
	_sliceInfoLabel->setText(session->sliceInfo);
	_sliceInfoLabel->setVisible(!session->sliceInfo.isEmpty());
	updateSliceEnabled();
	populateStreamFields(state.streamField >= 0 ? state.streamField : chooseDefaultStreamlineField(*_dataset));
	_streamCheck->setChecked(_streamFieldCombo->isEnabled() && state.streamlines);
	_streamSeedsSpin->setValue(state.streamSeeds);
	_streamPlaneCheck->setChecked(state.streamOnPlane);
	_streamArrowsCheck->setChecked(state.streamArrows);
	_streamInfoLabel->setText(session->streamInfo);
	_streamInfoLabel->setVisible(!session->streamInfo.isEmpty());
	updateStreamEnabled();
	populateGlyphFields(state.glyphField >= 0 ? state.glyphField : chooseDefaultGlyphField(*_dataset));
	_glyphCheck->setChecked(_glyphFieldCombo->isEnabled() && state.glyphs);
	_glyphScaleSpin->setValue(state.glyphScale);
	_glyphCountSpin->setValue(state.glyphCount);
	_glyphMagnitudeCheck->setChecked(state.glyphScaleByMagnitude);
	{
		const bool hasTubes = session->surface && !session->surface->tubeVertices.empty(); // line cells drawn as tubes: their thickness is adjustable
		_lineRadiusLabel->setVisible(hasTubes);
		_lineRadiusSpin->setVisible(hasTubes);
		_lineRadiusSpin->setValue(state.lineRadius * 100.0);
	}
	_glyphInfoLabel->setText(session->glyphInfo);
	_glyphInfoLabel->setVisible(!session->glyphInfo.isEmpty());
	updateGlyphEnabled();
	populateTensorGlyphFields(state.tensorGlyphField >= 0 ? state.tensorGlyphField : chooseDefaultTensorField(*_dataset));
	_tensorGlyphCheck->setChecked(_tensorGlyphCheck->isEnabled() && state.tensorGlyphs);
	_tensorGlyphScaleSpin->setValue(state.tensorGlyphScale);
	_tensorGlyphCountSpin->setValue(state.tensorGlyphCount);
	updateTensorGlyphEnabled();
	_tensorGlyphInfoLabel->setText(session->tensorGlyphInfo);
	_tensorGlyphInfoLabel->setVisible(!session->tensorGlyphInfo.isEmpty());
	populateVolumeFields(state.volumeField >= 0 ? state.volumeField : chooseDefaultVolumeField(*_dataset));
	_volumeCheck->setChecked(_volumeFieldCombo->isEnabled() && state.volume);
	_volumeFieldCombo->setEnabled(_volumeCheck->isEnabled() && state.volume);
	_volumeResolutionCombo->setCurrentIndex(std::max(0, _volumeResolutionCombo->findData(state.volumeResolution)));
	_volumeResolutionCombo->setEnabled(_volumeCheck->isEnabled() && state.volume);
	_volumeTransferWidget->setPoints(state.volumeOpacity);
	_volumeTransferWidget->setColormap(state.colormap);
	_volumeTransferWidget->setEnabled(_volumeCheck->isEnabled() && state.volume);
	_volumeInfoLabel->setText(session->volumeInfo);
	_volumeInfoLabel->setVisible(!session->volumeInfo.isEmpty());

	// Custom range: show the state's values; automatic: refreshRangeEdits() shows the data range.
	if (state.customRange)
		setRangeDisplay(state.rangeMin, state.rangeMax, true, false);
	else
		refreshRangeEdits();

	QStringList notes = session->warnings;
	if (_dataset->fields.empty())
		notes << tr("This result has no fields (no values to colour by): only its geometry is shown.");
	_noteLabel->setText(notes.join(QLatin1Char('\n')));
	_noteLabel->setVisible(!notes.isEmpty());

	// Word-wrapped labels change height with their text; the scroll area's content keeps the old height until told, and the labels then
	// overlap (each is drawn over the next one). Re-run the layout now and once the new sizes have settled.
	if (QWidget* content = _noteLabel->parentWidget())
	{
		for (QLabel* label : content->findChildren<QLabel*>())
			if (label->wordWrap())
				label->updateGeometry();
		if (content->layout())
			content->layout()->invalidate();
		QPointer<QWidget> guard(content);
		QTimer::singleShot(0, content, [guard]() {
			if (guard && guard->layout())
			{
				guard->layout()->invalidate();
				guard->layout()->activate();
			}
		});
	}

	_stack->setCurrentIndex(1);
	_updating = false;
}

void SimulationPanel::populateIsoFields(int selectedFieldIndex)
{
	_isoFieldCombo->clear();
	if (_dataset)
		for (std::size_t i = 0; i < _dataset->fields.size(); ++i)
		{
			const ResultField& f = _dataset->fields[i];
			// A field with one component or a vector (its magnitude): the value of an iso-surface must be a single number per node (a cell field is averaged onto the nodes).
			if ((f.components != 1 && f.components != 3) || !resultFieldHasData(f))
				continue;
			_isoFieldCombo->addItem(f.name + (f.components == 3 ? tr(" (magnitude)") : QString())
			                            + (f.association == ResultFieldAssociation::Cell ? tr(" [cells]") : QString()), static_cast<int>(i));
		}
	const bool any = _isoFieldCombo->count() > 0;
	if (!any)
		_isoFieldCombo->addItem(tr("(no node field)"), -1);
	_isoFieldCombo->setCurrentIndex(std::max(0, _isoFieldCombo->findData(selectedFieldIndex)));
	_isoCheck->setEnabled(any);
	_isoFieldCombo->setEnabled(any);
}

void SimulationPanel::populateStreamFields(int selectedFieldIndex)
{
	_streamFieldCombo->clear();
	if (_dataset)
		for (std::size_t i = 0; i < _dataset->fields.size(); ++i)
			if (isStreamlineField(_dataset->fields[i]))
				_streamFieldCombo->addItem(_dataset->fields[i].name, static_cast<int>(i));
	const bool any = _streamFieldCombo->count() > 0;
	if (!any)
		_streamFieldCombo->addItem(tr("(no node vector field)"), -1);
	_streamFieldCombo->setCurrentIndex(std::max(0, _streamFieldCombo->findData(selectedFieldIndex)));
	_streamCheck->setEnabled(any);
	_streamFieldCombo->setEnabled(any);
}

void SimulationPanel::populateVolumeFields(int selectedFieldIndex)
{
	_volumeFieldCombo->clear();
	bool hasVolumeCells = false;
	if (_dataset)
	{
		hasVolumeCells = std::any_of(_dataset->cellTypes.begin(), _dataset->cellTypes.end(), [](ResultCellType type) {
			return resultCellIsVolume(type) || type == ResultCellType::Polyhedron;
		});
		for (std::size_t i = 0; i < _dataset->fields.size(); ++i)
		{
			const ResultField& field = _dataset->fields[i];
			if (!isVolumeField(field))
				continue;
			_volumeFieldCombo->addItem(field.name + (field.components == 3 ? tr(" (magnitude)") : QString())
			                               + (field.association == ResultFieldAssociation::Cell ? tr(" [cells]") : QString()), static_cast<int>(i));
		}
	}
	const bool any = hasVolumeCells && _volumeFieldCombo->count() > 0;
	if (!any)
	{
		_volumeFieldCombo->clear();
		_volumeFieldCombo->addItem(hasVolumeCells ? tr("(no scalar node field)") : tr("(no volume cells)"), -1);
	}
	_volumeFieldCombo->setCurrentIndex(std::max(0, _volumeFieldCombo->findData(selectedFieldIndex)));
	_volumeCheck->setEnabled(any);
	_volumeFieldCombo->setEnabled(any && _volumeCheck->isChecked());
}

void SimulationPanel::updateStreamEnabled()
{
	const bool on = _streamCheck->isChecked() && _streamCheck->isEnabled();
	_streamFieldCombo->setEnabled(_streamCheck->isEnabled());
	_streamSeedsSpin->setEnabled(on);
	_streamPlaneCheck->setEnabled(on);
	_streamArrowsCheck->setEnabled(on);
}

void SimulationPanel::updateSliceEnabled()
{
	const bool on = _isoCheck->isChecked() && _isoCheck->isEnabled();
	_isoFieldCombo->setEnabled(_isoCheck->isEnabled());
	_isoLevelsSpin->setEnabled(on);
}

void SimulationPanel::populateGlyphFields(int selectedFieldIndex)
{
	_glyphFieldCombo->clear();
	if (_dataset)
		for (std::size_t i = 0; i < _dataset->fields.size(); ++i)
		{
			const ResultField& f = _dataset->fields[i];
			if (!isGlyphField(f) || f.derivedFromField >= 0)
				continue;
			_glyphFieldCombo->addItem(f.name + (f.association == ResultFieldAssociation::Cell ? tr(" [cells]") : QString()), static_cast<int>(i));
		}
	const bool any = _glyphFieldCombo->count() > 0;
	if (!any)
		_glyphFieldCombo->addItem(tr("(no vector fields)"), -1);
	_glyphFieldCombo->setCurrentIndex(std::max(0, _glyphFieldCombo->findData(selectedFieldIndex)));
	_glyphCheck->setEnabled(any);
	_glyphFieldCombo->setEnabled(any);
}

void SimulationPanel::populateTensorGlyphFields(int selectedFieldIndex)
{
	_tensorGlyphFieldCombo->clear();
	if (_dataset)
		for (std::size_t i = 0; i < _dataset->fields.size(); ++i)
		{
			const ResultField& f = _dataset->fields[i];
			if (!isTensorGlyphField(f) || f.derivedFromField >= 0)
				continue;
			_tensorGlyphFieldCombo->addItem(f.name + (f.association == ResultFieldAssociation::Cell ? tr(" [cells]") : QString()), static_cast<int>(i));
		}
	const bool any = _tensorGlyphFieldCombo->count() > 0;
	if (!any)
		_tensorGlyphFieldCombo->addItem(tr("(no tensor fields)"), -1);
	_tensorGlyphFieldCombo->setCurrentIndex(std::max(0, _tensorGlyphFieldCombo->findData(selectedFieldIndex)));
	_tensorGlyphCheck->setEnabled(any);
}

void SimulationPanel::updateTensorGlyphEnabled()
{
	const bool on = _tensorGlyphCheck->isChecked() && _tensorGlyphCheck->isEnabled();
	_tensorGlyphFieldCombo->setEnabled(_tensorGlyphCheck->isEnabled());
	_tensorGlyphScaleSpin->setEnabled(on);
	_tensorGlyphCountSpin->setEnabled(on);
}

void SimulationPanel::updateGlyphEnabled()
{
	const bool on = _glyphCheck->isChecked() && _glyphCheck->isEnabled();
	_glyphFieldCombo->setEnabled(_glyphCheck->isEnabled());
	_glyphScaleSpin->setEnabled(on);
	_glyphCountSpin->setEnabled(on);
	_glyphMagnitudeCheck->setEnabled(on);
}

void SimulationPanel::populateFields(int selectedFieldIndex)
{
	_fieldCombo->clear();
	if (!_dataset)
		return;
	for (std::size_t i = 0; i < _dataset->fields.size(); ++i)
	{
		const ResultField& f = _dataset->fields[i];
		if (!resultFieldHasData(f))
			continue; // nothing at any step (a field can start after step 0 and is still listed)
		const QString kind = f.components == 1 ? QString() : tr(" (%1 components)").arg(f.components);
		// A cell field is constant over each cell (element results), drawn flat rather than interpolated.
		const QString where = f.association == ResultFieldAssociation::Cell ? tr(" [cells]") : QString();
		_fieldCombo->addItem(f.name + kind + where, static_cast<int>(i));
	}
	if (_fieldCombo->count() == 0)
	{
		_fieldCombo->addItem(tr("(no fields)"), -1);
		_fieldCombo->setEnabled(false);
		return;
	}
	_fieldCombo->setEnabled(true);
	_fieldCombo->setCurrentIndex(std::max(0, _fieldCombo->findData(selectedFieldIndex)));
}

void SimulationPanel::populateComponents(int fieldIndex, int selectedComponent)
{
	_componentCombo->clear();
	int comps = 1;
	bool cellField = false;
	if (_dataset && fieldIndex >= 0 && static_cast<std::size_t>(fieldIndex) < _dataset->fields.size())
	{
		comps = _dataset->fields[static_cast<std::size_t>(fieldIndex)].components;
		cellField = _dataset->fields[static_cast<std::size_t>(fieldIndex)].association == ResultFieldAssociation::Cell;
	}
	_averageCellsCheck->setEnabled(cellField); // only a cell field has anything to average

	if (comps == 1)
	{
		_componentLabel->setVisible(false);
		_componentCombo->setVisible(false);
		return;
	}
	_componentLabel->setVisible(true);
	_componentCombo->setVisible(true);
	if (comps == 3)
	{
		_componentCombo->addItem(tr("Magnitude"), -1);
		_componentCombo->addItem(tr("X"), 0);
		_componentCombo->addItem(tr("Y"), 1);
		_componentCombo->addItem(tr("Z"), 2);
	}
	else // tensors and other multi-component fields: no meaningful magnitude, pick a component
	{
		const std::vector<QString>* names = nullptr;
		if (_dataset && fieldIndex >= 0 && static_cast<std::size_t>(fieldIndex) < _dataset->fields.size())
			names = &_dataset->fields[static_cast<std::size_t>(fieldIndex)].componentNames;
		for (int c = 0; c < comps; ++c)
			_componentCombo->addItem(names && names->size() == static_cast<std::size_t>(comps)
			                             ? (*names)[static_cast<std::size_t>(c)]
			                             : tr("Component %1").arg(c + 1),
			                         c);
	}
	// No component asked for: a vector starts on its magnitude, other fields on the first component that is not constant.
	const bool scanningLazySteps = selectedComponent < 0 && comps != 3 && _dataset && _dataset->isLazy();
	if (scanningLazySteps)
		QApplication::setOverrideCursor(Qt::WaitCursor);
	const int wanted = selectedComponent >= 0 || comps == 3 ? selectedComponent : defaultComponentForField(*_dataset, fieldIndex);
	if (scanningLazySteps)
		QApplication::restoreOverrideCursor();
	const int index = _componentCombo->findData(wanted);
	_componentCombo->setCurrentIndex(index >= 0 ? index : 0);
}

void SimulationPanel::setRangeDisplay(double lo, double hi, bool custom, bool outward)
{
	const int decimals = decimalsForSpan(hi - lo);
	if (outward)
	{
		lo = roundDown(lo, decimals);
		hi = roundUp(hi, decimals);
	}
	const QSignalBlocker blockMin(_minSpin);
	const QSignalBlocker blockMax(_maxSpin);
	_minSpin->setDecimals(decimals);
	_maxSpin->setDecimals(decimals);
	_minSpin->setValue(lo);
	_maxSpin->setValue(hi);
	_minSpin->setEnabled(custom);
	_maxSpin->setEnabled(custom);
}

int SimulationPanel::rangeMode() const
{
	return _rangeModeCombo->currentData().toInt();
}

void SimulationPanel::populateRangeModes(bool multiStep, const SimulationViewState& state)
{
	const QSignalBlocker block(_rangeModeCombo);
	_rangeModeCombo->clear();
	if (multiStep)
	{
		// A fixed scale over all steps keeps the frames of an animation comparable, so it is the default.
		_rangeModeCombo->addItem(tr("Automatic (all steps)"), 0);
		_rangeModeCombo->addItem(tr("Automatic (this step)"), 1);
	}
	else
		_rangeModeCombo->addItem(tr("Automatic (data range)"), 1);
	_rangeModeCombo->addItem(tr("Custom"), 2);
	const int wanted = state.customRange ? 2 : ((state.allStepsRange && multiStep) ? 0 : 1);
	_rangeModeCombo->setCurrentIndex(std::max(0, _rangeModeCombo->findData(wanted)));
}

bool SimulationPanel::currentDataRange(bool allSteps, float& lo, float& hi) const
{
	if (!_dataset)
		return false;
	const int field = _fieldCombo->currentData().toInt();
	const int component = _componentCombo->currentData().isValid() ? _componentCombo->currentData().toInt() : -1;
	if (allSteps && _dataset->stepCount() > 1)
	{
		// A lazy result reads every step from disk here (cached afterwards): a busy cursor covers the
		// wait instead of threading it (see the LazyScanCursor comment in ModelViewerSimulation.cpp for why).
		const bool showCursor = _dataset->isLazy();
		if (showCursor)
			QApplication::setOverrideCursor(Qt::WaitCursor);
		const bool ok = computeAllStepsRange(*_dataset, field, component, lo, hi);
		if (showCursor)
			QApplication::restoreOverrideCursor();
		return ok;
	}
	DisplayScalar scalar;
	if (!buildDisplayScalar(*_dataset, field, component, scalar, _step))
		return false;
	lo = scalar.minValue;
	hi = scalar.maxValue;
	return true;
}

void SimulationPanel::refreshRangeEdits()
{
	const int mode = rangeMode();
	if (mode == 2)
	{
		_minSpin->setEnabled(true);
		_maxSpin->setEnabled(true);
		return; // keep whatever the user set
	}
	_lastAutoAllSteps = mode == 0;
	float lo = 0.0f, hi = 0.0f;
	if (currentDataRange(mode == 0, lo, hi))
		setRangeDisplay(lo, hi, false, false);
	else
		setRangeDisplay(0.0, 0.0, false, false);
}

SimulationViewState SimulationPanel::currentState() const
{
	SimulationViewState state;
	state.fieldIndex = _fieldCombo->currentData().isValid() ? _fieldCombo->currentData().toInt() : -1;
	// isHidden(), not !isVisible(): the tab may simply not be the current one, which says nothing about the field.
	state.component = !_componentCombo->isHidden() && _componentCombo->currentData().isValid()
		? _componentCombo->currentData().toInt() : -1;
	const int mode = rangeMode();
	state.customRange = mode == 2;
	state.allStepsRange = mode == 0;
	state.step = _step; // informational: ModelViewer keeps the timeline's own step
	if (state.customRange)
	{
		state.rangeMin = _minSpin->value();
		state.rangeMax = _maxSpin->value();
	}
	state.colormap = _colormapCombo->currentData().toInt();
	state.bands = _bandsCombo->currentData().toInt();
	state.markExtrema = _markersCheck->isChecked();
	state.averageCellData = _averageCellsCheck->isChecked();
	state.deform = _deformCheck->isChecked();
	state.deformScale = _deformScaleSpin->value();
	state.sectionFill = _sectionCheck->isChecked();
	state.iso = _isoCheck->isChecked() && _isoCheck->isEnabled();
	state.isoField = _isoFieldCombo->currentData().isValid() ? _isoFieldCombo->currentData().toInt() : -1;
	state.isoLevels = _isoLevelsSpin->value();
	state.streamlines = _streamCheck->isChecked() && _streamCheck->isEnabled();
	state.streamField = _streamFieldCombo->currentData().isValid() ? _streamFieldCombo->currentData().toInt() : -1;
	state.streamSeeds = _streamSeedsSpin->value();
	state.streamOnPlane = _streamPlaneCheck->isChecked();
	state.streamArrows = _streamArrowsCheck->isChecked();
	state.glyphs = _glyphCheck->isChecked() && _glyphCheck->isEnabled();
	state.glyphField = _glyphFieldCombo->currentData().isValid() ? _glyphFieldCombo->currentData().toInt() : -1;
	state.glyphScale = _glyphScaleSpin->value();
	state.glyphCount = _glyphCountSpin->value();
	state.tensorGlyphs = _tensorGlyphCheck->isChecked() && _tensorGlyphCheck->isEnabled();
	state.tensorGlyphScale = _tensorGlyphScaleSpin->value();
	state.tensorGlyphField = _tensorGlyphFieldCombo->currentData().isValid() ? _tensorGlyphFieldCombo->currentData().toInt() : -1;
	state.tensorGlyphCount = _tensorGlyphCountSpin->value();
	state.volume = _volumeCheck->isChecked() && _volumeCheck->isEnabled();
	state.volumeField = _volumeFieldCombo->currentData().isValid() ? _volumeFieldCombo->currentData().toInt() : -1;
	state.volumeResolution = _volumeResolutionCombo->currentData().toInt();
	state.volumeOpacity = _volumeTransferWidget->points();
	state.glyphScaleByMagnitude = _glyphMagnitudeCheck->isChecked();
	state.lineRadius = _lineRadiusSpin->value() / 100.0;
	return state;
}

void SimulationPanel::emitState()
{
	emit viewStateChanged(currentState());
}

void SimulationPanel::onFieldChanged()
{
	if (_updating)
		return;
	const int fieldIndex = _fieldCombo->currentData().toInt();
	// Default component for the new field: the magnitude of a vector, the first component of a tensor.
	populateComponents(fieldIndex, -1);
	populateUnits(fieldIndex);
	refreshRangeEdits();
	emitState();
}

void SimulationPanel::onRangeModeChanged()
{
	if (_updating)
		return;
	if (rangeMode() == 2)
	{
		// Start the custom range from the automatic range that was showing, so switching is a no-op until edited.
		float lo = 0.0f, hi = 0.0f;
		if (currentDataRange(_lastAutoAllSteps, lo, hi))
			setRangeDisplay(lo, hi, true, true);
		else
			setRangeDisplay(_minSpin->value(), _maxSpin->value(), true, false);
	}
	else
		refreshRangeEdits();
	emitState();
}

// ---------------------------------------------------------------------------------------------------------------
// Units
// ---------------------------------------------------------------------------------------------------------------

void SimulationPanel::populateUnits(int fieldIndex)
{
	const ResultField* field = nullptr;
	if (_dataset && fieldIndex >= 0 && static_cast<std::size_t>(fieldIndex) < _dataset->fields.size())
		field = &_dataset->fields[static_cast<std::size_t>(fieldIndex)];

	const QSignalBlocker blockKind(_kindCombo);
	_kindCombo->clear();
	_kindCombo->addItem(tr("Not specified"), QString());
	for (const QuantityKindInfo& kind : quantityKinds())
		_kindCombo->addItem(kind.label, kind.id);
	const QString kindId = field ? field->quantityKind : QString();
	_kindCombo->setCurrentIndex(std::max(0, _kindCombo->findData(kindId)));
	_kindCombo->setEnabled(field != nullptr);

	populateUnitCombos(kindId, field ? field->fileUnit : QString(),
	                   field ? (field->displayUnit.isEmpty() ? field->fileUnit : field->displayUnit) : QString());
	updateUnitLabels(fieldIndex);

	if (!field)
		_unitStatusLabel->setText(QString());
	else if (field->quantityKind.isEmpty() || field->fileUnit.isEmpty())
		_unitStatusLabel->setText(tr("Unit not specified. Choose the quantity, then the unit the values are written in."));
	else if (!field->unitConfirmed)
		_unitStatusLabel->setText(tr("Assumed from the field name and the file type. Confirm or change it."));
	else
		_unitStatusLabel->setText(QString());
	_unitStatusLabel->setVisible(!_unitStatusLabel->text().isEmpty());
}

void SimulationPanel::populateUnitCombos(const QString& kindId, const QString& fileUnit, const QString& displayUnit)
{
	const QSignalBlocker blockFile(_fileUnitCombo);
	const QSignalBlocker blockDisplay(_displayUnitCombo);
	_fileUnitCombo->clear();
	_displayUnitCombo->clear();
	const QStringList symbols = unitSymbols(kindId);
	_fileUnitCombo->addItem(tr("(not specified)"), QString());
	if (symbols.isEmpty())
	{
		_displayUnitCombo->addItem(tr("(not specified)"), QString());
		_fileUnitCombo->setEnabled(false);
		_displayUnitCombo->setEnabled(false);
		return;
	}
	for (const QString& symbol : symbols)
	{
		_fileUnitCombo->addItem(symbol, symbol);
		_displayUnitCombo->addItem(symbol, symbol);
	}
	_fileUnitCombo->setCurrentIndex(std::max(0, _fileUnitCombo->findData(fileUnit)));
	_fileUnitCombo->setEnabled(true);
	// Showing in another unit needs to know what the numbers are in first.
	if (fileUnit.isEmpty())
	{
		_displayUnitCombo->insertItem(0, tr("(not specified)"), QString());
		_displayUnitCombo->setCurrentIndex(0);
		_displayUnitCombo->setEnabled(false);
	}
	else
	{
		_displayUnitCombo->setCurrentIndex(std::max(0, _displayUnitCombo->findData(displayUnit.isEmpty() ? fileUnit : displayUnit)));
		_displayUnitCombo->setEnabled(true);
	}
}

// The range boxes are in the display unit; say which.
void SimulationPanel::updateUnitLabels(int fieldIndex)
{
	QString unit;
	if (_dataset && fieldIndex >= 0 && static_cast<std::size_t>(fieldIndex) < _dataset->fields.size())
	{
		const ResultField& f = _dataset->fields[static_cast<std::size_t>(fieldIndex)];
		unit = f.displayUnit.isEmpty() ? f.fileUnit : f.displayUnit;
	}
	_minLabel->setText(unit.isEmpty() ? tr("Minimum:") : tr("Minimum [%1]:").arg(unit));
	_maxLabel->setText(unit.isEmpty() ? tr("Maximum:") : tr("Maximum [%1]:").arg(unit));
}

void SimulationPanel::onKindEdited()
{
	if (_updating)
		return;
	const QString kindId = _kindCombo->currentData().toString();
	// A new quantity: the unit is NOT assumed - the user says what the values are written in next.
	populateUnitCombos(kindId, QString(), QString());
	emit unitsChanged(_fieldCombo->currentData().toInt(), kindId, QString(), QString());
}

void SimulationPanel::onUnitEdited()
{
	if (_updating)
		return;
	const QString fileUnit = _fileUnitCombo->currentData().toString();
	QString displayUnit = _displayUnitCombo->currentData().toString();
	if (fileUnit.isEmpty())
		displayUnit.clear();
	else if (displayUnit.isEmpty())
		displayUnit = fileUnit; // just told what the values are in: show them as they are until another unit is chosen
	emit unitsChanged(_fieldCombo->currentData().toInt(), _kindCombo->currentData().toString(), fileUnit, displayUnit);
}
