#include "filetreewidget.h"

#include <QDrag>
#include <QMimeData>
#include <QDropEvent>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFileInfo>

static const char *kMimeType = "application/x-sshfiles-items";

FileTreeWidget::FileTreeWidget(FileTreeWidget::Side side, QWidget *parent)
    : QTreeWidget(parent), m_side(side)
{
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setDragEnabled(true);
    setAcceptDrops(true);
    setDropIndicatorShown(true);
    setDragDropMode(QAbstractItemView::DragDrop);
    viewport()->setAcceptDrops(true);
}

void FileTreeWidget::startDrag(Qt::DropActions supportedActions)
{
    const auto items = selectedItems();
    if (items.isEmpty()) return;

    QJsonArray paths;
    for (QTreeWidgetItem *it : items) {
        const QString path = it->data(0, Qt::UserRole).toString();
        const bool isDir = it->data(0, Qt::UserRole + 1).toBool();
        if (path.isEmpty()) continue;
        if (it->text(0) == "..") continue; // never drag the up-item

        QJsonObject o;
        o["path"] = path;
        o["isDir"] = isDir;
        paths.append(o);
    }

    if (paths.isEmpty()) return;

    QJsonObject root;
    root["side"] = (m_side == Side::Local ? "local" : "remote");
    root["items"] = paths;

    auto *mime = new QMimeData;
    mime->setData(kMimeType, QJsonDocument(root).toJson(QJsonDocument::Compact));

    // Also set a simple text payload for debugging / copy-paste.
    QStringList plain;
    for (const auto &v : paths) plain << v.toObject().value("path").toString();
    mime->setText(plain.join("\n"));

    auto *drag = new QDrag(this);
    drag->setMimeData(mime);
    drag->exec(supportedActions, Qt::CopyAction);
}

void FileTreeWidget::dragEnterEvent(QDragEnterEvent *event)
{
    if (event->mimeData()->hasFormat(kMimeType)) {
        event->acceptProposedAction();
        return;
    }
    QTreeWidget::dragEnterEvent(event);
}

void FileTreeWidget::dragMoveEvent(QDragMoveEvent *event)
{
    if (event->mimeData()->hasFormat(kMimeType)) {
        event->acceptProposedAction();
        return;
    }
    QTreeWidget::dragMoveEvent(event);
}

void FileTreeWidget::dropEvent(QDropEvent *event)
{
    if (!event->mimeData()->hasFormat(kMimeType)) {
        QTreeWidget::dropEvent(event);
        return;
    }

    const QJsonDocument doc = QJsonDocument::fromJson(event->mimeData()->data(kMimeType));
    const QJsonObject root = doc.object();
    const QString sideStr = root.value("side").toString();
    const Side sourceSide = (sideStr == "remote") ? Side::Remote : Side::Local;

    QStringList sourcePaths;
    const QJsonArray items = root.value("items").toArray();
    for (const auto &v : items) {
        const QString p = v.toObject().value("path").toString();
        if (!p.isEmpty()) sourcePaths << p;
    }
    if (sourcePaths.isEmpty()) {
        event->ignore();
        return;
    }

    // Determine drop target directory.
    QString targetDir;
    if (QTreeWidgetItem *targetItem = itemAt(event->position().toPoint())) {
        const QString targetPath = targetItem->data(0, Qt::UserRole).toString();
        const bool targetIsDir = targetItem->data(0, Qt::UserRole + 1).toBool();

        if (targetItem->text(0) == "..") {
            targetDir = property("currentDir").toString();
        } else if (targetIsDir) {
            targetDir = targetPath;
        } else {
            // Dropped onto a file: use its parent directory.
            targetDir = QFileInfo(targetPath).absolutePath();
        }
    } else {
        // Dropped onto empty area: use whatever MainWindow last set.
        targetDir = property("currentDir").toString();
    }

    if (targetDir.isEmpty()) {
        event->ignore();
        return;
    }

    emit filesDropped(sourceSide, sourcePaths, targetDir);
    event->acceptProposedAction();
}
