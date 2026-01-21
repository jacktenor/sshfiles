#pragma once

#include <QTreeWidget>

class QDragEnterEvent;
class QDragMoveEvent;
class QDropEvent;

// A QTreeWidget that supports dragging selected items out and
// accepting drops from the other tree.
// It communicates drops via a signal so MainWindow can decide
// whether to upload or download.
class FileTreeWidget : public QTreeWidget {
    Q_OBJECT
public:
    enum class Side { Local, Remote };

    explicit FileTreeWidget(Side side, QWidget *parent = nullptr);

    Side side() const { return m_side; }
    void setSide(Side side) { m_side = side; }

signals:
    // targetDir is always a directory path.
    void filesDropped(FileTreeWidget::Side sourceSide,
                      const QStringList &sourcePaths,
                      const QString &targetDir);

protected:
    void startDrag(Qt::DropActions supportedActions) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    Side m_side;
};
