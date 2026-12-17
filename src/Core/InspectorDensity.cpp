#include "InspectorDensity.h"

#include <QBoxLayout>
#include <QComboBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFontMetrics>
#include <QGroupBox>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPointer>
#include <QSettings>
#include <QSpinBox>

namespace
{
constexpr int kFieldHeight = 24;   // Web: --ux-editor-field-height
constexpr int kNumericWidth = 140; // Web: numeric fields bounded at 140 px

class SectionToggle : public QObject
{
public:
    SectionToggle(QGroupBox* box, bool openByDefault)
        : QObject(box), _box(box), _baseTitle(box->title())
    {
        setObjectName(QStringLiteral("inspectorSectionToggle"));
        const QSettings settings;
        _open = settings.value(key(), openByDefault).toBool();
        box->installEventFilter(this);
    }

    void setEnabled(bool enabled)
    {
        _enabled = enabled;
        _box->setTitle(_baseTitle);
        if (enabled) {
            apply();
        } else {
            show(true);
        }
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (_enabled && watched == _box && event->type() == QEvent::MouseButtonRelease) {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton && mouse->position().y() <= titleHeight()) {
                _open = !_open;
                QSettings().setValue(key(), _open);
                apply();
                return true;
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QString key() const { return QStringLiteral("UI/inspectorSections/") + _box->objectName(); }
    int titleHeight() const { return QFontMetrics(_box->font()).height() + 10; }

    void apply()
    {
        _box->setTitle(QString(_open ? QChar(0x25BE) : QChar(0x25B8)) + QLatin1Char(' ') + _baseTitle);
        show(_open);
    }

    // Hides or restores the box's direct children; what was hidden before collapsing stays hidden afterwards.
    void show(bool visible)
    {
        if (!visible) {
            if (!_hidden.isEmpty()) return;
            const auto children = _box->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly);
            for (QWidget* child : children)
                if (!child->isHidden()) {
                    _hidden.append(child);
                    child->hide();
                }
            _box->setMaximumHeight(titleHeight() + 4);
        } else {
            for (const QPointer<QWidget>& child : std::as_const(_hidden))
                if (child) child->show();
            _hidden.clear();
            _box->setMaximumHeight(QWIDGETSIZE_MAX);
        }
    }

    QGroupBox* _box;
    QString _baseTitle;
    bool _open = true;
    bool _enabled = false;
    QList<QPointer<QWidget>> _hidden;
};
}

namespace InspectorDensity
{
void makeCollapsible(QGroupBox* box, bool openByDefault)
{
    if (!box || box->findChild<QObject*>(QStringLiteral("inspectorSectionToggle"), Qt::FindDirectChildrenOnly)) return;
    new SectionToggle(box, openByDefault);
}

void setCollapsingEnabled(QGroupBox* box, bool enabled)
{
    if (!box) return;
    if (QObject* toggle = box->findChild<QObject*>(QStringLiteral("inspectorSectionToggle"), Qt::FindDirectChildrenOnly))
        static_cast<SectionToggle*>(toggle)->setEnabled(enabled);
}

void setCompactFields(QWidget* root, bool compact)
{
    if (!root) return;
    const auto restyle = [compact](QWidget* field, bool numeric) {
        if (compact) {
            if (!field->property("densityOriginal").isValid())
                field->setProperty("densityOriginal", QSize(field->maximumWidth(), field->minimumHeight()));
            field->setMinimumHeight(kFieldHeight);
            if (numeric) field->setMaximumWidth(kNumericWidth);
        } else if (field->property("densityOriginal").isValid()) {
            const QSize original = field->property("densityOriginal").toSize();
            field->setMaximumWidth(original.width());
            field->setMinimumHeight(original.height());
            field->setProperty("densityOriginal", QVariant());
        }
    };
    // Tighter gaps between rows and controls; the original spacing is kept on the layout so Classic restores it.
    for (QLayout* layout : root->findChildren<QLayout*>()) {
        if (auto* form = qobject_cast<QFormLayout*>(layout)) {
            if (compact) {
                if (!form->property("densitySpacing").isValid())
                    form->setProperty("densitySpacing", QSize(form->horizontalSpacing(), form->verticalSpacing()));
                form->setVerticalSpacing(4);   // Web: 28 px rows of 24 px fields
                form->setHorizontalSpacing(6);  // Web: .prow gap 6 px
            } else if (form->property("densitySpacing").isValid()) {
                const QSize original = form->property("densitySpacing").toSize();
                form->setHorizontalSpacing(original.width());
                form->setVerticalSpacing(original.height());
                form->setProperty("densitySpacing", QVariant());
            }
        } else if (qobject_cast<QBoxLayout*>(layout) || qobject_cast<QGridLayout*>(layout)) {
            if (compact) {
                if (!layout->property("densitySpacing").isValid()) layout->setProperty("densitySpacing", layout->spacing());
                layout->setSpacing(6); // Web: gap 6 px
            } else if (layout->property("densitySpacing").isValid()) {
                layout->setSpacing(layout->property("densitySpacing").toInt());
                layout->setProperty("densitySpacing", QVariant());
            }
        }
    }
    for (auto* field : root->findChildren<QDoubleSpinBox*>()) restyle(field, true);
    for (auto* field : root->findChildren<QSpinBox*>()) restyle(field, true);
    for (auto* field : root->findChildren<QComboBox*>()) restyle(field, false);
    for (auto* field : root->findChildren<QLineEdit*>()) restyle(field, false);
}
}
