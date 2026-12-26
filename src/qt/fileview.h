/* TuxFS - the files of a folder as icons or as a list with details.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef TUXFS_QT_FILEVIEW_H
#define TUXFS_QT_FILEVIEW_H

#include "ui.h"

/* The files that app/folder.c has, in the order the settings demand. */
class FileModel : public QAbstractListModel {
public:
    explicit FileModel(GListModel *files);
    ~FileModel() override;
    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &i, int role) const override;
    Qt::ItemFlags flags(const QModelIndex &i) const override;
    TfFile *at(int row) const { return files[row]; }
    int rowOf(const TfFile *f) const;           /* -1: it is not there */
    int rowOf(const char *path) const;
    void sortAnew();
    bool isChanging() const { return changing; }        /* app/folder.c tells when it is done */
private:
    static void itemsChanged(GListModel *, guint pos, guint removed, guint added, gpointer);
    void change(int pos, int removed, int added);
    void drop(const QSet<TfFile *> &which);
    void insert(QList<TfFile *> which);
    GListModel      *source;
    gulong           handler;
    QList<TfFile *>  same;                      /* as they are there; references */
    QList<TfFile *>  files;                     /* sorted */
    bool             changing = false;
};

/* All files have the same size here, so where one is can be calculated. That is all it takes
 * to show a folder with ten thousands of them without any delay. It is a QListView only for
 * the sake of screen readers, and draws and measures everything by itself. */
class FileView : public QListView {
public:
    FileView(FolderPage *page, FileModel *model);
    ~FileView() override;
    void relayout();                            /* after a change of the settings */
    void toStart();                             /* the keyboard goes there, selecting nothing */
    void setWide(bool wide) { two_lines = wide; }   /* search results tell their folder */
    int  selectedCount() const;
    QList<int> selectedRows() const;            /* in the order shown */
    void clearRows() { selectionModel()->clearSelection(); }
    void fileChanged(TfFile *f);                /* one that can be seen */

    QRect visualRect(const QModelIndex &i) const override;
    QModelIndex indexAt(const QPoint &at) const override;
    void scrollTo(const QModelIndex &i, ScrollHint hint = EnsureVisible) override;
    void doItemsLayout() override;
    void reset() override;
protected:
    QModelIndex moveCursor(CursorAction action, Qt::KeyboardModifiers) override;
    int horizontalOffset() const override { return 0; }
    int verticalOffset() const override { return verticalScrollBar()->value(); }
    bool isIndexHidden(const QModelIndex &) const override { return false; }
    void setSelection(const QRect &r, QItemSelectionModel::SelectionFlags how) override;
    QRegion visualRegionForSelection(const QItemSelection &selection) const override;
    void selectionChanged(const QItemSelection &on, const QItemSelection &off) override;
    void currentChanged(const QModelIndex &now, const QModelIndex &before) override;
    void updateGeometries() override;
    void scrollContentsBy(int dx, int dy) override;
    void paintEvent(QPaintEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;
    void hideEvent(QHideEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void mouseDoubleClickEvent(QMouseEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;
    bool viewportEvent(QEvent *e) override;
    void startDrag(Qt::DropActions) override;
    void dragEnterEvent(QDragEnterEvent *e) override;
    void dragMoveEvent(QDragMoveEvent *e) override;
    void dragLeaveEvent(QDragLeaveEvent *) override;
    void dropEvent(QDropEvent *e) override;
private:
    struct Name {                               /* as it is drawn */
        QStringList lines;
        int width;
    };
    struct Shown {
        gulong  handler;
        QPixmap picture;
    };
    int   count() const { return model->rowCount(); }
    int   rowAt(const QPoint &at) const;        /* of the cell; -1: none */
    QRect cell(int row) const;
    QRect inside(int row) const;                /* what can be taken hold of */
    Name  layOut(const TfFile *f) const;
    QString below(const TfFile *f) const;
    void  measure();
    void  seen(TfFile *f);
    void  forget(TfFile *f);
    void  tidy();
    void  dropMark(int row, bool all);
    const char *dropPlace(const QPoint &at, int *row) const;
    struct Look { QColor text, dim; };
    void  drawFile(QPainter *p, int row);
    void  drawInGrid(QPainter *p, TfFile *f, const QRect &r, const Look &look);
    void  drawInRow(QPainter *p, TfFile *f, const QRect &r, const Look &look);
    void  drawIcon(QPainter *p, TfFile *f, const QRect &r);
    void  headerClicked(int section, Qt::SortOrder order);
    FolderPage  *page;
    FileModel   *model;
    QHeaderView *header;
    QHash<TfFile *, Shown> shown;               /* those that can be seen; references */
    QTimer       tidy_timer;
    QSize        size;                          /* of a cell */
    int          columns = 1, icon = 16;
    bool         grid = false, two_lines = false, measuring = false;
    QPoint       pointer = {-1, -1}, press;     /* the latter in the contents */
    QRect        band;                          /* likewise */
    bool         modified_click = false, clicking = false;
    bool         marked = false;                /* the current file, for everybody to see */
    QPersistentModelIndex middle;
    int          drop_row = -1, wheel = 0;
    bool         drop_all = false;
};

#endif
