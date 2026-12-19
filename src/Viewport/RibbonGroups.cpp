#include "RibbonGroups.h"
#include "LanguageManager.h"
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QList>
#include <QVBoxLayout>
#include <QWidget>

namespace RibbonGroups
{
void apply(QHBoxLayout* layout, const std::function<QStringList()>& captionsFn)
{
    const QStringList captions = captionsFn();
    if (!layout || !layout->parentWidget())
        return;
    QWidget* parent = layout->parentWidget();
    QList<QLayoutItem*> items;
    while (QLayoutItem* item = layout->takeAt(0))
        items.append(item);

    const auto isDivider = [](QLayoutItem* item) {
        auto* frame = item->widget() ? qobject_cast<QFrame*>(item->widget()) : nullptr;
        return frame && frame->frameShape() == QFrame::VLine;
    };

    QList<QWidget*> run;
    int group = 0;
    const auto flush = [&]() {
        if (run.isEmpty())
            return;
        if (group < captions.size() && !captions.at(group).isEmpty()) {
            auto* wrapper = new QWidget(parent);
            wrapper->setObjectName(QStringLiteral("ribbonGroup"));
            auto* column = new QVBoxLayout(wrapper);
            column->setContentsMargins(0, 0, 0, 0);
            column->setSpacing(0);
            auto* buttons = new QHBoxLayout;
            buttons->setContentsMargins(0, 0, 0, 0);
            buttons->setSpacing(layout->spacing());
            for (QWidget* widget : run) {
                const bool hidden = widget->isHidden();
                widget->setParent(wrapper);
                if (!hidden)
                    widget->show();
                buttons->addWidget(widget);
            }
            column->addLayout(buttons, 1);
            auto* caption = new QLabel(captions.at(group), wrapper);
            caption->setObjectName(QStringLiteral("ribbonCaption"));
            caption->setAlignment(Qt::AlignHCenter | Qt::AlignVCenter);
            caption->setTextFormat(Qt::PlainText);
            caption->setStyleSheet(QStringLiteral("QLabel#ribbonCaption { background: transparent; color: palette(window-text); font-size: 11px; font-weight: 500; padding: 0 0 1px 0; }"));
            column->addWidget(caption);
            QObject::connect(&LanguageManager::instance(), &LanguageManager::languageChanged, caption,
                [caption, captionsFn, index = group]() { caption->setText(captionsFn().value(index)); });
            layout->addWidget(wrapper);
        }
        else {
            for (QWidget* widget : run)
                layout->addWidget(widget);
        }
        ++group;
        run.clear();
    };

    for (QLayoutItem* item : items) {
        if (isDivider(item)) {
            flush();
            layout->addItem(item);          // the divider stays between the groups
        }
        else if (item->widget()) {
            run.append(item->widget());
            delete item;                    // the widget moves into its group, only the layout item goes
        }
        else {
            flush();
            layout->addItem(item);          // a stretch or spacer ends a group
        }
    }
    flush();
}
}
