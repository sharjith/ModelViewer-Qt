#include "SceneTreeWidget.h"
#include "ImportDiagnostics.h"
#include "SceneGraph.h"
#include "SceneNode.h"
#include "ViewportWidget.h"
#include "RenderableMesh.h"

#include <QApplication>
#include <QCoreApplication>
#include <QContextMenuEvent>
#include <QElapsedTimer>
#include <QHeaderView>
#include <QItemSelection>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPointer>
#include <QProxyStyle>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleOption>
#include <QStyledItemDelegate>
#include <QScrollBar>
#include <QWheelEvent>
#include <algorithm>
#include <limits>

// ---------------------------------------------------------------------------
// Icon helpers
// ---------------------------------------------------------------------------

static QPixmap makeGreyscale(const QPixmap& src)
{
    QImage img = src.toImage().convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < img.height(); ++y)
    {
        QRgb* line = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < img.width(); ++x)
        {
            const int g = qGray(line[x]);
            line[x] = qRgba(g, g, g, qAlpha(line[x]));
        }
    }
    return QPixmap::fromImage(img);
}

// Lazy-loaded once (after QApplication exists).
// To swap icon sets, change the resource paths here.
struct TreeIcons
{
    QPixmap fileNormal,     fileGrey;
    QPixmap assemblyNormal, assemblyGrey;
    QPixmap meshNormal,     meshGrey;

    TreeIcons()
    {
        QPixmap f(":/icons/res/document-root.png");
        QPixmap a(":/icons/res/assembly.png");
        QPixmap m(":/icons/res/mesh.png");
        fileNormal     = f; fileGrey     = makeGreyscale(f);
        assemblyNormal = a; assemblyGrey = makeGreyscale(a);
        meshNormal     = m; meshGrey     = makeGreyscale(m);
    }
};

static const TreeIcons& treeIcons()
{
    static TreeIcons inst;
    return inst;
}

// The icon with a small warning (severity 1) or error (severity 2) mark in its lower right corner. Severity 0
// returns the icon unchanged. Results are cached per base pixmap and severity.
static QPixmap badgedIcon(const QPixmap& base, int severity)
{
    if (severity <= 0 || base.isNull())
        return base;
    static QHash<qint64, QPixmap> cache;
    const qint64 key = base.cacheKey() * 4 + qMin(severity, 2);
    const auto found = cache.constFind(key);
    if (found != cache.cend())
        return *found;
    const QStyle::StandardPixmap which = severity >= 2 ? QStyle::SP_MessageBoxCritical : QStyle::SP_MessageBoxWarning;
    QPixmap result = base;
    const int side = qMax(8, base.width() * 3 / 5);
    const QPixmap mark = QApplication::style()->standardIcon(which).pixmap(side, side);
    QPainter painter(&result);
    painter.drawPixmap(base.width() - side, base.height() - side, mark);
    painter.end();
    cache.insert(key, result);
    return result;
}

// ---------------------------------------------------------------------------
// PlusMinusStyle
//
// Replaces the platform arrow branch indicator with a classic +/- box.
// ---------------------------------------------------------------------------
class PlusMinusStyle : public QProxyStyle
{
public:
    // Constructed once per SceneTreeWidget instance (see the constructor's
    // setStyle(new PlusMinusStyle(style(), this))) and never shared with any other widget, so
    // _owner is always the one tree this style belongs to - a reliable source for
    // "detachedOverlayMode" independent of whatever `w` a given drawPrimitive() call happens to
    // pass in. That matters because it's not always the tree itself or its viewport(): some Qt
    // internal calls (QTreeView::drawRow()'s separate "current row" focus-rect draw - see the
    // PE_FrameFocusRect case below) call style()->drawPrimitive() with NO widget argument at
    // all (defaults to nullptr), so a `w && w->property(...)` check silently never suppresses
    // that specific call no matter what `w` would have said had it been passed.
    explicit PlusMinusStyle(QStyle* base, QWidget* owner) : QProxyStyle(base), _owner(owner) {}

    void drawPrimitive(PrimitiveElement    pe,
                       const QStyleOption* opt,
                       QPainter*           p,
                       const QWidget*      w) const override
    {
        if (pe == PE_IndicatorBranch && (opt->state & State_Children))
        {
            const int sz = 11;
            QRect box = QRect(opt->rect.center() - QPoint(sz / 2, sz / 2),
                              QSize(sz, sz));
            const bool detachedOverlay =
                (w && w->property("detachedOverlayMode").toBool());
            const bool lightText =
                detachedOverlay && w ? w->property("overlayViewerLightText").toBool() : false;
            const QColor textColor = detachedOverlay
                ? (lightText ? QColor(255, 255, 255) : QColor(0, 0, 0))
                : opt->palette.text().color();
            const QColor baseColor = detachedOverlay
                ? (lightText ? QColor(24, 24, 24, 225) : QColor(255, 255, 255, 225))
                : opt->palette.base().color();
            p->save();
            p->setPen(QPen(textColor, 1));
            p->setBrush(baseColor);
            p->drawRect(box);
            // Horizontal bar
            p->drawLine(box.left() + 2,  box.center().y(),
                        box.right() - 2, box.center().y());
            // Vertical bar only when closed (+)
            if (!(opt->state & State_Open))
                p->drawLine(box.center().x(), box.top() + 2,
                            box.center().x(), box.bottom() - 2);
            p->restore();
            return;
        }

        // The scrollbars are transparent hover-to-reveal strips, so the small square where the
        // horizontal and vertical ones meet must not paint either - QAbstractScrollArea draws it
        // with this primitive on the tree itself, and it otherwise shows as a lone box.
        if (pe == PE_PanelScrollAreaCorner)
            return;

        const bool ownerIsDetachedOverlay =
            _owner && _owner->property("detachedOverlayMode").toBool();

        // QTreeView::drawRow() paints the branch/indentation area's background via THIS
        // primitive directly - entirely outside the item delegate, with State_Selected still
        // set for that first call (see its own comment: "background of the branch (in selected
        // state...) is now delegated to the style using PE_PanelItemViewRow") - which is exactly
        // where a lingering native selection tint kept showing up even after
        // OverlayTreeItemDelegate::paint() was drawing its own narrower, theme-independent
        // highlight for the item's own content column. Suppress it entirely for the overlay
        // tree: every bit of highlighting there is now hand-drawn by the delegate on purpose,
        // so nothing else should paint a row-level background at all.
        if (pe == PE_PanelItemViewRow && ownerIsDetachedOverlay)
            return;

        // (The native "current item" focus rect is handled differently - not here. See
        // OverlayTreeItemDelegate::paint()'s State_HasFocus stripping: two earlier attempts at
        // suppressing it from this class instead, via a PE_FrameFocusRect case here, each turned
        // out to target the wrong call site. Clearing the state flag at its source is simpler
        // and doesn't depend on which style instance ends up handling the draw.)

        QProxyStyle::drawPrimitive(pe, opt, p, w);
    }

private:
    // QPointer: the style can be reached by a widget painting after its tree is gone (see the
    // constructor's setStyle() comment); a raw pointer there crashed in QObject::property().
    QPointer<QWidget> _owner;
};

class OverlayTreeItemDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    int rowPadding = 0;

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        QSize size = QStyledItemDelegate::sizeHint(option, index);
        size.setHeight(size.height() + 2 * rowPadding);
        return size;
    }

    void paint(QPainter* painter,
               const QStyleOptionViewItem& option,
               const QModelIndex& index) const override
    {
        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);

        const bool detachedOverlay =
            (opt.widget && opt.widget->property("detachedOverlayMode").toBool());
        const bool lightText =
            detachedOverlay && opt.widget ? opt.widget->property("overlayViewerLightText").toBool() : false;
        const QColor detachedTextColor = lightText ? QColor(255, 255, 255) : QColor(0, 0, 0);
        const QColor detachedHighlightTextColor = detachedTextColor;

        if (detachedOverlay)
        {
            opt.palette.setColor(QPalette::Text, detachedTextColor);
            opt.palette.setColor(QPalette::WindowText, detachedTextColor);
            opt.palette.setColor(QPalette::ButtonText, detachedTextColor);
            opt.palette.setColor(QPalette::HighlightedText, detachedHighlightTextColor);

            // Strip State_HasFocus here, at the SOURCE, rather than trying to suppress whatever
            // native primitive/control ends up drawing the focus rect downstream - two attempts
            // at the latter (checking a widget property in PlusMinusStyle::drawPrimitive(), via
            // both the `w` parameter and a stored owner pointer) each targeted a real but
            // ultimately wrong call site (CE_ItemViewItem's own focus frame; then a
            // QTreeView::drawRow() code path that turned out to require allColumnsShowFocus,
            // which is false here and never enabled anywhere in this codebase - so it was never
            // actually firing). QCommonStyle::drawControl(CE_ItemViewItem)'s focus-rect block is
            // gated purely on state flags IN THE OPTION ITSELF, regardless of which style
            // instance ends up handling it - clearing the flag here means nothing downstream can
            // draw it no matter which widget/style/proxy path Qt happens to route through.
            opt.state &= ~QStyle::State_HasFocus;
        }

        // Draw the selected/hover background OURSELVES, sized to the item's own natural content
        // width, then strip State_Selected/State_MouseOver before delegating the rest of the
        // painting (icon/text/checkbox) to the native style. Three earlier attempts relying on
        // the native/CSS-driven CE_ItemViewItem background painting (a painter clip, then
        // shrinking opt.rect, then measuring with a state-neutral option) each fixed one
        // mechanism but never actually got a visible highlight back - state-dependent
        // sizeFromContents(), render-rule caching, and clip-region re-intersection inside
        // QStyleSheetStyle all interact in ways that proved unpredictable across this app's
        // several bundled QSS themes. Drawing a simple, theme-independent, always-correct
        // highlight directly - matching the same adaptive-contrast approach already used below
        // for the checkbox indicator - sidesteps all of that instead of continuing to fight it.
        if (detachedOverlay && (opt.state & (QStyle::State_Selected | QStyle::State_MouseOver)))
        {
            QStyleOptionViewItem neutralOpt(opt);
            neutralOpt.state &= ~(QStyle::State_Selected | QStyle::State_MouseOver);
            const int naturalWidth = sizeHint(neutralOpt, index).width();

            QRect highlightRect = opt.rect;
            highlightRect.setWidth(qMin(highlightRect.width(), naturalWidth));
            if (highlightRect.width() > 0 && highlightRect.height() > 0)
            {
                const bool isSelected = (opt.state & QStyle::State_Selected) != 0;
                QColor fill = lightText ? QColor(255, 255, 255) : QColor(0, 0, 0);
                fill.setAlpha(isSelected ? 95 : 55);
                painter->save();
                painter->setPen(Qt::NoPen);
                painter->setBrush(fill);
                painter->drawRect(highlightRect);
                painter->restore();
            }

            opt.state &= ~(QStyle::State_Selected | QStyle::State_MouseOver);
        }

        if (!detachedOverlay || !(opt.features & QStyleOptionViewItem::HasCheckIndicator))
        {
            QStyledItemDelegate::paint(painter, opt, index);
            return;
        }

        QStyleOptionViewItem contentOpt(opt);
        contentOpt.features &= ~QStyleOptionViewItem::HasCheckIndicator;
        QStyledItemDelegate::paint(painter, contentOpt, index);

        QStyle* style = opt.widget ? opt.widget->style() : QApplication::style();
        const QRect indicatorRect = style->subElementRect(QStyle::SE_ItemViewItemCheckIndicator,
                                                          &opt, opt.widget);
        if (!indicatorRect.isValid())
            return;

        const QColor textColor = (opt.state & QStyle::State_Selected)
            ? opt.palette.color(QPalette::HighlightedText)
            : opt.palette.color(QPalette::Text);
        const bool darkText = textColor.lightnessF() < 0.5;
        const QColor boxFill = darkText
            ? QColor(255, 255, 255, 225)
            : QColor(28, 28, 28, 225);
        const QColor boxBorder = darkText
            ? QColor(0, 0, 0, 100)
            : QColor(255, 255, 255, 110);

        const QRect box = indicatorRect.adjusted(1, 1, -1, -1);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setPen(QPen(boxBorder, 1.0));
        painter->setBrush(boxFill);
        painter->drawRoundedRect(box, 2.0, 2.0);

        const QVariant checkData = index.data(Qt::CheckStateRole);
        const Qt::CheckState state = static_cast<Qt::CheckState>(checkData.toInt());
        painter->setPen(QPen(textColor, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));

        if (state == Qt::Checked)
        {
            const QPoint p1(box.left() + 3, box.center().y());
            const QPoint p2(box.center().x() - 1, box.bottom() - 3);
            const QPoint p3(box.right() - 2, box.top() + 3);
            painter->drawLine(p1, p2);
            painter->drawLine(p2, p3);
        }
        else if (state == Qt::PartiallyChecked)
        {
            painter->drawLine(box.left() + 3, box.center().y(),
                              box.right() - 3, box.center().y());
        }

        painter->restore();
    }
};

// Thin, semi-transparent, hover-to-reveal scrollbars - kept as its own string (shared by both
// QScrollBar instances) rather than inlined per call site. Applied directly to
// horizontalScrollBar()/verticalScrollBar() in the constructor, NOT via setStyleSheet() on the
// tree itself - see that call site's own doc comment for why (shadows the active theme's
// QTreeView::item:selected/:hover rules for this widget otherwise).
// The strip is the wheel-capture hit area too (see eventFilter()), so it is wide enough to hover
// and grab comfortably without slipping onto the tree body, where the wheel zooms the viewport.
static constexpr int kScrollbarThickness = 14;

static QString scrollbarOverlayStyleSheet()
{
    return QStringLiteral(
        "QScrollBar:vertical { background: transparent; width: %1px; margin: 0px; }"
        "QScrollBar::handle:vertical { background: rgba(128,128,128,0); border-radius: %2px; min-height: 32px; }"
        // Lighter fill + a darker outline (not just a higher-alpha mid-gray) so the handle reads
        // against both light and dark viewport backgrounds - a flat mid-gray fill alone stays
        // low-contrast against a dark/near-black scene almost regardless of alpha, since it's
        // blending toward a backdrop that's already close to its own tone.
        "QScrollBar[hovered=\"true\"]::handle:vertical { background: rgba(200,200,200,235); border: 1px solid rgba(40,40,40,190); }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; background: transparent; }"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }"
        "QScrollBar:horizontal { background: transparent; height: %1px; margin: 0px; }"
        "QScrollBar::handle:horizontal { background: rgba(128,128,128,0); border-radius: %2px; min-width: 32px; }"
        // Same light-fill + dark-outline treatment as the vertical handle above, for the same
        // reason - contrast against whatever's locally behind it, not just a translucent
        // mid-gray that only reads well over a light backdrop.
        "QScrollBar[hovered=\"true\"]::handle:horizontal { background: rgba(200,200,200,235); border: 1px solid rgba(40,40,40,190); }"
        "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; background: transparent; }"
        "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: transparent; }")
        .arg(kScrollbarThickness)
        .arg(kScrollbarThickness / 2 - 1);
}

// ---------------------------------------------------------------------------
// SceneTreeWidget
// ---------------------------------------------------------------------------

SceneTreeWidget::SceneTreeWidget(QWidget* parent)
    : QTreeWidget(parent)
{
    _rebuildTimer = new QTimer(this);
    _rebuildTimer->setSingleShot(true);
    connect(_rebuildTimer, &QTimer::timeout,
            this, &SceneTreeWidget::processRebuildBatch);

    setHeaderHidden(true);
    // By default QTreeWidget stretches the last section to fill the viewport,
    // which overrides ResizeToContents and prevents the horizontal scrollbar
    // from ever appearing.  Disable stretch first, then let the column size
    // itself to its content so overflow triggers the scrollbar.
    header()->setStretchLastSection(false);
    header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    // DefaultContextMenu (not CustomContextMenu) so contextMenuEvent() below sees every
    // request first and can hit-test it - see that override's doc comment (header) for why.
    setContextMenuPolicy(Qt::DefaultContextMenu);
    setEditTriggers(QAbstractItemView::DoubleClicked
                  | QAbstractItemView::EditKeyPressed);
    setAnimated(true);
    setRootIsDecorated(true);
    setUniformRowHeights(true);

    // Anything that can change what selectedMeshUuids() returns drops its cache.
    {
        const auto invalidate = [this]() { _selectedMeshCacheValid = false; };
        connect(selectionModel(), &QItemSelectionModel::selectionChanged, this, invalidate);
        connect(model(), &QAbstractItemModel::rowsInserted, this, invalidate);
        connect(model(), &QAbstractItemModel::rowsRemoved, this, invalidate);
        connect(model(), &QAbstractItemModel::rowsMoved, this, invalidate);
        connect(model(), &QAbstractItemModel::modelReset, this, invalidate);
        connect(model(), &QAbstractItemModel::layoutChanged, this, invalidate);
        connect(model(), &QAbstractItemModel::dataChanged, this, invalidate);
    }
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    // Passive hover (mouse moved with no button held) only generates QEvent::MouseMove - and
    // therefore only reaches mouseMoveEvent() below - when the receiving widget has mouse
    // tracking enabled; without it, a plain hover over this tree's background never fired
    // mouseMoveEvent() at all, silently no-op'ing its forward-to-viewport logic. This is
    // independent of the ITEM hover highlight (QEvent::HoverMove, driven by Qt::WA_Hover, which
    // QAbstractItemView already enables unconditionally for :hover styling) - tracking only
    // affects plain mouse-move delivery.
    viewport()->setMouseTracking(true);

    // Thin, semi-transparent, hover-to-reveal scrollbars so a long/wide tree doesn't read as
    // opaque widget chrome sitting on top of the viewer - the handle is invisible (alpha 0)
    // until the mouse enters the scrollbar's own strip (full track width/height, not just the
    // handle itself - see eventFilter()'s Enter/Leave handling below), matching the same
    // "transparent overlay" feel the rest of the tree's background already has. Applied directly
    // to each QScrollBar instance, NOT via setStyleSheet() on the tree itself - the latter would
    // give this widget its own non-empty style sheet, which shadows the active theme's app-level
    // QTreeView::item:selected/:hover rules for THIS widget (Qt merges ancestor stylesheets, but
    // in practice a widget-level sheet reliably wins for its OWN selector resolution even for
    // rules it doesn't repeat - confirmed by this exact regression: selection/hover fill went
    // fully transparent the moment a tree-level stylesheet existed at all). Styling the
    // scrollbars directly can't shadow anything - they're leaf widgets with nothing of their own
    // competing for the same selectors.
    horizontalScrollBar()->setStyleSheet(scrollbarOverlayStyleSheet());
    verticalScrollBar()->setStyleSheet(scrollbarOverlayStyleSheet());
    horizontalScrollBar()->installEventFilter(this);
    verticalScrollBar()->installEventFilter(this);

    // QProxyStyle takes OWNERSHIP of its base style, so wrapping style() directly would hand it
    // the shared application-wide style. Give it a private copy instead, and parent the proxy to
    // this tree so it is destroyed with it rather than outliving it (and its _owner).
    QStyle* baseStyle = QStyleFactory::create(style()->name());
    if (!baseStyle)
        baseStyle = QStyleFactory::create(QStringLiteral("Fusion"));
    auto* plusMinusStyle = new PlusMinusStyle(baseStyle, this);
    plusMinusStyle->setParent(this);
    setStyle(plusMinusStyle);
    // QWidget::style() has no parent-chain fallback (checks only its own extra->style, else
    // QApplication::style() directly - confirmed in Qt6 source) - viewport() is a SEPARATE
    // widget from the outer QTreeWidget the line above set this style on, so without this it
    // silently falls back to the plain app-level style. That mattered here: item painting
    // (QStyledItemDelegate::paint() -> style->drawControl(CE_ItemViewItem, ...)) resolves style
    // via option.widget, which Qt sets to viewport() - so the PE_FrameFocusRect suppression
    // above was structurally unreachable for that call despite matching PE_PanelItemViewRow's
    // own suppression exactly, because THAT one runs via QTreeView::drawRow()'s plain style()
    // call on the outer widget instead. style() (not a fresh PlusMinusStyle) reuses the exact
    // object just constructed above, including the QStyleSheetStyle wrapper setStyle() may have
    // added around it for the active app-level theme - see QWidget::setStyle()'s own handling.
    viewport()->setStyle(style());
    setItemDelegate(new OverlayTreeItemDelegate(this));
    setProperty("detachedOverlayMode", false);
    viewport()->setProperty("detachedOverlayMode", false);

    // --- item changed (check-state or text) ----------------------------------
    connect(this, &QTreeWidget::itemChanged,
            this, &SceneTreeWidget::onItemChanged);

    // --- selection changed ---------------------------------------------------
    connect(this, &QTreeWidget::itemSelectionChanged,
            this, &SceneTreeWidget::onItemSelectionChanged);

    // --- explicit assembly click tracking -------------------------------------
    // See onItemClicked()'s own doc comment for why this (not
    // onItemSelectionChanged()'s added/removed delta) is the signal used to
    // SET _explicitlySelectedAssemblyUuids.
    connect(this, &QTreeWidget::itemClicked,
            this, &SceneTreeWidget::onItemClicked);

    // --- rename detection via delegate close-editor --------------------------
    connect(itemDelegate(), &QAbstractItemDelegate::commitData,
            this, [this](QWidget*) {
                _inRename = true;   // next itemChanged is from the delegate
            });

    connect(itemDelegate(), &QAbstractItemDelegate::closeEditor,
            this, [this](QWidget* editor, QAbstractItemDelegate::EndEditHint hint) {
                _inRename = false;

                // An assembly is editable only while F2 / context-menu Rename has it open.
                if (QTreeWidgetItem* asm_ = _renamingAssembly)
                {
                    _renamingAssembly = nullptr;
                    asm_->setFlags(asm_->flags() & ~Qt::ItemIsEditable);

                    auto* aLe = qobject_cast<QLineEdit*>(editor);
                    const QString oldName = asm_->data(0, PureNameRole).toString();
                    const QString typed = aLe ? aLe->text().trimmed() : QString();
                    const QUuid nodeUuid = asm_->data(0, NodeUuidRole).value<QUuid>();

                    // Put the old text back first; the command applies the accepted one.
                    _updatingTree = true;
                    blockSignals(true);
                    asm_->setText(0, oldName);
                    blockSignals(false);
                    _updatingTree = false;

                    if (!typed.isEmpty() && typed != oldName && hint != QAbstractItemDelegate::RevertModelCache)
                        emit nodeRenamed(nodeUuid, typed);
                    return;
                }

                QTreeWidgetItem* cur = currentItem();
                if (!cur || !cur->data(0, IsLeafRole).toBool()) return;

                auto* le = qobject_cast<QLineEdit*>(editor);
                if (!le) return;

                const QString newName = le->text().trimmed();
                if (newName.isEmpty()) return;

                const QUuid uuid = cur->data(0, MeshUuidRole).value<QUuid>();
                emit meshRenamed(uuid, newName);
            });
}

// ---------------------------------------------------------------------------
// Setters
// ---------------------------------------------------------------------------

void SceneTreeWidget::setSceneGraph(SceneGraph* sg)
{
    if (_sceneGraph)
        disconnect(_sceneGraph, &SceneGraph::structureChanged,
                   this,        &SceneTreeWidget::rebuild);

    _sceneGraph = sg;

    if (_sceneGraph)
        connect(_sceneGraph, &SceneGraph::structureChanged,
                this,        &SceneTreeWidget::rebuild);
}

void SceneTreeWidget::setViewportWidget(ViewportWidget* viewportWidget)
{
    _viewportWidget = viewportWidget;
}

// ---------------------------------------------------------------------------
// Selection
// ---------------------------------------------------------------------------

QList<QUuid> SceneTreeWidget::selectedMeshUuids() const
{
    if (_selectedMeshCacheValid)
        return _selectedMeshCache;

    const QList<QTreeWidgetItem*> selected = allSelectedItems();
    const QSet<QTreeWidgetItem*> selectedSet(selected.cbegin(), selected.cend());

    QList<QUuid> result;
    QSet<QUuid> seen;
    const auto add = [&](const QUuid& uuid)
    {
        if (seen.contains(uuid))
            return;
        seen.insert(uuid);
        result << uuid;
    };

    for (QTreeWidgetItem* item : selected)
    {
        // A selected ancestor already contributes every leaf below it, so
        // walking this item's own subtree again would only repeat work (with a
        // fully selected assembly that made the cost proportional to depth x leaves).
        bool covered = false;
        for (QTreeWidgetItem* p = item->parent(); p; p = p->parent())
        {
            if (selectedSet.contains(p))
            {
                covered = true;
                break;
            }
        }
        if (covered)
            continue;

        if (item->data(0, IsLeafRole).toBool())
        {
            add(item->data(0, MeshUuidRole).value<QUuid>());
        }
        else
        {
            QList<QTreeWidgetItem*> leaves;
            collectLeaves(item, leaves);
            for (QTreeWidgetItem* leaf : leaves)
                add(leaf->data(0, MeshUuidRole).value<QUuid>());
        }
    }

    _selectedMeshCache = result;
    _selectedMeshCacheValid = true;
    return result;
}

bool SceneTreeWidget::hasMeshSelection() const
{
    for (QTreeWidgetItem* item : allSelectedItems())
    {
        if (item->data(0, IsLeafRole).toBool())
            return true;
    }
    return false;
}

int SceneTreeWidget::meshCount() const
{
    return _uuidToLeaf.size();
}

void SceneTreeWidget::setSelectionByIndices(const QSet<int>& indices)
{
    if (!_viewportWidget) return;
    QSet<QUuid> uuids;
    for (int idx : indices)
    {
        QUuid u = _viewportWidget->getUuidByIndex(idx);
        if (!u.isNull()) uuids.insert(u);
    }
    setSelectionByUuids(uuids);
}

void SceneTreeWidget::setSelectionByUuids(const QSet<QUuid>& uuids)
{
    _updatingTree = true;
    blockSignals(true);
    clearSelection();
    QList<QTreeWidgetItem*> leaves;
    leaves.reserve(uuids.size());
    for (const QUuid& uuid : uuids)
    {
        auto it = _uuidToLeaf.find(uuid);
        if (it != _uuidToLeaf.end())
            leaves.append(it.value());
    }
    setItemsSelected(leaves, true);

    refreshSelectionClosureAll();

    blockSignals(false);

    _prevSelection.clear();
    for (QTreeWidgetItem* it : allSelectedItems())
        _prevSelection.insert(it);
    // Bulk selection set by mesh identity, not a deliberate single-assembly
    // click - any resulting assembly selection is a fresh closure, never
    // explicit (see onItemClicked()'s own doc comment).
    _explicitlySelectedAssemblyUuids.clear();

    _updatingTree = false;

	// center the first selected item in the viewport for better visibility
    scrollFirstSelectedToCenter();
}

std::vector<int> SceneTreeWidget::getSelectedIndices() const
{
    std::vector<int> ids;
    if (!_viewportWidget) return ids;
    for (const QUuid& uuid : selectedMeshUuids())
    {
        int idx = _viewportWidget->getIndexByUuid(uuid);
        if (idx >= 0) ids.push_back(idx);
    }
    return ids;
}

QUuid SceneTreeWidget::currentMeshUuid() const
{
    QTreeWidgetItem* cur = currentItem();
    if (!cur || !cur->data(0, IsLeafRole).toBool())
        return QUuid{};
    return cur->data(0, MeshUuidRole).value<QUuid>();
}

void SceneTreeWidget::clearMeshSelection()
{
    _updatingTree = true;
    blockSignals(true);
    clearSelection();
    blockSignals(false);

    _prevSelection.clear();
    for (QTreeWidgetItem* it : allSelectedItems())
        _prevSelection.insert(it);
    _explicitlySelectedAssemblyUuids.clear();

    _updatingTree = false;
}

// ---------------------------------------------------------------------------
// Visibility
// ---------------------------------------------------------------------------

void SceneTreeWidget::setVisibilityByUuids(const QSet<QUuid>& visibleUuids)
{
    _updatingTree = true;
    {
        QList<QTreeWidgetItem*> expandedItems;
        expandedItems.reserve(topLevelItemCount() * 4);
        for (int i = 0; i < topLevelItemCount(); ++i)
            collectExpandedItems(topLevelItem(i), expandedItems);

        const int headerWidth = columnWidth(0);
        const auto previousResizeMode = header()->sectionResizeMode(0);

        // With animation on, every setExpanded() below grabs a pixmap of the viewport: thousands of expanded
        // assemblies in a large model froze the application for minutes (see TreeBatchGuard).
        const bool wasAnimated = isAnimated();
        setAnimated(false);

        setUpdatesEnabled(false);
        viewport()->setUpdatesEnabled(false);
        header()->setSectionResizeMode(0, QHeaderView::Fixed);
        if (headerWidth > 0)
            setColumnWidth(0, headerWidth);

        const QSignalBlocker blocker(this);

        for (auto it = expandedItems.crbegin(); it != expandedItems.crend(); ++it)
            (*it)->setExpanded(false);

        for (auto it = _uuidToLeaf.begin(); it != _uuidToLeaf.end(); ++it)
        {
            Qt::CheckState cs = visibleUuids.contains(it.key())
                                ? Qt::Checked : Qt::Unchecked;
            it.value()->setCheckState(0, cs);
            updateItemIcon(it.value());
        }

        // Update tristate and icons on all assembly nodes bottom-up.
        refreshAllAssemblyStates();

        for (QTreeWidgetItem* item : expandedItems)
            item->setExpanded(true);

        header()->setSectionResizeMode(0, previousResizeMode);
        if (previousResizeMode == QHeaderView::Fixed && headerWidth > 0)
            setColumnWidth(0, headerWidth);

        setAnimated(wasAnimated);
        setUpdatesEnabled(true);
        viewport()->setUpdatesEnabled(true);
        viewport()->update();
    }
    _updatingTree = false;
}

void SceneTreeWidget::setVisibilityDelta(const QSet<QUuid>& changedUuids,
                                         const QSet<QUuid>& visibleUuids)
{
    if (changedUuids.isEmpty())
    {
        setVisibilityByUuids(visibleUuids);
        return;
    }

    _updatingTree = true;
    {
        viewport()->setUpdatesEnabled(false);
        const QSignalBlocker blocker(this);

        QSet<QTreeWidgetItem*> ancestors;
        bool anyChanged = false;

        for (const QUuid& uuid : changedUuids)
        {
            auto it = _uuidToLeaf.find(uuid);
            if (it == _uuidToLeaf.end())
                continue;

            QTreeWidgetItem* leaf = it.value();
            const Qt::CheckState targetState =
                visibleUuids.contains(uuid) ? Qt::Checked : Qt::Unchecked;

            if (leaf->checkState(0) != targetState)
            {
                leaf->setCheckState(0, targetState);
                anyChanged = true;
            }

            updateItemIcon(leaf);
            for (QTreeWidgetItem* parent = leaf->parent(); parent; parent = parent->parent())
                ancestors.insert(parent);
        }

        if (anyChanged && !ancestors.isEmpty())
        {
            QList<QTreeWidgetItem*> orderedAncestors = ancestors.values();
            std::sort(orderedAncestors.begin(), orderedAncestors.end(),
                      [](QTreeWidgetItem* a, QTreeWidgetItem* b) {
                          auto depthOf = [](QTreeWidgetItem* item) {
                              int depth = 0;
                              for (QTreeWidgetItem* p = item; p; p = p->parent())
                                  ++depth;
                              return depth;
                          };
                          return depthOf(a) > depthOf(b);
                      });

            for (QTreeWidgetItem* item : orderedAncestors)
            {
                item->setCheckState(0, aggregateChildCheckState(item));
                updateItemIcon(item);
            }
        }

        viewport()->setUpdatesEnabled(true);
        viewport()->update();
    }
    _updatingTree = false;
}

QSet<QUuid> SceneTreeWidget::getVisibleUuids() const
{
    QSet<QUuid> result;
    for (auto it = _uuidToLeaf.constBegin(); it != _uuidToLeaf.constEnd(); ++it)
    {
        if (it.value()->checkState(0) == Qt::Checked)
            result.insert(it.key());
    }
    return result;
}

std::vector<int> SceneTreeWidget::getVisibleIndices() const
{
    std::vector<int> ids;
    if (!_viewportWidget) return ids;
    for (auto it = _uuidToLeaf.constBegin(); it != _uuidToLeaf.constEnd(); ++it)
    {
        if (it.value()->checkState(0) == Qt::Checked)
        {
            int idx = _viewportWidget->getIndexByUuid(it.key());
            if (idx >= 0) ids.push_back(idx);
        }
    }
    // setDisplayList uses std::set_difference which requires a sorted range
    std::sort(ids.begin(), ids.end());
    return ids;
}

int SceneTreeWidget::visibleMeshCount() const
{
    int count = 0;
    for (auto it = _uuidToLeaf.constBegin(); it != _uuidToLeaf.constEnd(); ++it)
        if (it.value()->checkState(0) == Qt::Checked) ++count;
    return count;
}

// ---------------------------------------------------------------------------
// Filter
// ---------------------------------------------------------------------------

void SceneTreeWidget::filterItems(const QString& filter)
{
    // An empty filter while none is applied (the box was emptied after the filter was already released, for example by a viewport
    // selection that lay outside it) has nothing to undo, and must not clear the selection the way a real "clear filter" does.
    if (filter.isEmpty() && !_filterActive)
        return;
    _filterActive = !filter.isEmpty();

    _updatingTree = true;
    viewport()->setUpdatesEnabled(false);
    {
        const QSignalBlocker blocker(this);
        clearSelection();

        if (filter.isEmpty())
        {
            for (int i = 0; i < topLevelItemCount(); ++i)
                showSubtree(topLevelItem(i));
        }
        else
        {
            const QString lowerFilter = filter.toLower();
            bool anySubstringMatch = false;
            int bestSubstringRank = 0;
            for (int i = 0; i < topLevelItemCount(); ++i)
                applySubstringFilter(topLevelItem(i),
                                     lowerFilter,
                                     false,
                                     anySubstringMatch,
                                     bestSubstringRank);

            if (anySubstringMatch && bestSubstringRank > 0)
            {
                for (int i = 0; i < topLevelItemCount(); ++i)
                    selectMatchesAtRank(topLevelItem(i), lowerFilter, bestSubstringRank);
            }

            if (!anySubstringMatch)
            {
                QTreeWidgetItem* bestItem = nullptr;
                int bestScore = std::numeric_limits<int>::max();

                for (int i = 0; i < topLevelItemCount(); ++i)
                {
                    QTreeWidgetItem* candidate =
                        findBestFuzzyMatch(topLevelItem(i), lowerFilter, bestScore);
                    if (candidate)
                        bestItem = candidate;
                }

                if (bestItem && bestScore <= fuzzyThreshold(lowerFilter))
                {
                    for (QTreeWidgetItem* p = bestItem->parent(); p; p = p->parent())
                    {
                        p->setHidden(false);
                        p->setExpanded(true);
                    }
                    if (bestItem->data(0, IsLeafRole).toBool())
                    {
                        bestItem->setHidden(false);
                    }
                    else
                    {
                        showSubtree(bestItem);
                    }
                    selectSearchMatch(bestItem);
                }
            }
        }
    }

    viewport()->setUpdatesEnabled(true);
    viewport()->update();

    refreshSelectionClosureAll();

    _prevSelection.clear();
    for (QTreeWidgetItem* it : allSelectedItems())
        _prevSelection.insert(it);
    // A search match, not a deliberate click on this specific assembly (see
    // onItemClicked()'s own doc comment).
    _explicitlySelectedAssemblyUuids.clear();

    _updatingTree = false;
    emit selectionUpdated();
}

// ---------------------------------------------------------------------------
// Misc
// ---------------------------------------------------------------------------

QPoint SceneTreeWidget::mapMenuToGlobal(const QPoint& localPos) const
{
    return viewport()->mapToGlobal(localPos);
}

bool SceneTreeWidget::isAssemblyAt(const QPoint& localPos) const
{
    QTreeWidgetItem* item = itemAt(localPos);
    // The placeholder of a part that could not be loaded is not an assembly: it has nothing to operate on.
    return item && !item->data(0, IsLeafRole).toBool() && !item->data(0, IsIssueItemRole).toBool();
}

bool SceneTreeWidget::hasChildrenAt(const QPoint& localPos) const
{
    QTreeWidgetItem* item = itemAt(localPos);
    return item && item->childCount() > 0;
}

void SceneTreeWidget::ensureAssemblySelectionAt(const QPoint& localPos)
{
    QTreeWidgetItem* item = itemAt(localPos);
    if (!item || item->data(0, IsLeafRole).toBool())
        return;

    if (!item->isSelected())
    {
        _updatingTree = true;
        blockSignals(true);
        clearSelection();
        item->setSelected(true);
        setCurrentItem(item);
        blockSignals(false);

        _prevSelection.clear();
        for (QTreeWidgetItem* it : allSelectedItems())
            _prevSelection.insert(it);
        // item is the exact target of the right-click that invoked this (see
        // showContextMenu()) - as deliberate a targeting as a left-click
        // would be, so mark it explicit the same way onItemClicked() does.
        // clearSelection() above already invalidated any other previously-
        // explicit assembly, so this is a full replace, not an add.
        _explicitlySelectedAssemblyUuids.clear();
        _explicitlySelectedAssemblyUuids.insert(item->data(0, NodeUuidRole).value<QUuid>());

        _updatingTree = false;
        emit selectionUpdated();
    }
}

bool SceneTreeWidget::selectNodeByUuid(const QUuid& nodeUuid)
{
    if (nodeUuid.isNull())
        return false;

    QTreeWidgetItem* target = nullptr;
    std::function<void(QTreeWidgetItem*)> find = [&](QTreeWidgetItem* item)
    {
        if (target)
            return;
        if (!item->data(0, IsLeafRole).toBool() && item->data(0, NodeUuidRole).value<QUuid>() == nodeUuid)
        {
            target = item;
            return;
        }
        for (int i = 0; i < item->childCount(); ++i)
            find(item->child(i));
    };
    for (int i = 0; i < topLevelItemCount() && !target; ++i)
        find(topLevelItem(i));

    if (!target)
        return false;

    // Same convention filterItems() uses to land on a fully-consistent
    // selection state deterministically, rather than relying on however
    // many times raw setSelected() calls happen to fire the native
    // itemSelectionChanged signal (that approach regressed in practice -
    // onItemSelectionChanged()'s delta computation against _prevSelection
    // depends on exactly what state _prevSelection was left in by whatever
    // ran just before this, e.g. showContextMenu()'s own signal-blocked
    // highlightSingleItemAt() narrowing - not reliable to build on here).
    // selectSearchMatch() selects target's descendant leaves (and target
    // itself if target IS a leaf); refreshSelectionClosureBottomUp() then
    // marks target (and any of its own ancestors) selected too, since an
    // assembly counts as selected once all its direct children are.
    _updatingTree = true;
    {
        const QSignalBlocker blocker(this);
        clearSelection();
        selectSearchMatch(target);
    }

    refreshSelectionClosureAll();

    // NOT setCurrentItem() here - depending on selection mode/behavior that
    // can itself re-narrow the selection down to just target, silently
    // wiping out the cascade the two calls above just established (this bit
    // exactly once). scrollToItem() alone has no selection side effects.
    scrollToItem(target);

    _prevSelection.clear();
    for (QTreeWidgetItem* it : allSelectedItems())
        _prevSelection.insert(it);
    // target is exactly what the caller (ModelViewer::showContextMenu()'s
    // "Select Parent" action) asked to select, by nodeUuid - as deliberate a
    // targeting as clicking it directly, so mark it explicit the same way
    // onItemClicked() does. clearSelection() above already invalidated any
    // other previously-explicit assembly, so this is a full replace.
    _explicitlySelectedAssemblyUuids.clear();
    _explicitlySelectedAssemblyUuids.insert(target->data(0, NodeUuidRole).value<QUuid>());

    _updatingTree = false;
    emit selectionUpdated();
    return true;
}

void SceneTreeWidget::expandOneLevelAt(const QPoint& localPos)
{
    expandOneLevel(itemAt(localPos));
}

void SceneTreeWidget::expandSubtreeAt(const QPoint& localPos)
{
    expandSubtree(itemAt(localPos));
}

void SceneTreeWidget::collapseAllBelowAt(const QPoint& localPos)
{
    collapseAllBelow(itemAt(localPos));
}

bool SceneTreeWidget::selectionHasHiddenRows() const
{
    for (QTreeWidgetItem* item : allSelectedItems())
    {
        for (QTreeWidgetItem* p = item; p; p = p->parent())
        {
            if (p->isHidden())
                return true;
        }
    }
    return false;
}

void SceneTreeWidget::clearFilterKeepingSelection()
{
    _filterActive = false;
    _updatingTree = true;
    viewport()->setUpdatesEnabled(false);
    for (int i = 0; i < topLevelItemCount(); ++i)
        showSubtree(topLevelItem(i));
    viewport()->setUpdatesEnabled(true);
    viewport()->update();
    _updatingTree = false;
}

void SceneTreeWidget::scrollFirstSelectedToCenter(bool force)
{
    // scrollToItem() expands every ancestor of the item, which undoes Collapse / 1st Level.
    if (!_revealOnSelect && !force)
        return;

    const QList<QTreeWidgetItem*> sel = allSelectedItems();
    if (sel.isEmpty())
        return;

    // Preserve horizontal scroll so the view doesn't "snap" sideways
    QScrollBar* hbar = horizontalScrollBar();
    const int hBefore = hbar ? hbar->value() : 0;

    // This centers the item vertically, but may also "helpfully" center horizontally
    scrollToItem(sel.first(), QAbstractItemView::PositionAtCenter);

    // Restore horizontal position to avoid sideways jump
    if (hbar)
        hbar->setValue(hBefore);
}

void SceneTreeWidget::setDetachedOverlayMode(bool enabled)
{
    if (_detachedOverlayMode == enabled)
        return;

      if (enabled)
      {
          _savedStyleSheet = styleSheet();
          _savedTreePalette = palette();
          _savedViewportPalette = viewport()->palette();
        _savedAutoFillBackground = autoFillBackground();
        _savedViewportAutoFillBackground = viewport()->autoFillBackground();
        _savedFrameShape = frameShape();
        setFrameShape(QFrame::NoFrame);

        QPalette treePalette = _savedTreePalette;
          QColor base = treePalette.color(QPalette::Base);
          QColor alternate = treePalette.color(QPalette::AlternateBase);
          const bool lightText = property("overlayViewerLightText").toBool();
          const QColor textColor = lightText
              ? QColor(255, 255, 255)
              : QColor(0, 0, 0);
          base.setAlpha(0);
          alternate.setAlpha(0);
          treePalette.setColor(QPalette::Base, base);
          treePalette.setColor(QPalette::AlternateBase, alternate);
          treePalette.setColor(QPalette::Text, textColor);
          treePalette.setColor(QPalette::WindowText, textColor);
          treePalette.setColor(QPalette::ButtonText, textColor);
          treePalette.setColor(QPalette::HighlightedText, textColor);

          setPalette(treePalette);
          viewport()->setPalette(treePalette);
          setAutoFillBackground(false);
          viewport()->setAutoFillBackground(false);
          setAttribute(Qt::WA_NoSystemBackground, true);
          viewport()->setAttribute(Qt::WA_NoSystemBackground, true);
          viewport()->setAttribute(Qt::WA_StyledBackground, false);
          // Clearing THIS widget's own stylesheet - not the scrollbars', which keep their
          // scrollbarOverlayStyleSheet() set directly on them in the constructor and are
          // unaffected by anything here (see that call's own doc comment for why it's applied
          // there and not on the tree itself).
          setStyleSheet(QString());
      }
    else
    {
        setStyleSheet(_savedStyleSheet);
        setPalette(_savedTreePalette);
        viewport()->setPalette(_savedViewportPalette);
        setAutoFillBackground(_savedAutoFillBackground);
        viewport()->setAutoFillBackground(_savedViewportAutoFillBackground);
        setAttribute(Qt::WA_NoSystemBackground, false);
        viewport()->setAttribute(Qt::WA_NoSystemBackground, false);
        viewport()->setAttribute(Qt::WA_StyledBackground, false);
        setFrameShape(_savedFrameShape);
    }

      _detachedOverlayMode = enabled;
      setProperty("detachedOverlayMode", enabled);
      viewport()->setProperty("detachedOverlayMode", enabled);
      viewport()->update();
      update();
  }

void SceneTreeWidget::paintEvent(QPaintEvent* event)
{
    if (_detachedOverlayMode)
    {
        QPainter painter(viewport());
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(event->rect(), _detachedOverlayFillColor);
    }

    QTreeWidget::paintEvent(event);
}

// ---------------------------------------------------------------------------
// rebuild
// ---------------------------------------------------------------------------

namespace { unsigned g_rebuildBatchCount = 0; } // batches run by the current tree rebuild, for the import trace

void SceneTreeWidget::rebuild()
{
    if (!_sceneGraph || !_viewportWidget) return;

    g_rebuildBatchCount = 0;
    ImportDiagnostics::checkpoint("tree.rebuild-begin");

    if (_rebuildTimer->isActive())
        _rebuildTimer->stop();

    _pendingBuildTasks.clear();
    _pendingVisibleUuids.clear();
    _pendingSelectedUuids.clear();
    _pendingOldUuids.clear();

    const bool hadItems = !_uuidToLeaf.isEmpty();
    for (auto it = _uuidToLeaf.constBegin(); it != _uuidToLeaf.constEnd(); ++it)
    {
        _pendingOldUuids.insert(it.key());
        if (it.value()->checkState(0) == Qt::Checked)
            _pendingVisibleUuids.insert(it.key());
        if (it.value()->isSelected())
            _pendingSelectedUuids.insert(it.key());
    }

    if (!hadItems)
    {
        const std::vector<int> displayedIds = _viewportWidget->getDisplayedObjectsIds();
        for (int idx : displayedIds)
        {
            QUuid uuid = _viewportWidget->getUuidByIndex(idx);
            if (!uuid.isNull())
                _pendingVisibleUuids.insert(uuid);
        }
    }

    clear();
    _uuidToLeaf.clear();
    _prevSelection.clear();
    // Every QTreeWidgetItem is about to be destroyed and rebuilt - any
    // "explicit click" provenance tracked against the old items' identities
    // is meaningless afterward, even if the same node ends up reselected by
    // finalizeRebuild()'s restore (which only ever re-selects individual
    // leaf UUIDs, so a restored assembly is always a fresh CLOSURE
    // selection, never one this rebuild can legitimately call explicit).
    _explicitlySelectedAssemblyUuids.clear();

    SceneNode* root = _sceneGraph->root();
    if (!root)
        return;

    _updatingTree = true;
    blockSignals(true);
    _rebuildInProgress = true;

    for (SceneNode* fileNode : root->children)
    {
        if (!nodeHasMeshes(fileNode))
            continue;
        enqueueRebuildTasks(nullptr, fileNode, true);
    }

    // Meshes pasted directly onto the invisible root (no owning file/
    // assembly node - e.g. Paste into an empty document) have no parent
    // task to attach to in the batched loop below, so add them as bare
    // top-level leaves directly here. Rare enough (not a bulk-import path)
    // that doing this synchronously, outside the batch budget, is fine.
    for (const QUuid& uuid : root->meshUuids)
        addTopLevelItem(makeMeshLeaf(uuid));

    // Delay the first batch slightly so the fit animation (5 ms timer) can
    // fire a few times before tree population starts competing on the UI thread.
    // Subsequent batches continue at 0 ms in processRebuildBatch().
    _rebuildTimer->start(100);
}

// ---------------------------------------------------------------------------
// Key press
// ---------------------------------------------------------------------------

void SceneTreeWidget::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Space)
    {
        // Toggle visibility of all selected mesh leaves
        QList<QTreeWidgetItem*> sel = allSelectedItems();
        if (!sel.isEmpty())
        {
            _updatingTree = true;
            blockSignals(true);
            for (QTreeWidgetItem* item : sel)
            {
                if (!item->data(0, IsLeafRole).toBool()) continue;
                Qt::CheckState newState =
                    (item->checkState(0) == Qt::Checked) ? Qt::Unchecked : Qt::Checked;
                item->setCheckState(0, newState);
                updateItemIcon(item);
                refreshCheckUpward(item->parent());
            }
            blockSignals(false);
            _updatingTree = false;
            emit meshVisibilityChanged();
        }
    }
    else if (event->key() == Qt::Key_F2 && currentItem())
    {
        beginRename(currentItem());
        event->accept();
    }
    else if ((event->key() == Qt::Key_Home || event->key() == Qt::Key_End)
             && (event->modifiers() & Qt::ControlModifier))
    {
        // Scroll only; the selection is left alone.
        if (QScrollBar* bar = verticalScrollBar())
            bar->setValue(event->key() == Qt::Key_Home ? bar->minimum() : bar->maximum());
        event->accept();
    }
    else
    {
        QTreeWidget::keyPressEvent(event);
    }
}

// ---------------------------------------------------------------------------
// Mouse press — toggle-deselect on re-click
// ---------------------------------------------------------------------------

static bool isDescendantOf(QTreeWidgetItem* root, QTreeWidgetItem* item)
{
    for (QTreeWidgetItem* p = item; p; p = p->parent())
        if (p == root) return true;
    return false;
}

// Explicitly redelivers `event` to _viewportWidget, position-mapped from this widget's local
// coordinates to the viewport's - see mousePressEvent()'s doc comment (header) for why plain
// event->ignore() doesn't reliably reach the viewport from inside a QTreeWidget/
// QAbstractItemView the way it does for wheelEvent(). QCoreApplication::sendEvent() (not a
// direct virtual call) so the viewport's normal public event() dispatch runs, same as any
// genuinely viewport-native event.
void SceneTreeWidget::forwardToViewport(QMouseEvent* event)
{
    if (!_viewportWidget)
        return;

    const QPoint viewportPos = mapTo(_viewportWidget, event->pos());
    QMouseEvent forwarded(event->type(), viewportPos, event->scenePosition(),
                          event->globalPosition(), event->button(), event->buttons(),
                          event->modifiers(), event->source(), event->pointingDevice());
    QApplication::sendEvent(_viewportWidget, &forwarded);
}

bool SceneTreeWidget::isInAncestorIndentationGutter(const QPoint& pos, QTreeWidgetItem* item) const
{
    if (!item)
        return false;
    const QRect contentRect = visualRect(indexFromItem(item, 0));
    return pos.x() < contentRect.left() - indentation();
}

bool SceneTreeWidget::isPastItemContent(const QPoint& pos, QTreeWidgetItem* item) const
{
    if (!item)
        return true;

    const QModelIndex index = indexFromItem(item, 0);
    const QRect contentRect = visualRect(index);

    QStyleOptionViewItem opt;
    initViewItemOption(&opt);
    opt.rect = contentRect;
    const int naturalWidth = itemDelegate()->sizeHint(opt, index).width();

    return pos.x() > contentRect.left() + naturalWidth;
}

// Combines the three "this is the transparent overlay's empty background, not real tree
// content" tests - no item at all, the ancestor indentation gutter, or past an item's own
// rendered content - shared by every pass-through call site (mousePressEvent(),
// mouseMoveEvent()'s passive-hover forward, mouseDoubleClickEvent(), contextMenuEvent()) so
// they can't silently drift apart from each other.
bool SceneTreeWidget::isOnOverlayBackground(const QPoint& pos) const
{
    QTreeWidgetItem* hitItem = itemAt(pos);
    return !hitItem || isInAncestorIndentationGutter(pos, hitItem) || isPastItemContent(pos, hitItem);
}

void SceneTreeWidget::mousePressEvent(QMouseEvent* event)
{
    // No item under the cursor, or the click landed in that item's ANCESTOR indentation
    // gutter (blank connector lines, not its own expand/collapse toggle - see
    // isInAncestorIndentationGutter()'s doc comment) - either way this press landed on the
    // transparent overlay's empty background, where the 3D viewport shows through visually.
    // Forward it (rather than just QTreeWidget's default handling - clearing the selection,
    // starting a rubber-band drag) and keep forwarding mouseMoveEvent()/mouseReleaseEvent()
    // below for the rest of this gesture, so a click-drag (orbit/pan) starting here reaches
    // the viewport too, not just a static click.
    if (isOnOverlayBackground(event->pos()))
    {
        _forwardingClickToViewport = true;
        forwardToViewport(event);
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton &&
        !(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)))
    {
        QTreeWidgetItem* clicked = itemAt(event->pos());
        if (clicked && clicked->isSelected())
        {
            // Allow toggle-off if ALL currently selected items lie within clicked's subtree
            const QList<QTreeWidgetItem*> sel = allSelectedItems();
            bool onlyWithinSubtree = true;
            for (QTreeWidgetItem* s : sel)
            {
                if (!isDescendantOf(clicked, s))
                {
                    onlyWithinSubtree = false;
                    break;
                }
            }

            if (onlyWithinSubtree)
            {
                const Qt::CheckState csBefore = clicked->checkState(0);
                const bool expandedBefore = clicked->isExpanded();

                QTreeWidget::mousePressEvent(event);

                if (clicked->checkState(0) == csBefore &&
                    clicked->isExpanded() == expandedBefore &&
                    clicked->isSelected())
                {
                    clearSelection();
                }
                return;
            }
        }
    }

    QTreeWidget::mousePressEvent(event);
}

void SceneTreeWidget::mouseMoveEvent(QMouseEvent* event)
{
    if (_forwardingClickToViewport)
    {
        forwardToViewport(event);
        event->accept();
        return;
    }

    // Passive hover (no button held) over the same overlay-background territory
    // mousePressEvent()/mouseDoubleClickEvent()/contextMenuEvent() already treat as "the
    // viewer showing through" - relay it too, so mesh hover-highlight preview and the
    // viewport's own cursor updates keep working there exactly as if the tree weren't in the
    // way, not just during an active click-drag gesture. Cheap per move: isOnOverlayBackground()
    // is a couple of rect compares plus (only when over a real, too-short row) one delegate
    // sizeHint() call; the actual hover work this triggers in ViewportWidget (its ray-cast/
    // hit-test) is the SAME cost hovering bare viewport pixels already pays today, not new
    // work - Settings > Rendering's own "Hover Highlight Mode" (Ray-cast Preview/Accurate/
    // Disabled) already governs that cost independent of this relay.
    if (event->buttons() == Qt::NoButton && isOnOverlayBackground(event->pos()))
    {
        forwardToViewport(event);
        event->accept();
        return;
    }

    QTreeWidget::mouseMoveEvent(event);
}

void SceneTreeWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (isOnOverlayBackground(event->pos()))
    {
        forwardToViewport(event);
        event->accept();
        return;
    }

    QTreeWidget::mouseDoubleClickEvent(event);
}

void SceneTreeWidget::mouseReleaseEvent(QMouseEvent* event)
{
    if (_forwardingClickToViewport)
    {
        _forwardingClickToViewport = false;
        forwardToViewport(event);
        event->accept();
        return;
    }

    QTreeWidget::mouseReleaseEvent(event);
}

void SceneTreeWidget::wheelEvent(QWheelEvent* event)
{
    // Ctrl + wheel over the tree body scrolls the tree. A plain wheel is ignored on purpose (it propagates to the
    // viewport behind this overlay and zooms the 3D view - see the header comment), so scrolling the tree needs
    // its own gesture.
    if (event->modifiers() & Qt::ControlModifier)
    {
        // Hand a copy WITHOUT the Ctrl modifier to the scrollbar: QAbstractSlider turns Ctrl (and Shift) into
        // "scroll one whole PAGE per notch", far too coarse for a tree. Delivering it through sendEvent() also
        // runs this class's scrollbar eventFilter(), which swallows the event even at the top/bottom limit so
        // it can never leak on to the viewport as a zoom.
        const QPoint delta = event->angleDelta();
        QScrollBar* bar = (delta.y() != 0 || delta.x() == 0) ? verticalScrollBar() : horizontalScrollBar();
        QWheelEvent plain(event->position(), event->globalPosition(), event->pixelDelta(), event->angleDelta(),
                          event->buttons(), event->modifiers() & ~Qt::ControlModifier, event->phase(),
                          event->inverted(), event->source());
        QCoreApplication::sendEvent(bar, &plain);
        event->accept();
        return;
    }
    event->ignore();
}

// See this override's doc comment in the header for why the scrollbars need their own
// dynamic-property-driven hover state instead of a plain QSS :hover rule.
bool SceneTreeWidget::eventFilter(QObject* watched, QEvent* event)
{
    if ((watched == horizontalScrollBar() || watched == verticalScrollBar()) &&
        event->type() == QEvent::Wheel)
    {
        // Let the scrollbar scroll exactly as it normally would, then swallow the event even
        // when it has nothing left to scroll: QAbstractSlider ignore()s a wheel event it can't
        // act on (already at the min/max), which would relay it to the parent chain and end up
        // zooming the viewport behind this overlay. A direct event() call doesn't re-enter this
        // filter. Wheel over the tree body is untouched - wheelEvent() still ignores it on purpose.
        watched->event(event);
        event->accept();
        return true;
    }

    if ((watched == horizontalScrollBar() || watched == verticalScrollBar()) &&
        (event->type() == QEvent::Enter || event->type() == QEvent::Leave))
    {
        auto* bar = qobject_cast<QWidget*>(watched);
        bar->setProperty("hovered", event->type() == QEvent::Enter);
        // A dynamic property change alone doesn't retrigger stylesheet evaluation - the
        // standard Qt idiom to force it is an unpolish/polish/update cycle.
        bar->style()->unpolish(bar);
        bar->style()->polish(bar);
        bar->update();
    }
    return QTreeWidget::eventFilter(watched, event);
}

namespace
{
	void logSlowTreeEvent(const char* where, QEvent::Type type, qint64 ms)
	{
		// Mouse-move and paint dominate event counts, so only slow ones are written.
		if (ms >= 30)
			ImportDiagnostics::checkpoint(where, static_cast<qint64>(type), static_cast<quint64>(ms));
	}
}

bool SceneTreeWidget::event(QEvent* event)
{
	QElapsedTimer timer;
	timer.start();
	const QEvent::Type type = event->type();
	const bool handled = QTreeWidget::event(event);
	logSlowTreeEvent("tree.slow-event", type, timer.elapsed());
	return handled;
}

bool SceneTreeWidget::viewportEvent(QEvent* event)
{
	QElapsedTimer timer;
	timer.start();
	const QEvent::Type type = event->type();
	const bool handled = QTreeWidget::viewportEvent(event);
	logSlowTreeEvent("tree.slow-viewport-event", type, timer.elapsed());
	return handled;
}

// See this override's doc comment in the header for why DefaultContextMenu policy (routing
// every request through here first) replaces the CustomContextMenu policy the rest of the
// tree's context menu still logically relies on (ModelViewer::showContextMenu(), wired to
// customContextMenuRequested()) - this manually emits that same signal for on-content requests
// so that connection keeps working exactly as before.
void SceneTreeWidget::contextMenuEvent(QContextMenuEvent* event)
{
    if (isOnOverlayBackground(event->pos()))
    {
        if (_viewportWidget)
        {
            // Call ViewportWidget::showContextMenu() directly - a plain function call, not a
            // synthesized event sendEvent()'d through QWidget's event()/policy machinery, nor a
            // manually emitted signal relying on that same machinery on the receiving end. Both
            // of those go through several layers of Qt event/signal dispatch that can silently
            // swallow or misroute the request (e.g. interaction with whatever in-flight mouse
            // gesture state a forwarded right-button press/release already left on the viewport
            // - see mousePressEvent()'s forwarding, which runs for every button, right included).
            // A direct call has none of that: it just builds and shows the menu.
            const QPoint viewportPos = mapTo(_viewportWidget, event->pos());
            _viewportWidget->showContextMenu(viewportPos);
        }
        event->accept();
        return;
    }

    emit customContextMenuRequested(event->pos());
    event->accept();
}

// ---------------------------------------------------------------------------
// Private slots
// ---------------------------------------------------------------------------

void SceneTreeWidget::onItemChanged(QTreeWidgetItem* item, int /*column*/)
{
    // _rebuildInProgress guards against a stale, already-queued
    // processRebuildBatch()/finalizeRebuild() timer event still landing
    // after a NEWER rebuild() call has restarted (rebuild() clears/resets
    // state and calls blockSignals(true) again, but QTimer::stop() cannot
    // retract a timeout event already sitting in the event queue) - without
    // this, that stale event's item construction can fire itemChanged with
    // signals unblocked, and each one cascades into a full scene
    // recalculateVisibleSceneStats()/updateFloorPlane()/fitAll() via
    // meshVisibilityChanged() -> ModelViewer::handleTreeWidgetVisibilityChanged().
    // For a large assembly (1000+ meshes) that turned a single rebuild into
    // a slow one-item-at-a-time cascade of full-scene refits instead of a
    // true infinite loop, but the fix is the same either way: nothing
    // incidental during an in-progress rebuild should react as if the user
    // actually toggled a checkbox.
    if (_updatingTree || _rebuildInProgress || _inRename || !item) return;
    if (item->data(0, IsIssueItemRole).toBool()) return;

    const bool isLeaf = item->data(0, IsLeafRole).toBool();

    if (isLeaf)
    {
        // Leaf check-state changed → update icon, refresh parent tristate.
        // _updatingTree must be set BEFORE updateItemIcon so that the setIcon()
        // call inside it does not re-fire onItemChanged (infinite loop).
        _updatingTree = true;
        blockSignals(true);
        updateItemIcon(item);
        refreshCheckUpward(item->parent());
        blockSignals(false);
        _updatingTree = false;
        emit meshVisibilityChanged();
    }
    else
    {
        // Assembly / file node check-state → propagate to all descendant leaves,
        // then refresh all ancestors' tristate states.
        Qt::CheckState cs = item->checkState(0);
        if (cs == Qt::PartiallyChecked) return;  // partial is set programmatically only

        _updatingTree = true;
        blockSignals(true);
        {
            // blockSignals(true) above only silences this widget's itemChanged, not the model's dataChanged, so each
            // descendant's setCheckState()/setIcon() would still notify the view (a repaint request plus header
            // bookkeeping per call). For a 34 000-part subtree that is the whole cost. Mute the model and repaint once;
            // the same Fixed-header trick setVisibilityByUuids() uses stops ResizeToContents re-measuring meanwhile.
            QElapsedTimer timer;
            timer.start();
            const QSignalBlocker modelBlocker(model());
            const int headerWidth = columnWidth(0);
            const auto previousResizeMode = header()->sectionResizeMode(0);
            setUpdatesEnabled(false);
            header()->setSectionResizeMode(0, QHeaderView::Fixed);
            if (headerWidth > 0)
                setColumnWidth(0, headerWidth);

            propagateCheckDown(item, cs);
            updateItemIcon(item);               // assembly's own icon after propagation
            refreshCheckUpward(item->parent()); // update ancestors

            header()->setSectionResizeMode(0, previousResizeMode);
            if (previousResizeMode == QHeaderView::Fixed && headerWidth > 0)
                setColumnWidth(0, headerWidth);
            setUpdatesEnabled(true);
            viewport()->update();
            ImportDiagnostics::checkpoint("tree.check-propagate-end", -1, static_cast<quint64>(timer.elapsed()));
        }
        blockSignals(false);
        _updatingTree = false;
        emit meshVisibilityChanged();
    }
}

void SceneTreeWidget::onItemSelectionChanged()
{
    // QTreeWidget emits itemSelectionChanged from its own connection to the selection model, which was made before the
    // constructor's invalidate() connection, so this slot runs BEFORE that one. Anything that asked for selectedMeshUuids()
    // since the last change (a status refresh, a panel) has cached the previous selection and left it marked valid, so the
    // handlers below would read the previous selection: the viewport showed the selection one click late.
    _selectedMeshCacheValid = false;

    if (_updatingTree)
        return;

    // Snapshot current selection
    const QList<QTreeWidgetItem*> selList = allSelectedItems();
    QSet<QTreeWidgetItem*> curSel;
    curSel.reserve(selList.size() * 2);
    for (QTreeWidgetItem* it : selList)
        curSel.insert(it);

    // Compute delta vs previous
    QSet<QTreeWidgetItem*> removed = _prevSelection;
    for (QTreeWidgetItem* it : curSel)
        removed.remove(it);

    QSet<QTreeWidgetItem*> added = curSel;
    for (QTreeWidgetItem* it : _prevSelection)
        added.remove(it);

    if (added.isEmpty() && removed.isEmpty())
    {
        emit selectionUpdated();
        return;
    }

    _updatingTree = true;

    auto applySubtreeSelect = [this](QTreeWidgetItem* root, bool select) {
        if (!root) return;

        // Leaf has no subtree, skip propagation
        if (root->data(0, IsLeafRole).toBool())
            return;

        setSubtreeSelected(root, select); // root + descendants in one selection-model call
        };

    // Only the topmost changed items need their subtree applied: a changed item below another
    // changed item is covered by that item's own subtree operation. With a whole assembly
    // previously selected, `removed` holds every assembly in it, and applying each one's subtree
    // separately made the work grow with depth x items.
    const auto topmostOf = [](const QSet<QTreeWidgetItem*>& changed)
    {
        QList<QTreeWidgetItem*> top;
        for (QTreeWidgetItem* it : changed)
        {
            bool covered = false;
            for (QTreeWidgetItem* p = it->parent(); p; p = p->parent())
            {
                if (changed.contains(p))
                {
                    covered = true;
                    break;
                }
            }
            if (!covered)
                top.append(it);
        }
        return top;
    };
    const QList<QTreeWidgetItem*> removedTop = topmostOf(removed);
    const QList<QTreeWidgetItem*> addedTop = topmostOf(added);

    // Key ordering: removed first, then added (prevents the “2-level glitch”)
    for (QTreeWidgetItem* it : removedTop)
        applySubtreeSelect(it, false);

    for (QTreeWidgetItem* it : addedTop)
        applySubtreeSelect(it, true);


    // Collect candidate parents affected by this change. Items inside an applied subtree are
    // already uniform, so only the parents of the topmost items can have become inconsistent.
    QSet<QTreeWidgetItem*> parentsToRefresh;
    parentsToRefresh.reserve((addedTop.size() + removedTop.size()) * 2);

    auto addParentChainStart = [&](QTreeWidgetItem* it) {
        if (!it) return;
        QTreeWidgetItem* p = it->parent();
        if (p) parentsToRefresh.insert(p);
        };

    for (QTreeWidgetItem* it : addedTop)   addParentChainStart(it);
    for (QTreeWidgetItem* it : removedTop) addParentChainStart(it);

    // Enforce: parent selected iff all direct children selected
    for (QTreeWidgetItem* p : parentsToRefresh)
        refreshParentSelectionUpward(p);

    _updatingTree = false;

    // Refresh prev selection snapshot AFTER propagation
    _prevSelection.clear();
    QSet<QUuid> stillSelectedAssemblyUuids;
    for (QTreeWidgetItem* it : allSelectedItems())
    {
        _prevSelection.insert(it);
        if (!it->data(0, IsLeafRole).toBool())
            stillSelectedAssemblyUuids.insert(it->data(0, NodeUuidRole).value<QUuid>());
    }

    // Prune any explicit flag whose node is no longer selected now that
    // propagation (applySubtreeSelect/refreshParentSelectionUpward above)
    // has fully settled - a parent can be auto-deselected (or selected)
    // there as a side effect of a child's own click, entirely outside the
    // raw added/removed delta computed before propagation ran, so pruning
    // against that earlier delta alone would miss it.
    for (auto it = _explicitlySelectedAssemblyUuids.begin(); it != _explicitlySelectedAssemblyUuids.end(); )
    {
        if (!stillSelectedAssemblyUuids.contains(*it))
            it = _explicitlySelectedAssemblyUuids.erase(it);
        else
            ++it;
    }

    // Now notify viewer
    emit selectionUpdated();
}

void SceneTreeWidget::onItemClicked(QTreeWidgetItem* item, int /*column*/)
{
    if (!item || item->data(0, IsLeafRole).toBool())
        return;
    // A click toggles selection, not just adds to it - Ctrl-clicking an
    // already-selected assembly to deselect it still fires this signal, and
    // must clear the flag rather than (re)inserting it; item->isSelected()
    // already reflects the fully-propagated post-click state by the time
    // this fires (itemClicked is emitted from mouseReleaseEvent, after
    // onItemSelectionChanged()'s own press-time propagation/pruning above
    // has already run for the same click).
    const QUuid nodeUuid = item->data(0, NodeUuidRole).value<QUuid>();
    if (item->isSelected())
        _explicitlySelectedAssemblyUuids.insert(nodeUuid);
    else
        _explicitlySelectedAssemblyUuids.remove(nodeUuid);
}


// ---------------------------------------------------------------------------
// Private helpers
// ---------------------------------------------------------------------------

bool SceneTreeWidget::nodeHasMeshes(const SceneNode* node) const
{
    if (!node->meshUuids.isEmpty()) return true;
    // A part that could not be loaded has no meshes but is still shown, with its error.
    if (node->importIssue.isSet()) return true;
    for (const SceneNode* child : node->children)
        if (nodeHasMeshes(child)) return true;
    return false;
}

void SceneTreeWidget::buildSubtree(QTreeWidgetItem* parentItem,
                                   const SceneNode* node)
{
    // Skip nodes whose entire subtree has been emptied (all meshes deleted).
    // The SceneGraph keeps these nodes alive for undo support; we simply
    // omit them from the view.  They reappear when structureChanged() fires
    // after an undo that restores a mesh into them.
    if (!nodeHasMeshes(node)) return;

    // -----------------------------------------------------------------------
    // Leaf optimisation: if this node has NO child SceneNodes it is a pure
    // mesh-holder — creating a 📦 wrapper around its mesh leaves adds no
    // structural information and produces the "every mesh has a placeholder
    // parent" clutter.  Add the mesh leaves directly to the parent instead.
    // -----------------------------------------------------------------------
    if (node->children.isEmpty())
    {
        if (node->meshUuids.isEmpty() && node->importIssue.isSet())
        {
            parentItem->addChild(makeIssueItem(node));
            return;
        }
        for (const QUuid& uuid : node->meshUuids)
        {
            // The node is not shown on its own here, so a warning recorded on it (a body that was built but is incomplete)
            // has to be carried by its mesh leaf, or it would never be visible.
            QTreeWidgetItem* leaf = makeMeshLeaf(uuid);
            applyIssue(leaf, node);
            parentItem->addChild(leaf);
        }
        return;
    }

    // Node has child nodes → create an assembly item to group them.
    QTreeWidgetItem* item = makeAssemblyItem(node);
    parentItem->addChild(item);

    // Direct mesh leaves that sit on this assembly node itself
    for (const QUuid& uuid : node->meshUuids)
        item->addChild(makeMeshLeaf(uuid));

    // Recurse into child nodes (each skips empty subtrees internally)
    for (SceneNode* child : node->children)
        buildSubtree(item, child);

    item->setExpanded(true);
}

void SceneTreeWidget::enqueueRebuildTasks(QTreeWidgetItem* parentItem,
                                          const SceneNode* node,
                                          bool forceItem)
{
    if (!node || !nodeHasMeshes(node))
        return;
    _pendingBuildTasks.push_back({ parentItem, node, forceItem });
}

void SceneTreeWidget::processRebuildBatch()
{
    if (!_rebuildInProgress)
        return;
    if ((++g_rebuildBatchCount % 50) == 0)
        ImportDiagnostics::checkpoint("tree.rebuild-batch", -1, g_rebuildBatchCount, static_cast<quint64>(_pendingBuildTasks.size()));

    // Use a time budget instead of a fixed item count so that large
    // assemblies (with many children / setExpanded) never block the
    // main-thread event loop for longer than ~8 ms.
    QElapsedTimer budget;
    budget.start();

    while (!_pendingBuildTasks.isEmpty() && budget.elapsed() < 8)
    {
        const BuildTask task = _pendingBuildTasks.takeFirst();
        const SceneNode* node = task.node;
        if (!node || !nodeHasMeshes(node))
            continue;

        QTreeWidgetItem* attachParent = task.parentItem;

        if (node->children.isEmpty() && node->meshUuids.isEmpty() && node->importIssue.isSet())
        {
            // A part that could not be loaded: one placeholder item carrying the reason.
            QTreeWidgetItem* issueItem = makeIssueItem(node);
            if (attachParent)
                attachParent->addChild(issueItem);
            else
                addTopLevelItem(issueItem);
            continue;
        }

        if (!task.forceItem && node->children.isEmpty())
        {
            if (!attachParent)
                continue;
            for (const QUuid& uuid : node->meshUuids)
            {
                // Same as buildSubtree(): the node itself is not shown, so its issue goes on the mesh leaf.
                QTreeWidgetItem* leaf = makeMeshLeaf(uuid);
                applyIssue(leaf, node);
                attachParent->addChild(leaf);
            }
            continue;
        }

        QTreeWidgetItem* item = makeAssemblyItem(node);
        if (attachParent)
            attachParent->addChild(item);
        else
            addTopLevelItem(item);

        for (const QUuid& uuid : node->meshUuids)
            item->addChild(makeMeshLeaf(uuid));

        item->setExpanded(true);

        for (SceneNode* child : node->children)
            enqueueRebuildTasks(item, child, false);
    }

    viewport()->update();

    if (_pendingBuildTasks.isEmpty())
        finalizeRebuild();
    else
        _rebuildTimer->start(10);
}

void SceneTreeWidget::finalizeRebuild()
{
    ImportDiagnostics::checkpoint("tree.finalize-begin", -1, g_rebuildBatchCount, static_cast<quint64>(_uuidToLeaf.size()));
    if (_pendingVisibleUuids.isEmpty())
    {
        for (auto it = _uuidToLeaf.constBegin(); it != _uuidToLeaf.constEnd(); ++it)
            _pendingVisibleUuids.insert(it.key());
    }

    for (auto it = _uuidToLeaf.begin(); it != _uuidToLeaf.end(); ++it)
    {
        const bool isNew = !_pendingOldUuids.contains(it.key());
        const bool visible = isNew || _pendingVisibleUuids.contains(it.key());
        it.value()->setCheckState(0, visible ? Qt::Checked : Qt::Unchecked);
        updateItemIcon(it.value());
    }
    ImportDiagnostics::checkpoint("tree.finalize-leaves-end");
    refreshAllAssemblyStates();
    ImportDiagnostics::checkpoint("tree.finalize-assembly-states-end");

    {
        QList<QTreeWidgetItem*> pendingLeaves;
        pendingLeaves.reserve(_pendingSelectedUuids.size());
        for (const QUuid& uuid : std::as_const(_pendingSelectedUuids))
        {
            auto it = _uuidToLeaf.find(uuid);
            if (it != _uuidToLeaf.end())
                pendingLeaves.append(it.value());
        }
        setItemsSelected(pendingLeaves, true);
    }

    refreshSelectionClosureAll();

    ImportDiagnostics::checkpoint("tree.finalize-selection-end");
    _prevSelection.clear();
    for (QTreeWidgetItem* it : allSelectedItems())
        _prevSelection.insert(it);

    _pendingBuildTasks.clear();
    _pendingVisibleUuids.clear();
    _pendingSelectedUuids.clear();
    _pendingOldUuids.clear();

    blockSignals(false);
    _updatingTree = false;
    _rebuildInProgress = false;
    viewport()->update();

	// Center the first selected item for better visibility after a rebuild
    scrollFirstSelectedToCenter();

    // Re-apply cut-mark styling if a Cut is pending.
    applyCutMarkStyling();

    ImportDiagnostics::checkpoint("tree.finalize-end");
    emit rebuildComplete();
}

QTreeWidgetItem* SceneTreeWidget::makeMeshLeaf(const QUuid& uuid)
{
    QString name;
    if (_viewportWidget)
    {
        SceneMesh* mesh = _viewportWidget->getMeshByUuid(uuid);
        if (mesh) name = mesh->getName();
    }
    if (name.isEmpty())
        name = uuid.toString(QUuid::WithoutBraces).left(8);

    auto* item = new QTreeWidgetItem();
    item->setText(0, name);
    item->setIcon(0, treeIcons().meshNormal);
    item->setFlags(item->flags()
                 | Qt::ItemIsUserCheckable
                 | Qt::ItemIsEditable
                 | Qt::ItemIsSelectable);
    item->setCheckState(0, Qt::Checked);
    item->setData(0, MeshUuidRole, uuid);
    item->setData(0, IsLeafRole,   true);
    item->setData(0, PureNameRole, name);

    _uuidToLeaf[uuid] = item;
    return item;
}

QTreeWidgetItem* SceneTreeWidget::makeAssemblyItem(const SceneNode* node)
{
    auto* item = new QTreeWidgetItem();
    item->setText(0, node->name);
    item->setIcon(0, node->isSynthetic ? treeIcons().fileNormal
                                       : treeIcons().assemblyNormal);
      item->setFlags((item->flags()
                    | Qt::ItemIsUserCheckable
                    | Qt::ItemIsSelectable)
                    & ~Qt::ItemIsEditable);
      item->setCheckState(0, Qt::Checked);
      item->setData(0, IsLeafRole,      false);
      item->setData(0, IsSyntheticRole, node->isSynthetic);
      item->setData(0, NodeUuidRole,    node->nodeUuid);
      item->setData(0, PureNameRole,    node->name);
      applyIssue(item, node);
      return item;
}

void SceneTreeWidget::applyIssue(QTreeWidgetItem* item, const SceneNode* node)
{
    if (!item || !node || !node->importIssue.isSet())
        return;
    item->setData(0, IssueSeverityRole, static_cast<int>(node->importIssue.severity));
    const QString label = node->importIssue.severity == ImportIssue::Severity::Error
                              ? tr("Could not be loaded") : tr("Loaded with a warning");
    // Rich text so a long message wraps instead of running off the screen.
    item->setToolTip(0, QStringLiteral("<p><b>%1</b></p><p>%2</p>")
                            .arg(label.toHtmlEscaped(), node->importIssue.message.toHtmlEscaped()));
    updateItemIcon(item);
}

QTreeWidgetItem* SceneTreeWidget::makeIssueItem(const SceneNode* node)
{
    auto* item = new QTreeWidgetItem();
    item->setText(0, node->name);
    // Selectable so its message and properties can be inspected; not checkable (nothing to show or hide) and not editable.
    item->setFlags((item->flags() | Qt::ItemIsSelectable) & ~(Qt::ItemIsUserCheckable | Qt::ItemIsEditable));
    item->setData(0, IsLeafRole,      false);
    item->setData(0, IsIssueItemRole, true);
    item->setData(0, IsSyntheticRole, false);
    item->setData(0, NodeUuidRole,    node->nodeUuid);
    item->setData(0, PureNameRole,    node->name);
    applyIssue(item, node);
    return item;
}

void SceneTreeWidget::propagateCheckDown(QTreeWidgetItem* item,
                                         Qt::CheckState   state)
{
    for (int i = 0; i < item->childCount(); ++i)
    {
        QTreeWidgetItem* child = item->child(i);
        if (child->data(0, IsIssueItemRole).toBool())
            continue;  // Nothing to show or hide.
        child->setCheckState(0, state);
        updateItemIcon(child);
        if (child->childCount() > 0)
            propagateCheckDown(child, state);
    }
}

void SceneTreeWidget::refreshCheckUpward(QTreeWidgetItem* item)
{
    if (!item) return;

    item->setCheckState(0, aggregateChildCheckState(item));
    updateItemIcon(item);
    refreshCheckUpward(item->parent());
}

// Refreshes every assembly node's check-state and icon bottom-up.
// Use this after bulk leaf-state changes where refreshCheckUpward(topLevel)
// only reaches the root, skipping intermediate assembly nodes.
void SceneTreeWidget::refreshAllAssemblyStates()
{
    for (int i = 0; i < topLevelItemCount(); ++i)
        refreshAssemblyBottomUp(topLevelItem(i));
}

void SceneTreeWidget::refreshAssemblyBottomUp(QTreeWidgetItem* item)
{
    if (!item || item->data(0, IsLeafRole).toBool() || item->data(0, IsIssueItemRole).toBool()) return;
    for (int i = 0; i < item->childCount(); ++i)
        refreshAssemblyBottomUp(item->child(i));

    item->setCheckState(0, aggregateChildCheckState(item));
    updateItemIcon(item);
}

Qt::CheckState SceneTreeWidget::aggregateChildCheckState(QTreeWidgetItem* item) const
{
    if (!item || item->childCount() == 0)
        return Qt::Unchecked;

    int checked = 0;
    int unchecked = 0;
    int partial = 0;

    for (int i = 0; i < item->childCount(); ++i)
    {
        if (item->child(i)->data(0, IsIssueItemRole).toBool())
            continue;  // Placeholders of parts that could not be loaded take no part in visibility.
        switch (item->child(i)->checkState(0))
        {
        case Qt::Checked:
            ++checked;
            break;
        case Qt::Unchecked:
            ++unchecked;
            break;
        case Qt::PartiallyChecked:
            ++partial;
            break;
        }
    }

    if (partial > 0)
        return Qt::PartiallyChecked;
    if (checked > 0 && unchecked > 0)
        return Qt::PartiallyChecked;
    if (checked > 0)
        return Qt::Checked;
    return Qt::Unchecked;
}

void SceneTreeWidget::collectLeaves(QTreeWidgetItem*         root,
                                    QList<QTreeWidgetItem*>& out) const
{
    if (!root) return;
    if (root->data(0, IsLeafRole).toBool())
    {
        out.append(root);
        return;
    }
    for (int i = 0; i < root->childCount(); ++i)
        collectLeaves(root->child(i), out);
}

void SceneTreeWidget::collectAllLeaves(QList<QTreeWidgetItem*>& out) const
{
    for (int i = 0; i < topLevelItemCount(); ++i)
        collectLeaves(topLevelItem(i), out);
}

void SceneTreeWidget::collectExpandedItems(QTreeWidgetItem* subtree,
                                           QList<QTreeWidgetItem*>& out) const
{
    if (!subtree)
        return;

    if (subtree->childCount() > 0 && subtree->isExpanded())
        out.append(subtree);

    for (int i = 0; i < subtree->childCount(); ++i)
        collectExpandedItems(subtree->child(i), out);
}

void SceneTreeWidget::collectSubtreeItems(QTreeWidgetItem* root,
    QList<QTreeWidgetItem*>& out) const
{
    if (!root) return;
    out.append(root);
    for (int i = 0; i < root->childCount(); ++i)
        collectSubtreeItems(root->child(i), out);
}

void SceneTreeWidget::updateNodeName(const QUuid& nodeUuid, const QString& name)
{
    QList<QTreeWidgetItem*> stack;
    for (int i = 0; i < topLevelItemCount(); ++i)
        stack.append(topLevelItem(i));
    while (!stack.isEmpty())
    {
        QTreeWidgetItem* it = stack.takeLast();
        if (!it->data(0, IsLeafRole).toBool() && it->data(0, NodeUuidRole).value<QUuid>() == nodeUuid)
        {
            _updatingTree = true;
            blockSignals(true);
            it->setText(0, name);
            it->setData(0, PureNameRole, name);
            blockSignals(false);
            _updatingTree = false;
            return;
        }
        for (int i = 0; i < it->childCount(); ++i)
            if (it->child(i)->childCount() > 0)
                stack.append(it->child(i));
    }
}

void SceneTreeWidget::beginRename(QTreeWidgetItem* item)
{
    if (!item)
        return;
    setCurrentItem(item, 0, QItemSelectionModel::NoUpdate);
    if (!item->data(0, IsLeafRole).toBool())
    {
        _renamingAssembly = item;
        item->setFlags(item->flags() | Qt::ItemIsEditable);
    }
    editItem(item, 0);
    // editItem() refuses (e.g. item not editable / view not editable): don't leave the flag set.
    if (_renamingAssembly && state() != QAbstractItemView::EditingState)
    {
        _renamingAssembly->setFlags(_renamingAssembly->flags() & ~Qt::ItemIsEditable);
        _renamingAssembly = nullptr;
    }
}

void SceneTreeWidget::beginRenameAt(const QPoint& localPos)
{
    beginRename(itemAt(localPos));
}

void SceneTreeWidget::updateMeshName(const QUuid& uuid, const QString& name)
{
    auto it = _uuidToLeaf.find(uuid);
    if (it == _uuidToLeaf.end()) return;

    QTreeWidgetItem* item = it.value();

    // Block signals so the text change doesn't fire itemChanged and
    // trigger the rename or visibility machinery.
    _updatingTree = true;
    blockSignals(true);

    item->setText(0, name);
    item->setData(0, PureNameRole, name);

    blockSignals(false);
    _updatingTree = false;
}

int SceneTreeWidget::levenshteinDistance(const QString& s1,
                                          const QString& s2) const
{
    const int len1 = s1.size(), len2 = s2.size();
    QVector<QVector<int>> d(len1 + 1, QVector<int>(len2 + 1));

    for (int i = 0; i <= len1; ++i) d[i][0] = i;
    for (int j = 0; j <= len2; ++j) d[0][j] = j;

    for (int i = 1; i <= len1; ++i)
        for (int j = 1; j <= len2; ++j)
        {
            int cost = (s1[i - 1] == s2[j - 1]) ? 0 : 1;
            d[i][j] = std::min({d[i-1][j] + 1,
                                d[i][j-1] + 1,
                                d[i-1][j-1] + cost});
        }

    return d[len1][len2];
}

QString SceneTreeWidget::itemSearchText(QTreeWidgetItem* item) const
{
    if (!item) return {};

    if (item->data(0, IsLeafRole).toBool())
        return item->data(0, PureNameRole).toString().toLower();

    return item->text(0).toLower();
}

QString SceneTreeWidget::itemPathSearchText(QTreeWidgetItem* item) const
{
    if (!item) return {};

    QStringList parts;
    for (QTreeWidgetItem* cur = item; cur; cur = cur->parent())
    {
        const QString part = itemSearchText(cur);
        if (!part.isEmpty())
            parts.prepend(part);
    }
    return parts.join(' ');
}

QStringList SceneTreeWidget::searchTerms(const QString& text) const
{
    QString normalized = text;

    // Split common separators and camelCase boundaries into searchable terms.
    normalized.replace(QRegularExpression("([a-z0-9])([A-Z])"), "\\1 \\2");
    normalized = normalized.toLower();
    normalized.replace(QRegularExpression("[^a-z0-9]+"), " ");

    return normalized.split(' ', Qt::SkipEmptyParts);
}

int SceneTreeWidget::textMatchRank(QTreeWidgetItem* item, const QString& lowerFilter) const
{
    if (!item || lowerFilter.isEmpty())
        return 0;

    const QString text = itemSearchText(item);
    const QString pathText = itemPathSearchText(item);
    if (text.isEmpty() && pathText.isEmpty())
        return 0;

    const QStringList queryTerms = searchTerms(lowerFilter);
    const QStringList terms = searchTerms(text);
    const QStringList pathTerms = searchTerms(pathText);
    const int leafBonus = item->data(0, IsLeafRole).toBool() ? 4 : 0;
    if (queryTerms.isEmpty())
        return 0;

    auto allTermsMatch = [](const QStringList& haystackTerms,
                            const QStringList& needles,
                            auto predicate) -> bool
    {
        for (const QString& needle : needles)
        {
            bool found = false;
            for (const QString& hay : haystackTerms)
            {
                if (predicate(hay, needle))
                {
                    found = true;
                    break;
                }
            }
            if (!found)
                return false;
        }
        return true;
    };

    if (text == lowerFilter)
        return 80 + leafBonus;
    if (pathText == lowerFilter)
        return 70 + leafBonus;

    if (allTermsMatch(terms, queryTerms,
                      [](const QString& hay, const QString& needle) { return hay == needle; }))
        return 72 + leafBonus;
    if (allTermsMatch(pathTerms, queryTerms,
                      [](const QString& hay, const QString& needle) { return hay == needle; }))
        return 62 + leafBonus;
    if (allTermsMatch(terms, queryTerms,
                      [](const QString& hay, const QString& needle) { return hay.startsWith(needle); }))
        return 54 + leafBonus;
    if (allTermsMatch(pathTerms, queryTerms,
                      [](const QString& hay, const QString& needle) { return hay.startsWith(needle); }))
        return 44 + leafBonus;
    if (allTermsMatch(terms, queryTerms,
                      [](const QString& hay, const QString& needle) { return hay.contains(needle); }))
        return 36 + leafBonus;
    if (allTermsMatch(pathTerms, queryTerms,
                      [](const QString& hay, const QString& needle) { return hay.contains(needle); }))
        return 26 + leafBonus;

    if (text.contains(lowerFilter))
        return 24 + leafBonus;
    if (pathText.contains(lowerFilter))
        return 14 + leafBonus;

    for (const QString& term : terms)
        if (term.startsWith(lowerFilter))
            return 54 + leafBonus;

    return 0;
}

int SceneTreeWidget::fuzzyThreshold(const QString& lowerFilter) const
{
    const int len = searchTerms(lowerFilter).join("").size();
    if (len <= 2) return 0;
    if (len <= 4) return 1;
    if (len <= 7) return 2;
    if (len <= 11) return 3;
    return 4;
}

void SceneTreeWidget::showSubtree(QTreeWidgetItem* item)
{
    if (!item) return;

    item->setHidden(false);
    item->setExpanded(true);
    for (int i = 0; i < item->childCount(); ++i)
        showSubtree(item->child(i));
}

void SceneTreeWidget::selectSearchMatch(QTreeWidgetItem* item)
{
    if (!item) return;

    if (item->data(0, IsLeafRole).toBool())
    {
        item->setSelected(true);
        return;
    }

    QList<QTreeWidgetItem*> leaves;
    collectLeaves(item, leaves);
    setItemsSelected(leaves, true);
}

bool SceneTreeWidget::applySubstringFilter(QTreeWidgetItem* item,
                                           const QString& lowerFilter,
                                           bool ancestorMatched,
                                           bool& anyMatch,
                                           int& bestRank)
{
    if (!item) return false;

    const int ownRank = textMatchRank(item, lowerFilter);
    const bool ownMatch = ownRank > 0;
    bool descendantMatch = false;

    for (int i = 0; i < item->childCount(); ++i)
    {
        if (applySubstringFilter(item->child(i),
                                 lowerFilter,
                                 ancestorMatched || ownMatch,
                                 anyMatch,
                                 bestRank))
        {
            descendantMatch = true;
        }
    }

    const bool visible = ancestorMatched || ownMatch || descendantMatch;
    item->setHidden(!visible);

    if (!visible)
        return false;

    if (item->childCount() > 0 && (ownMatch || descendantMatch))
        item->setExpanded(true);

    if (ownMatch)
    {
        anyMatch = true;
        bestRank = std::max(bestRank, ownRank);
        if (!item->data(0, IsLeafRole).toBool())
            showSubtree(item);
    }

    return ownMatch || descendantMatch;
}

void SceneTreeWidget::selectMatchesAtRank(QTreeWidgetItem* item,
                                          const QString& lowerFilter,
                                          int bestRank)
{
    if (!item) return;

    if (!item->isHidden() && textMatchRank(item, lowerFilter) == bestRank)
        selectSearchMatch(item);

    for (int i = 0; i < item->childCount(); ++i)
        selectMatchesAtRank(item->child(i), lowerFilter, bestRank);
}

QTreeWidgetItem* SceneTreeWidget::findBestFuzzyMatch(QTreeWidgetItem* item,
                                                     const QString& lowerFilter,
                                                     int& bestScore) const
{
    if (!item) return nullptr;

    QTreeWidgetItem* bestItem = nullptr;
    const QString text = itemSearchText(item);
    const QString pathText = itemPathSearchText(item);
    if (!text.isEmpty() || !pathText.isEmpty())
    {
        int score = std::numeric_limits<int>::max();
        if (!text.isEmpty())
            score = std::min(score, levenshteinDistance(lowerFilter, text));
        if (!pathText.isEmpty())
            score = std::min(score, levenshteinDistance(lowerFilter, pathText));
        for (const QString& term : searchTerms(text))
            score = std::min(score, levenshteinDistance(lowerFilter, term));
        for (const QString& term : searchTerms(pathText))
            score = std::min(score, levenshteinDistance(lowerFilter, term));
        if (score < bestScore)
        {
            bestScore = score;
            bestItem = item;
        }
    }

    for (int i = 0; i < item->childCount(); ++i)
    {
        QTreeWidgetItem* childBest =
            findBestFuzzyMatch(item->child(i), lowerFilter, bestScore);
        if (childBest)
            bestItem = childBest;
    }

    return bestItem;
}

namespace
{
// Programmatic expand/collapse touches many items; with animation on, every call grabs a pixmap
// of the viewport, and with a ResizeToContents header every call re-measures the column. Hold
// both off, and repaint once, for the duration of one batch.
class TreeBatchGuard
{
public:
    explicit TreeBatchGuard(SceneTreeWidget* tree)
        : _tree(tree)
        , _animated(tree->isAnimated())
        , _mode(tree->header()->sectionResizeMode(0))
        , _width(tree->columnWidth(0))
    {
        _tree->setUpdatesEnabled(false);
        _tree->setAnimated(false);
        _tree->header()->setSectionResizeMode(0, QHeaderView::Fixed);
        if (_width > 0)
            _tree->setColumnWidth(0, _width);
    }

    ~TreeBatchGuard()
    {
        _tree->header()->setSectionResizeMode(0, _mode);
        if (_mode == QHeaderView::Fixed && _width > 0)
            _tree->setColumnWidth(0, _width);
        _tree->setAnimated(_animated);
        _tree->setUpdatesEnabled(true);
        _tree->viewport()->update();
    }

private:
    SceneTreeWidget* _tree;
    bool _animated;
    QHeaderView::ResizeMode _mode;
    int _width;
};
} // namespace

void SceneTreeWidget::expandOneLevel(QTreeWidgetItem* item)
{
    if (!item) return;
    TreeBatchGuard guard(this);
    // Toggle: a node already showing exactly its first level collapses into itself.
    if (item->isExpanded())
    {
        bool deeperOpen = false;
        for (int i = 0; i < item->childCount() && !deeperOpen; ++i)
        {
            QTreeWidgetItem* child = item->child(i);
            deeperOpen = child->childCount() > 0 && child->isExpanded();
        }
        if (!deeperOpen)
        {
            item->setExpanded(false);
            return;
        }
    }
    item->setExpanded(true);
    // Collapse every direct child so their subtrees stay hidden.
    // Without this, children that were previously expanded would show their
    // grandchildren too, making "Expand" indistinguishable from "Expand All".
    // Childless leaves have nothing to collapse, and touching each one costs
    // a sibling scan (a node can hold thousands of leaves).
    for (int i = 0; i < item->childCount(); ++i)
    {
        QTreeWidgetItem* child = item->child(i);
        if (child->childCount() > 0)
            child->setExpanded(false);
    }
}

void SceneTreeWidget::expandSubtree(QTreeWidgetItem* item)
{
    if (!item) return;
    TreeBatchGuard guard(this);
    // One call expands the whole subtree with a single deferred layout, instead of
    // re-laying out the visible rows after every item.
    expandRecursively(indexFromItem(item));
}

void SceneTreeWidget::collapseOneLevel(QTreeWidgetItem* item)
{
    // Collapse each direct child so its contents are hidden, but leave
    // 'item' itself expanded — the children stay visible and can be
    // individually re-opened.  Deeper levels are untouched.
    if (!item) return;
    TreeBatchGuard guard(this);
    for (int i = 0; i < item->childCount(); ++i)
    {
        QTreeWidgetItem* child = item->child(i);
        if (child->childCount() > 0)
            collapseItem(child);
    }
    // item stays expanded
}

void SceneTreeWidget::collapseAllBelow(QTreeWidgetItem* item)
{
    // Deep-collapse the whole subtree rooted at 'item'. This matches the
    // context-menu expectation that "Collapse All Children" hides even direct
    // mesh leaves immediately under the clicked assembly node.
    // The batch guard holds off animation and header re-measure; the earlier "does nothing"
    // reports were the selection restore re-expanding the tree, not the guard.
    if (!item) return;
    TreeBatchGuard guard(this);
    collapseSubtreeHelper(item);
}

// Internal recursive helper: collapse 'item' and all its descendants.
void SceneTreeWidget::collapseSubtreeHelper(QTreeWidgetItem* item)
{
    // Childless leaves cannot be expanded; calling setExpanded() on each one
    // cost a view lookup per leaf, which dominated on a 34k-part tree.
    if (!item || item->childCount() == 0) return;
    for (int i = 0; i < item->childCount(); ++i)
        collapseSubtreeHelper(item->child(i));
    // Use setExpanded(false) directly — collapseItem() can silently no-op
    // on items that Qt's view hasn't yet materialised (first invocation).
    item->setExpanded(false);
}

bool SceneTreeWidget::allDirectChildrenSelected(QTreeWidgetItem* parent) const
{
    if (!parent) return false;
    const int n = parent->childCount();
    if (n == 0) return false;

    // Child indexes come from the parent's own index (O(1) each); QTreeWidgetItem::isSelected()
    // would search the sibling list for every child, which is quadratic for a node with
    // thousands of leaves.
    const QModelIndex parentIndex = indexFromItem(parent, 0);
    int considered = 0;
    for (int i = 0; i < n; ++i)
    {
        // Placeholders of parts that could not be loaded do not count towards the selection of their parent.
        if (parent->child(i)->data(0, IsIssueItemRole).toBool())
            continue;
        ++considered;
        if (!selectionModel()->isSelected(model()->index(i, 0, parentIndex)))
            return false;
    }
    return considered > 0;
}


void SceneTreeWidget::refreshParentSelectionUpward(QTreeWidgetItem* startParent)
{
    for (QTreeWidgetItem* p = startParent; p; p = p->parent())
    {
        const bool shouldSelect = allDirectChildrenSelected(p);

        if (p->isSelected() == shouldSelect)
            continue;

        p->setSelected(shouldSelect);
    }
}

QList<QTreeWidgetItem*> SceneTreeWidget::allSelectedItems() const
{
    QList<QTreeWidgetItem*> items;
    if (!selectionModel())
        return items;
    const QModelIndexList indexes = selectionModel()->selectedIndexes();
    items.reserve(indexes.size());
    QSet<QTreeWidgetItem*> seen;
    for (const QModelIndex& index : indexes)
    {
        if (index.column() != 0)
            continue;
        QTreeWidgetItem* item = itemFromIndex(index);
        if (item && !seen.contains(item))
        {
            seen.insert(item);
            items.append(item);
        }
    }
    return items;
}

void SceneTreeWidget::setItemsSelected(const QList<QTreeWidgetItem*>& items, bool select)
{
    if (items.isEmpty())
        return;

    QHash<QTreeWidgetItem*, QSet<QTreeWidgetItem*>> byParent;
    for (QTreeWidgetItem* item : items)
        byParent[item->parent()].insert(item);

    QItemSelection selection;
    for (auto group = byParent.cbegin(); group != byParent.cend(); ++group)
    {
        QTreeWidgetItem* parent = group.key();
        const QModelIndex parentIndex = parent ? indexFromItem(parent, 0) : QModelIndex();
        const int count = parent ? parent->childCount() : topLevelItemCount();

        int runStart = -1;
        for (int row = 0; row <= count; ++row)
        {
            QTreeWidgetItem* child = row == count ? nullptr : (parent ? parent->child(row) : topLevelItem(row));
            const bool inGroup = child && group.value().contains(child);
            if (inGroup && runStart < 0)
            {
                runStart = row;
            }
            else if (!inGroup && runStart >= 0)
            {
                selection.select(model()->index(runStart, 0, parentIndex), model()->index(row - 1, 0, parentIndex));
                runStart = -1;
            }
        }
    }

    selectionModel()->select(selection, (select ? QItemSelectionModel::Select : QItemSelectionModel::Deselect)
                                        | QItemSelectionModel::Rows);
}

void SceneTreeWidget::setSubtreeSelected(QTreeWidgetItem* root, bool select)
{
    if (!root)
        return;

    QItemSelection selection;
    const QModelIndex rootIndex = indexFromItem(root, 0);
    selection.select(rootIndex, rootIndex);

    // Child indexes come from the parent's own index (O(1) each), never from indexFromItem(), which searches the sibling list.
    std::function<void(QTreeWidgetItem*, const QModelIndex&)> addChildren =
        [&](QTreeWidgetItem* item, const QModelIndex& index)
    {
        const int count = item->childCount();
        if (count == 0)
            return;
        selection.select(model()->index(0, 0, index), model()->index(count - 1, 0, index));
        for (int i = 0; i < count; ++i)
        {
            QTreeWidgetItem* child = item->child(i);
            if (child->childCount() > 0)
                addChildren(child, model()->index(i, 0, index));
        }
    };
    addChildren(root, rootIndex);

    selectionModel()->select(selection, (select ? QItemSelectionModel::Select : QItemSelectionModel::Deselect)
                                        | QItemSelectionModel::Rows);
}

void SceneTreeWidget::refreshSelectionClosureAll()
{
    QSet<QTreeWidgetItem*> selected;
    for (QTreeWidgetItem* item : allSelectedItems())
        selected.insert(item);

    QList<QTreeWidgetItem*> toSelect, toDeselect;

    // Post-order, exactly like refreshSelectionClosureBottomUp(): children settle first, then each assembly is selected
    // iff it has children and every one of them is selected. Every child is visited (no short-circuit).
    std::function<bool(QTreeWidgetItem*)> settle = [&](QTreeWidgetItem* item) -> bool
    {
        if (item->data(0, IsLeafRole).toBool())
        {
            for (int i = 0; i < item->childCount(); ++i)
                settle(item->child(i));
            return selected.contains(item);
        }

        bool all = item->childCount() > 0;
        for (int i = 0; i < item->childCount(); ++i)
        {
            if (!settle(item->child(i)))
                all = false;
        }

        const bool current = selected.contains(item);
        if (current != all)
        {
            if (all)
            {
                selected.insert(item);
                toSelect.append(item);
            }
            else
            {
                selected.remove(item);
                toDeselect.append(item);
            }
        }
        return all;
    };

    for (int i = 0; i < topLevelItemCount(); ++i)
        settle(topLevelItem(i));

    setItemsSelected(toDeselect, false);
    setItemsSelected(toSelect, true);
}

void SceneTreeWidget::refreshSelectionClosureBottomUp(QTreeWidgetItem* item)
{
    if (!item) return;

    // Recurse first (post-order)
    for (int i = 0; i < item->childCount(); ++i)
        refreshSelectionClosureBottomUp(item->child(i));

    // Leaves: no upward meaning; assemblies/files: enforce Option A
    if (!item->data(0, IsLeafRole).toBool() && !item->data(0, IsIssueItemRole).toBool())
    {
        const bool shouldSelect = allDirectChildrenSelected(item);
        if (item->isSelected() != shouldSelect)
            item->setSelected(shouldSelect);
    }
}


void SceneTreeWidget::updateItemIcon(QTreeWidgetItem* item)
{
    if (!item) return;
    const int severity = item->data(0, IssueSeverityRole).toInt();
    if (item->data(0, IsIssueItemRole).toBool())
    {
        // Greyed mesh icon: there is nothing to show; the mark says why.
        item->setIcon(0, badgedIcon(treeIcons().meshGrey, severity));
        return;
    }
    const Qt::CheckState cs = item->checkState(0);
    if (item->data(0, IsLeafRole).toBool())
    {
        item->setIcon(0, badgedIcon(cs == Qt::Checked
                      ? treeIcons().meshNormal
                      : treeIcons().meshGrey, severity));
    }
    else
    {
        const bool synthetic = item->data(0, IsSyntheticRole).toBool();
        const bool allHidden = (cs == Qt::Unchecked);
        if (synthetic)
            item->setIcon(0, badgedIcon(allHidden ? treeIcons().fileGrey     : treeIcons().fileNormal, severity));
        else
            item->setIcon(0, badgedIcon(allHidden ? treeIcons().assemblyGrey : treeIcons().assemblyNormal, severity));
    }
}

const SceneNode* SceneTreeWidget::nodeAt(const QPoint& localPos) const
{
    QTreeWidgetItem* item = itemAt(localPos);
    if (!item || item->data(0, IsLeafRole).toBool() || item->data(0, IsIssueItemRole).toBool())
        return nullptr;

    const QUuid nodeUuid = item->data(0, NodeUuidRole).value<QUuid>();
    if (nodeUuid.isNull() || !_sceneGraph)
        return nullptr;

    return _sceneGraph->findNodeByUuid(nodeUuid);
}

void SceneTreeWidget::highlightSingleItemAt(const QPoint& localPos)
{
    QTreeWidgetItem* item = itemAt(localPos);
    if (!item) return;

    QSignalBlocker blocker(this);
    clearSelection();
    item->setSelected(true);
}

QList<const SceneNode*> SceneTreeWidget::selectedAssemblyNodes() const
{
    QList<const SceneNode*> result;
    if (!_sceneGraph)
        return result;

    for (QTreeWidgetItem* item : allSelectedItems())
    {
        if (item->data(0, IsLeafRole).toBool())
            continue;

        const QUuid nodeUuid = item->data(0, NodeUuidRole).value<QUuid>();
        if (nodeUuid.isNull())
            continue;

        if (const SceneNode* node = _sceneGraph->findNodeByUuid(nodeUuid))
            result.append(node);
    }
    return result;
}

QList<const SceneNode*> SceneTreeWidget::explicitlySelectedAssemblyNodes() const
{
    QList<const SceneNode*> result;
    // Nothing was clicked as an assembly (a rubber-band or viewport selection): skip building allSelectedItems(), which on a
    // selection of tens of thousands of leaves took most of a second per call.
    if (_explicitlySelectedAssemblyUuids.isEmpty())
        return result;
    for (const SceneNode* node : selectedAssemblyNodes())
        if (_explicitlySelectedAssemblyUuids.contains(node->nodeUuid))
            result.append(node);
    return result;
}

// ---------------------------------------------------------------------------
// Cut-mark styling
// ---------------------------------------------------------------------------

void SceneTreeWidget::markAsCut(const QSet<QUuid>& meshUuids,
                                const QSet<QUuid>& nodeUuids)
{
    _cutMeshUuids = meshUuids;
    _cutNodeUuids = nodeUuids;
    applyCutMarkStyling();
}

void SceneTreeWidget::clearCutMarks()
{
    _cutMeshUuids.clear();
    _cutNodeUuids.clear();

    // Walk every item and reset the foreground role to the default.
    std::function<void(QTreeWidgetItem*)> resetItem = [&](QTreeWidgetItem* item)
    {
        item->setData(0, Qt::ForegroundRole, QVariant());
        for (int i = 0; i < item->childCount(); ++i)
            resetItem(item->child(i));
    };

    for (int i = 0; i < topLevelItemCount(); ++i)
        resetItem(topLevelItem(i));
}

void SceneTreeWidget::applyCutMarkStyling()
{
    if (_cutMeshUuids.isEmpty() && _cutNodeUuids.isEmpty())
        return;

    // Walk the entire tree.  When a cut-marked assembly is found, apply the
    // style to it and all its descendants (so expanded children look grayed).
    // When a cut-marked mesh leaf is found, style only that leaf.
    std::function<void(QTreeWidgetItem*)> walk = [&](QTreeWidgetItem* item)
    {
        if (item->data(0, IsLeafRole).toBool())
        {
            const QUuid uuid = item->data(0, MeshUuidRole).value<QUuid>();
            if (_cutMeshUuids.contains(uuid))
                applyCutStyleRecursive(item, true);
        }
        else
        {
            const QUuid nodeUuid = item->data(0, NodeUuidRole).value<QUuid>();
            if (_cutNodeUuids.contains(nodeUuid))
            {
                applyCutStyleRecursive(item, true);
                return; // descendants handled by the recursive call
            }
        }
        for (int i = 0; i < item->childCount(); ++i)
            walk(item->child(i));
    };

    for (int i = 0; i < topLevelItemCount(); ++i)
        walk(topLevelItem(i));
}

void SceneTreeWidget::applyCutStyleRecursive(QTreeWidgetItem* item, bool isCut)
{
    if (!item) return;
    static const QBrush kCutBrush(QColor(128, 128, 128));
    if (isCut)
        item->setForeground(0, kCutBrush);
    else
        item->setData(0, Qt::ForegroundRole, QVariant());

    for (int i = 0; i < item->childCount(); ++i)
        applyCutStyleRecursive(item->child(i), isCut);
}

void SceneTreeWidget::setRowPadding(int pixels)
{
    if (auto* delegate = dynamic_cast<OverlayTreeItemDelegate*>(itemDelegate())) {
        delegate->rowPadding = std::max(0, pixels);
        scheduleDelayedItemsLayout();
        viewport()->update();
    }
}
