#pragma once
#include "gui/customwidgets/floatingwidget.h"
#include <QWidget>
#include <QPainter>
#include <QMouseEvent>
#include <QKeyEvent>
#include <algorithm>

enum class CursorAction {
    None,
    SelectionStart,
    DragMove,
    DragLeft,
    DragRight,
    DragTop,
    DragBottom,
    DragTopLeft,
    DragTopRight,
    DragBottomLeft,
    DragBottomRight
};

class CropOverlay : public FloatingWidget
{
    Q_OBJECT
public:
    explicit CropOverlay(FloatingWidgetContainer *parent = nullptr);
    
    void setImageDrawRect(const QRectF& rect);
    void setImageRealSize(const QSize& sz);
    void clearSelection();

signals:
    void selectionChanged(const QRect& rect);
    void escPressed();
    void cropDefault();
    void cropSave();

public slots:
    void hide() override;
    void show() override;
    void onSelectionOutsideChange(const QRect& selection);
    void selectAll();
    void setAspectRatio(const QPointF& ratio);
    void setLockAspectRatio(bool mode);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    // 核心几何数据 (逻辑坐标/图片坐标)
    QRectF imageRect;         // 原图全尺寸 QRect
    QRectF selectionRect;     // 选区在原图上的位置 (浮点精度防止缩放抖动)
    QRectF imageDrawRect;     // 图像在 Widget 上的显示区域 (逻辑像素)
    QRectF selectionDrawRect; // 选区在 Widget 上的显示区域 (逻辑像素)
    QRectF oldSelectionDrawRect; // 用于局部刷新
    
    // 状态与配置
    QPointF moveStartPos;
    QPointF resizeAnchor;
    QPointF aspectRatio{16.0, 9.0};
    qreal cachedRatio = 16.0 / 9.0; // 优化2：缓存比例
    bool lockAspectRatio = false;
    CursorAction cursorAction = CursorAction::None;
    CursorAction lastCursorAction = CursorAction::None; // 上次设置的光标动作，避免重复 setCursor
    // hide() 是否已执行：显式标记而非 isHidden()（isHidden() 仅在显式调用 hide()
    // 时返回 true；祖先隐藏导致不可见时 isHidden() 仍为 false，用它判断状态会漏判，
    // 重新显示时残留旧选区）
    bool mHiddenByHide = false;

    // 绘制资源
    int handleSize = 8;
    QRectF drawHandles[8];   // 绘制手柄（较小）
    QRectF hitHandles[8];    // 命中区域手柄（较大）
    QBrush brushInactiveTint{QColor(0, 0, 0, 160)};
    QBrush brushHandle{QColor(150, 150, 150, 160)};
    QPen selectionOutlinePen{Qt::white, 1.0};

    // 私有辅助工具
    [[nodiscard]] bool hasSelection() const;
    [[nodiscard]] CursorAction hoverTarget(const QPointF& pos) const;
    void updateSelectionDrawRect();
    void updateHandlePositions();
    void setCursorByAction(CursorAction action);
    void setResizeAnchorByAction(CursorAction action);
    void resizeSelection(const QPointF& delta);
    void applyAspectRatio();                              // 将现有选区调整为锁定比例
    QPointF adjustPointForAspectRatio(const QPointF& anchor, const QPointF& point, qreal ratio) const; // 新选区时调整鼠标点
    
    // 坐标映射
    [[nodiscard]] QPointF mapToImage(const QPointF& widgetPos) const;
    // 原图像素 -> Widget 逻辑像素的 x/y 比例（由 imageRect / imageDrawRect 推导）
    // 几何尚未就绪时返回空 QSizeF
    [[nodiscard]] QSizeF imageToDrawScale() const;
    void recalculateGeometry() override;
    
    // 辅助函数
    bool fuzzyCompareRect(const QRectF& a, const QRectF& b) const;
    // ⭐ resizeSelection 拆分：每 helper 单一职责，顶层只留一次提交
    void applyDelta(QRectF &rect, const QPointF &delta) const;
    void enforceAspectRatio(QRectF &rect, const QPointF &delta) const;
    void constrainWidthBased(QRectF &bounded, const QRectF &requested) const;
    void constrainHeightBased(QRectF &bounded, const QRectF &requested) const;
    void commitSelection(const QRectF &rect);
};
