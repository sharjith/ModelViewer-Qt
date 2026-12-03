#include "MaterialVariantsPanel.h"
#include "LanguageManager.h"
#include "SceneGraph.h"

#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPaintEvent>
#include <QPixmap>
#include <QPushButton>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>

// ---------------------------------------------------------------------------
// Icon helpers
// ---------------------------------------------------------------------------

static QIcon makeCircleIcon(bool filled, const QColor& color)
{
    constexpr int S = 16;
    QPixmap pm(S, S);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(color, 1.25));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(QRectF(2.0, 2.0, S - 4.0, S - 4.0));
    if (filled)
    {
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawEllipse(QRectF(5.1, 5.1, S - 10.2, S - 10.2));
    }
    p.end();

    return QIcon(pm);
}

// ---------------------------------------------------------------------------
// MaterialVariantsPanel
// ---------------------------------------------------------------------------

MaterialVariantsPanel::MaterialVariantsPanel(QWidget* parent)
    : QWidget(parent)
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    _filterEdit = new QLineEdit(this);
    _filterEdit->setClearButtonEnabled(true);
    _filterEdit->setPlaceholderText(tr("Filter variants..."));
    _filterEdit->setVisible(false); // shown once a list is long enough to need it (refresh)
    layout->addWidget(_filterEdit);

    _tree = new QTreeWidget(this);
    _tree->setHeaderHidden(true);
    _tree->setColumnCount(1);
    _tree->setRootIsDecorated(true);
    _tree->setIndentation(16);
    _tree->setAlternatingRowColors(true);
    _tree->setSelectionMode(QAbstractItemView::NoSelection);
    _tree->setFocusPolicy(Qt::NoFocus);
    _tree->setContextMenuPolicy(Qt::CustomContextMenu);
    layout->addWidget(_tree, 1);

    _captureButton = new QPushButton(tr("Add Variant..."), this);
    _captureButton->setToolTip(tr("Capture the current file's live material state as a new variant"));
    _setDefaultButton = new QPushButton(tr("Set as Default"), this);
    _setDefaultButton->setToolTip(tr("Make the active variant's material the file's fallback/default"));
    _deleteButton = new QPushButton(tr("Delete"), this);
    _deleteButton->setToolTip(tr("Delete the active variant"));
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged, this, &MaterialVariantsPanel::retranslateUI);

    auto* buttonRow = new QHBoxLayout();
    buttonRow->setContentsMargins(8, 0, 8, 8);
    buttonRow->setSpacing(8);
    buttonRow->addWidget(_captureButton);
    buttonRow->addStretch(1);
    buttonRow->addWidget(_setDefaultButton);
    buttonRow->addWidget(_deleteButton);
    layout->addLayout(buttonRow);

    connect(_filterEdit, &QLineEdit::textChanged, this, [this] { applyFilter(); });
    connect(_tree, &QTreeWidget::itemClicked,
            this,  &MaterialVariantsPanel::onItemClicked);
    connect(_tree, &QWidget::customContextMenuRequested,
            this, &MaterialVariantsPanel::onTreeContextMenuRequested);
    connect(_captureButton, &QPushButton::clicked, this, &MaterialVariantsPanel::onCaptureButtonClicked);
    connect(_setDefaultButton, &QPushButton::clicked, this, &MaterialVariantsPanel::onSetDefaultButtonClicked);
    connect(_deleteButton, &QPushButton::clicked, this, &MaterialVariantsPanel::onDeleteButtonClicked);

    updateButtonStates();
}

void MaterialVariantsPanel::setSceneGraph(SceneGraph* sg)
{
    _sceneGraph = sg;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

void MaterialVariantsPanel::refresh()
{
    _tree->clear();

    if (!_sceneGraph)
    {
        _currentFile.clear();
        updateButtonStates();
        return;
    }

    // Every loaded file gets a row, not just ones that already carry
    // KHR_materials_variants - "Capture Current as Variant..." needs to be
    // reachable on plain STEP/OBJ/etc. files too, so users can build up
    // variants from scratch before exporting to glTF/GLB.
    const QStringList files = _sceneGraph->allSourceFiles();
    if (!files.contains(_currentFile))
        _currentFile = files.isEmpty() ? QString() : files.first();

    for (const QString& sourceFile : files)
    {
        const GltfVariantData vd  = _sceneGraph->variantDataForFile(sourceFile);
        const int             active = _sceneGraph->activeVariantForFile(sourceFile);

        // --- Single-file: one tree item per file ---
        const QString displayName = QFileInfo(sourceFile).fileName();
        QTreeWidgetItem* fileItem = makeFileItem(sourceFile, displayName);
        _tree->addTopLevelItem(fileItem);

        if (vd.sets.size() > 1)
        {
            // Several variant sets (USD): one row per set, each chosen on its own.
            for (int s = 0; s < vd.sets.size(); ++s)
            {
                const GltfVariantSet& set = vd.sets[s];
                auto* setItem = new QTreeWidgetItem();
                setItem->setText(0, set.label);
                setItem->setData(0, IsSetItemRole, true);
                setItem->setData(0, IsFileItemRole, false);
                setItem->setData(0, SetIndexRole, s);
                setItem->setFlags(setItem->flags() & ~Qt::ItemIsSelectable);
                fileItem->addChild(setItem);
                const int activeInSet = _sceneGraph->activeVariantInSet(sourceFile, s);
                // Not "Default": USD files often have a variant of that name, which would show up twice.
                QTreeWidgetItem* def = makeVariantItem(tr("As Authored"), -1, activeInSet == -1);
                def->setToolTip(0, tr("Back to the variant this set has when the file is opened"));
                def->setData(0, SetIndexRole, s);
                setItem->addChild(def);
                const QString prefix = set.label + QStringLiteral(": ");
                for (int i = set.first; i < set.first + set.count && i < vd.variantNames.size(); ++i)
                {
                    QString name = vd.variantNames[i];
                    if (name.startsWith(prefix))
                        name.remove(0, prefix.size());
                    QTreeWidgetItem* child = makeVariantItem(name, i, activeInSet == i);
                    child->setData(0, SetIndexRole, s);
                    setItem->addChild(child);
                }
                setItem->setExpanded(vd.sets.size() <= 8); // a file with hundreds of sets (a kitchen) starts collapsed
            }
            fileItem->setExpanded(true);
            continue;
        }

        // "Default" entry always first (variantIndex -1)
        fileItem->addChild(makeVariantItem(tr("Default"), -1, active == -1));

        for (int i = 0; i < vd.variantNames.size(); ++i)
            fileItem->addChild(makeVariantItem(vd.variantNames[i], i, active == i));

        fileItem->setExpanded(true);
    }

    // The filter box is for long lists (a kitchen with hundreds of sets, a file with dozens of variants).
    int rows = 0;
    for (QTreeWidgetItemIterator it(_tree); *it; ++it)
        ++rows;
    _filterEdit->setVisible(rows > 24);
    applyFilter();
    updateButtonStates();
}

void MaterialVariantsPanel::applyFilter()
{
    const QString text = _filterEdit->isVisible() ? _filterEdit->text().trimmed() : QString();
    const auto matches = [&text](const QTreeWidgetItem* item) { return text.isEmpty() || item->text(0).contains(text, Qt::CaseInsensitive); };
    for (int f = 0; f < _tree->topLevelItemCount(); ++f)
    {
        QTreeWidgetItem* fileItem = _tree->topLevelItem(f);
        for (int c = 0; c < fileItem->childCount(); ++c)
        {
            QTreeWidgetItem* child = fileItem->child(c);
            if (!child->data(0, IsSetItemRole).toBool())
            {
                // a variant of a file with one set (the Default row stays)
                child->setHidden(child->data(0, VariantIndexRole).toInt() >= 0 && !matches(child));
                continue;
            }
            // a set row: its own name matching shows all its variants, else the variants that match decide
            const bool setMatches = matches(child);
            bool anyVisible = false;
            for (int v = 0; v < child->childCount(); ++v)
            {
                QTreeWidgetItem* variant = child->child(v);
                const bool reset = variant->data(0, VariantIndexRole).toInt() < 0;
                const bool show = reset || setMatches || matches(variant);
                variant->setHidden(!show);
                anyVisible = anyVisible || (show && !reset && !text.isEmpty());
            }
            child->setHidden(!text.isEmpty() && !setMatches && !anyVisible);
            if (!text.isEmpty() && !child->isHidden())
                child->setExpanded(true);
        }
    }
}

void MaterialVariantsPanel::retranslateUI()
{
    _captureButton->setText(tr("Add Variant..."));
    _captureButton->setToolTip(tr("Capture the current file's live material state as a new variant"));
    _setDefaultButton->setText(tr("Set as Default"));
    _setDefaultButton->setToolTip(tr("Make the active variant's material the file's fallback/default"));
    _deleteButton->setText(tr("Delete"));
    _deleteButton->setToolTip(tr("Delete the active variant"));
    _filterEdit->setPlaceholderText(tr("Filter variants..."));
    refresh();   // the "Default" row is built with tr()
}

void MaterialVariantsPanel::setDetachedOverlayMode(bool enabled)
{
    if (_overlayMode == enabled)
        return;

    if (enabled)
    {
        _savedStyleSheet        = _tree->styleSheet();
        _savedPalette           = _tree->palette();
        _savedViewportPalette   = _tree->viewport()->palette();
        _savedAutoFill          = _tree->autoFillBackground();
        _savedViewportAutoFill  = _tree->viewport()->autoFillBackground();

        QPalette p = _savedPalette;
        QColor base      = p.color(QPalette::Base);
        QColor alternate = p.color(QPalette::AlternateBase);
        base.setAlpha(0);
        alternate.setAlpha(0);
        p.setColor(QPalette::Base, base);
        p.setColor(QPalette::AlternateBase, alternate);

        _tree->setPalette(p);
        _tree->viewport()->setPalette(p);
        _tree->setAutoFillBackground(false);
        _tree->viewport()->setAutoFillBackground(false);
        _tree->setAttribute(Qt::WA_NoSystemBackground, true);
        _tree->viewport()->setAttribute(Qt::WA_NoSystemBackground, true);
        _tree->viewport()->setAttribute(Qt::WA_StyledBackground, false);
        setProperty("detachedOverlayMode", true);
        _tree->setProperty("detachedOverlayMode", true);
        _tree->viewport()->setProperty("detachedOverlayMode", true);
        _tree->setStyleSheet(QString());

        setAttribute(Qt::WA_NoSystemBackground, true);
        setAutoFillBackground(false);
    }
    else
    {
        _tree->setStyleSheet(_savedStyleSheet);
        _tree->setPalette(_savedPalette);
        _tree->viewport()->setPalette(_savedViewportPalette);
        _tree->setAutoFillBackground(_savedAutoFill);
        _tree->viewport()->setAutoFillBackground(_savedViewportAutoFill);
        _tree->setAttribute(Qt::WA_NoSystemBackground, false);
        _tree->viewport()->setAttribute(Qt::WA_NoSystemBackground, false);
        _tree->viewport()->setAttribute(Qt::WA_StyledBackground, false);
        setProperty("detachedOverlayMode", false);
        _tree->setProperty("detachedOverlayMode", false);
        _tree->viewport()->setProperty("detachedOverlayMode", false);

        setAttribute(Qt::WA_NoSystemBackground, false);
        setAutoFillBackground(true);
    }

    _overlayMode = enabled;
    refreshDetachedOverlayTheme();
    _tree->viewport()->update();
    _tree->update();
    update();
}

void MaterialVariantsPanel::refreshDetachedOverlayTheme()
{
    if (!_overlayMode || !_tree)
        return;

    const bool lightText = property("overlayViewerLightText").toBool();
    const QColor textColor = lightText ? QColor(255, 255, 255) : QColor(0, 0, 0);
    _detachedOverlayFillColor = lightText ? QColor(255, 255, 255, 65) : QColor(0, 0, 0, 45);

    QPalette treePalette = _tree->palette();
    treePalette.setColor(QPalette::Text, textColor);
    treePalette.setColor(QPalette::WindowText, textColor);
    treePalette.setColor(QPalette::ButtonText, textColor);
    treePalette.setColor(QPalette::HighlightedText, textColor);
    _tree->setPalette(treePalette);

    QPalette viewportPalette = _tree->viewport()->palette();
    viewportPalette.setColor(QPalette::Text, textColor);
    viewportPalette.setColor(QPalette::WindowText, textColor);
    viewportPalette.setColor(QPalette::ButtonText, textColor);
    viewportPalette.setColor(QPalette::HighlightedText, textColor);
    _tree->viewport()->setPalette(viewportPalette);

    if (_sceneGraph)
        refresh();
}

void MaterialVariantsPanel::paintEvent(QPaintEvent* event)
{
    if (_overlayMode)
    {
        QPainter painter(this);
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(event->rect(), _detachedOverlayFillColor);
    }

    QWidget::paintEvent(event);
}

// ---------------------------------------------------------------------------
// Slots
// ---------------------------------------------------------------------------

void MaterialVariantsPanel::onItemClicked(QTreeWidgetItem* item, int /*column*/)
{
    if (!item)
        return;

    const bool isFileItem = item->data(0, IsFileItemRole).toBool();
    if (isFileItem)
    {
        // Clicking the file label doesn't activate anything, but it's still
        // how the user points the bottom buttons at a file with no variants
        // of its own yet.
        _currentFile = item->data(0, SourceFileRole).toString();
        updateButtonStates();
        return;
    }

    if (item->data(0, IsSetItemRole).toBool())
        return; // a set row only groups its variants

    // SourceFileRole is stored on the file-level item, not on variant items.
    const QString sourceFile = sourceFileOf(item);
    const int variantIndex = item->data(0, VariantIndexRole).toInt();
    const int setIndex = item->data(0, SetIndexRole).isValid() ? item->data(0, SetIndexRole).toInt() : 0;

    if (sourceFile.isEmpty())
        return;

    _currentFile = sourceFile;

    // Update radio icons for this file's (or set's) children
    markActiveVariant(sourceFile, setIndex, variantIndex);
    updateButtonStates();

    emit variantActivated(sourceFile, variantIndex);
    emit variantActivatedInSet(sourceFile, setIndex, variantIndex);
}

void MaterialVariantsPanel::onTreeContextMenuRequested(const QPoint& pos)
{
    if (!_tree)
        return;

    QTreeWidgetItem* item = _tree->itemAt(pos);
    if (!item)
        return;

    if (item->data(0, IsSetItemRole).toBool())
        return;
    const bool isFileItem = item->data(0, IsFileItemRole).toBool();
    const QString sourceFile = sourceFileOf(item);
    const int variantIndex = isFileItem ? -1 : item->data(0, VariantIndexRole).toInt();

    if (sourceFile.isEmpty())
        return;
    // The edit actions work on a flat material list; variants that hide or show meshes, or several sets, are not edited here.
    {
        const GltfVariantData vd = _sceneGraph ? _sceneGraph->variantDataForFile(sourceFile) : GltfVariantData();
        if (vd.hasSubsetEffects() || vd.sets.size() > 1)
            return;
    }
    if (!isFileItem && variantIndex < 0)
        return;

    QMenu menu(this);
    QAction* captureAction = isFileItem ? menu.addAction(QIcon(":/icons/res/capture_variant.png"), tr("Capture Current as Variant...")) : nullptr;
    QAction* setDefaultAction = !isFileItem ? menu.addAction(QIcon(":/icons/res/set_as_default.png"), tr("Set as Default")) : nullptr;
    menu.addSeparator();
    QAction* deleteAction = menu.addAction(QIcon(":/icons/res/delete.png"), isFileItem ? tr("Delete All") : tr("Delete"));
    QAction* chosen = menu.exec(_tree->viewport()->mapToGlobal(pos));

    if (chosen == deleteAction)
    {
        emit variantDeleteRequested(sourceFile, variantIndex);
    }
    else if (chosen == captureAction)
    {
        promptCaptureVariant(sourceFile);
    }
    else if (chosen == setDefaultAction)
    {
        emit setDefaultVariantRequested(sourceFile, variantIndex);
    }
}

void MaterialVariantsPanel::onCaptureButtonClicked()
{
    promptCaptureVariant(_currentFile);
}

void MaterialVariantsPanel::onSetDefaultButtonClicked()
{
    if (!_sceneGraph || _currentFile.isEmpty())
        return;

    const int activeVariant = _sceneGraph->activeVariantForFile(_currentFile);
    if (activeVariant < 0)
        return;

    emit setDefaultVariantRequested(_currentFile, activeVariant);
}

void MaterialVariantsPanel::onDeleteButtonClicked()
{
    if (!_sceneGraph || _currentFile.isEmpty())
        return;

    const int activeVariant = _sceneGraph->activeVariantForFile(_currentFile);
    if (activeVariant < 0)
        return;

    emit variantDeleteRequested(_currentFile, activeVariant);
}

void MaterialVariantsPanel::promptCaptureVariant(const QString& sourceFile)
{
    if (sourceFile.isEmpty())
        return;

    const int existingCount = _sceneGraph ? _sceneGraph->variantDataForFile(sourceFile).variantNames.size() : 0;
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Capture Variant"),
        tr("Variant name:"), QLineEdit::Normal,
        tr("Variant %1").arg(existingCount + 1), &ok).trimmed();
    if (ok && !name.isEmpty())
        emit captureVariantRequested(sourceFile, name);
}

void MaterialVariantsPanel::updateButtonStates()
{
    const bool hasFile = _sceneGraph && !_currentFile.isEmpty();
    const int activeVariant = hasFile ? _sceneGraph->activeVariantForFile(_currentFile) : -1;

    // Capture, Set as Default and Delete work on a flat material list: not for variants that hide or show meshes, nor for several sets.
    bool editable = hasFile;
    if (hasFile)
    {
        const GltfVariantData vd = _sceneGraph->variantDataForFile(_currentFile);
        editable = !vd.hasSubsetEffects() && vd.sets.size() <= 1;
    }
    if (_captureButton)
        _captureButton->setEnabled(editable);
    if (_setDefaultButton)
        _setDefaultButton->setEnabled(editable && activeVariant >= 0);
    if (_deleteButton)
        _deleteButton->setEnabled(editable && activeVariant >= 0);
}

// ---------------------------------------------------------------------------
// Private helpers
// ---------------------------------------------------------------------------

QTreeWidgetItem* MaterialVariantsPanel::makeFileItem(const QString& sourceFile,
                                                      const QString& displayName) const
{
    auto* item = new QTreeWidgetItem();
    item->setText(0, displayName);
    item->setToolTip(0, sourceFile);
    item->setData(0, SourceFileRole,  sourceFile);
    item->setData(0, IsFileItemRole,  true);
    item->setData(0, VariantIndexRole, QVariant());
    item->setFlags(item->flags() & ~Qt::ItemIsSelectable);
    QFont f = item->font(0);
    f.setBold(true);
    item->setFont(0, f);
    return item;
}

QTreeWidgetItem* MaterialVariantsPanel::makeVariantItem(const QString& label,
                                                         int variantIndex,
                                                         bool active) const
{
    auto* item = new QTreeWidgetItem();
    item->setText(0, label);
    item->setData(0, VariantIndexRole, variantIndex);
    item->setData(0, IsFileItemRole,   false);
    item->setFlags(item->flags() & ~Qt::ItemIsSelectable);
    item->setIcon(0, active ? activeIcon() : inactiveIcon());
    return item;
}

QString MaterialVariantsPanel::sourceFileOf(const QTreeWidgetItem* item)
{
    while (item && item->parent())
        item = item->parent();
    return item ? item->data(0, SourceFileRole).toString() : QString();
}

void MaterialVariantsPanel::markActiveVariant(const QString& sourceFile, int setIndex, int variantIndex)
{
    for (int ti = 0; ti < _tree->topLevelItemCount(); ++ti)
    {
        QTreeWidgetItem* fileItem = _tree->topLevelItem(ti);
        if (fileItem->data(0, SourceFileRole).toString() != sourceFile)
            continue;

        for (int ci = 0; ci < fileItem->childCount(); ++ci)
        {
            QTreeWidgetItem* child = fileItem->child(ci);
            if (child->data(0, IsSetItemRole).toBool())
            {
                // radio icons only within the set that was clicked
                if (child->data(0, SetIndexRole).toInt() != setIndex)
                    continue;
                for (int vi = 0; vi < child->childCount(); ++vi)
                {
                    QTreeWidgetItem* variantItem = child->child(vi);
                    const int idx = variantItem->data(0, VariantIndexRole).toInt();
                    variantItem->setIcon(0, (idx == variantIndex) ? activeIcon() : inactiveIcon());
                }
                continue;
            }
            const int idx = child->data(0, VariantIndexRole).toInt();
            child->setIcon(0, (idx == variantIndex) ? activeIcon() : inactiveIcon());
        }
        break;
    }

    if (_sceneGraph)
        _sceneGraph->setActiveVariant(sourceFile, variantIndex);
}

void MaterialVariantsPanel::syncActiveMarks()
{
    if (!_sceneGraph || !_tree)
        return;
    for (int ti = 0; ti < _tree->topLevelItemCount(); ++ti)
    {
        QTreeWidgetItem* fileItem = _tree->topLevelItem(ti);
        const QString file = fileItem->data(0, SourceFileRole).toString();
        const int fileActive = _sceneGraph->activeVariantForFile(file);
        for (int ci = 0; ci < fileItem->childCount(); ++ci)
        {
            QTreeWidgetItem* child = fileItem->child(ci);
            if (child->data(0, IsSetItemRole).toBool())
            {
                const int active = _sceneGraph->activeVariantInSet(file, child->data(0, SetIndexRole).toInt());
                for (int vi = 0; vi < child->childCount(); ++vi)
                    child->child(vi)->setIcon(0, child->child(vi)->data(0, VariantIndexRole).toInt() == active ? activeIcon() : inactiveIcon());
                continue;
            }
            child->setIcon(0, child->data(0, VariantIndexRole).toInt() == fileActive ? activeIcon() : inactiveIcon());
        }
    }
}

QIcon MaterialVariantsPanel::activeIcon() const
{
    const QColor c = _tree ? _tree->palette().color(QPalette::Text)
                           : palette().color(QPalette::Text);
    return makeCircleIcon(true, c);
}

QIcon MaterialVariantsPanel::inactiveIcon() const
{
    QColor c = _tree ? _tree->palette().color(QPalette::Text)
                     : palette().color(QPalette::Text);
    c.setAlpha(160);
    return makeCircleIcon(false, c);
}
