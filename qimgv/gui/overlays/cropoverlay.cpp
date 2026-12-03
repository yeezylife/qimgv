#include "cropoverlay.h"
#include <QtMath>
#include <QRegion>

CropOverlay::CropOverlay(FloatingWidgetContainer *parent) 
    : FloatingWidget(parent)
{
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    // QPainter 使用逻辑坐标；手柄尺寸同样按逻辑像素定义。
    // 这里不能再乘 dpr，否则高 DPI 下手柄会被放大 dpr 倍。
    handleSize = 8;

    if(parent) setContainerSize(parent->size());
    CropOverlay::hide();
}

void CropOverlay::setImageRealSize(const QSize& sz) {
    imageRect = QRectF(QPointF(0, 0), QSizeF(sz));
    clearSelection();
}

void CropOverlay::setImageDrawRect(const QRectF& rect) {
    if (imageDrawRect == rect)
        return;
    imageDrawRect = rect;
    updateSelectionDrawRect();
    // 遮罩范围随 imageDrawRect 变化；updateSelectionDrawRect() 只刷新选区，
    // 无选区时必须在这里重绘整个 overlay，否则会残留旧尺寸的遮罩。
    update();
}

void CropOverlay::clearSelection() {
    if (hasSelection()) {
        // 记录旧区域用于局部刷新
        QRectF oldDrawRect = selectionDrawRect;
        selectionRect = QRectF();
        selectionDrawRect = QRectF();
        updateHandlePositions();
        update(); // 因为整个区域都要刷新，直接全刷新
        emit selectionChanged(QRect());
    }
}

bool CropOverlay::hasSelection() const {
    return selectionRect.isValid() && !selectionRect.isNull();
}

void CropOverlay::selectAll() {
    selectionRect = imageRect;
    updateSelectionDrawRect();
    update();
    emit selectionChanged(selectionRect.toRect());
}

void CropOverlay::setLockAspectRatio(bool mode) {
    lockAspectRatio = mode;
    if (lockAspectRatio && hasSelection()) {
        applyAspectRatio();
    }
}

void CropOverlay::setAspectRatio(const QPointF& ratio) {
    if (qFuzzyIsNull(ratio.x()) || qFuzzyIsNull(ratio.y())) return;
    aspectRatio = ratio;
    cachedRatio = aspectRatio.x() / aspectRatio.y(); // 优化2：缓存比例
    setLockAspectRatio(true);
    if (hasSelection()) {
        applyAspectRatio();
    }
}

void CropOverlay::show() {
    // 重新显示时复位隐藏标记，保证下次 hide() 仍会清理选区
    mHiddenByHide = false;
    FloatingWidget::show();
}

void CropOverlay::hide() {
    if(mHiddenByHide) return;   // 已隐藏则跳过，避免重复清空选区/重绘
    mHiddenByHide = true;
    clearSelection();
    FloatingWidget::hide();
}

//------------------------------------------------------------------------------
// 渲染
//------------------------------------------------------------------------------
void CropOverlay::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, false);

    // imageDrawRect 是绘制用的浮点矩形，遮罩按整数像素填充必须向外取整
    // （floor 左上 / ceil 右下）；否则小数边界处会漏出未覆盖的细条，
    // 竖图适配高度时左侧最常见。
    const QRect maskRect = imageDrawRect.toAlignedRect();

    if (!hasSelection()) {
        p.fillRect(maskRect, brushInactiveTint);
        return;
    }

    // 优化5：使用QRegion合并填充外部区域
    QRegion outside(maskRect);
    // 内部挖空用四舍五入（toRect），而不是和外侧一样向外取整：
    // 向外取整会在选区外侧留下 1px 未遮罩的亮边。Qt 6 的 toRect()
    // 对 topLeft 的误差 <= 0.5px，对宽高/右下的误差 <= 0.75px；
    // 大部分偏差落在 1px 描边之下，极端情况最多残留 < 0.25px 的暗边。
    QRegion inside(selectionDrawRect.toRect());
    p.setClipRegion(outside.subtracted(inside));
    p.fillRect(maskRect, brushInactiveTint);
    p.setClipping(false);

    p.setPen(selectionOutlinePen);
    p.setBrush(Qt::NoBrush);
    p.drawRect(selectionDrawRect);

    if (cursorAction == CursorAction::None && selectionDrawRect.width() > 40) {
        p.setBrush(brushHandle);
        for (const auto& handle : drawHandles) {
            p.drawRect(handle);
        }
    }
}

//------------------------------------------------------------------------------
// 几何计算
//------------------------------------------------------------------------------
void CropOverlay::updateSelectionDrawRect() {
    if (!hasSelection()) return;
    // 记录旧区域用于局部刷新
    oldSelectionDrawRect = selectionDrawRect;
    const QSizeF drawScale = imageToDrawScale();
    if (!drawScale.isValid()) {
        // 图像几何尚未就绪：清空绘制矩形，等下一次 setImageDrawRect() 再恢复。
        selectionDrawRect = QRectF();
        updateHandlePositions();
        update();
        return;
    }
    selectionDrawRect.setTopLeft(QPointF(selectionRect.left() * drawScale.width() + imageDrawRect.left(),
                                         selectionRect.top() * drawScale.height() + imageDrawRect.top()));
    selectionDrawRect.setSize(QSizeF(selectionRect.width() * drawScale.width(),
                                     selectionRect.height() * drawScale.height()));
    updateHandlePositions();
    
    // 优化1：局部刷新
    if (!oldSelectionDrawRect.isNull() || !selectionDrawRect.isNull()) {
        QRect dirty = oldSelectionDrawRect.toAlignedRect().adjusted(-handleSize, -handleSize, handleSize, handleSize);
        dirty |= selectionDrawRect.toAlignedRect().adjusted(-handleSize, -handleSize, handleSize, handleSize);
        update(dirty);
    } else {
        update(); // fallback
    }
}

void CropOverlay::updateHandlePositions() {
    const qreal drawSize = handleSize * 0.75;   // 绘制区域较小
    const qreal hitSize = handleSize;           // 命中区域较大
    const qreal drawHalf = drawSize * 0.5;
    const qreal hitHalf = hitSize * 0.5;
    const QRectF& r = selectionDrawRect;
    // 中心点只算一次
    const qreal cx = r.center().x();
    const qreal cy = r.center().y();
    
    // 优化4：使用setRect避免临时对象构造
    // 绘制手柄（较小）
    drawHandles[0].setRect(r.left() - drawHalf, r.top() - drawHalf, drawSize, drawSize);
    drawHandles[1].setRect(r.right() - drawHalf, r.top() - drawHalf, drawSize, drawSize);
    drawHandles[2].setRect(r.left() - drawHalf, r.bottom() - drawHalf, drawSize, drawSize);
    drawHandles[3].setRect(r.right() - drawHalf, r.bottom() - drawHalf, drawSize, drawSize);
    drawHandles[4].setRect(r.left() - drawHalf, cy - drawHalf, drawSize, drawSize);
    drawHandles[5].setRect(r.right() - drawHalf, cy - drawHalf, drawSize, drawSize);
    drawHandles[6].setRect(cx - drawHalf, r.top() - drawHalf, drawSize, drawSize);
    drawHandles[7].setRect(cx - drawHalf, r.bottom() - drawHalf, drawSize, drawSize);
    
    // 命中手柄（较大）
    hitHandles[0].setRect(r.left() - hitHalf, r.top() - hitHalf, hitSize, hitSize);
    hitHandles[1].setRect(r.right() - hitHalf, r.top() - hitHalf, hitSize, hitSize);
    hitHandles[2].setRect(r.left() - hitHalf, r.bottom() - hitHalf, hitSize, hitSize);
    hitHandles[3].setRect(r.right() - hitHalf, r.bottom() - hitHalf, hitSize, hitSize);
    hitHandles[4].setRect(r.left() - hitHalf, cy - hitHalf, hitSize, hitSize);
    hitHandles[5].setRect(r.right() - hitHalf, cy - hitHalf, hitSize, hitSize);
    hitHandles[6].setRect(cx - hitHalf, r.top() - hitHalf, hitSize, hitSize);
    hitHandles[7].setRect(cx - hitHalf, r.bottom() - hitHalf, hitSize, hitSize);
}

QSizeF CropOverlay::imageToDrawScale() const {
    // imageRect 是原图像素尺寸，imageDrawRect 是图像在 Widget 上的逻辑
    // 像素绘制尺寸。直接由两者求 x/y 比例，自动包含 dpr 与缩放取整，
    // 保证选区绘制/mapToImage 与实际画出的图像完全一致。
    // 几何尚未就绪时返回空 QSizeF，由调用方跳过映射，避免用 1:1 静默算错。
    if (imageRect.width() <= 0.0 || imageRect.height() <= 0.0 ||
        imageDrawRect.width() <= 0.0 || imageDrawRect.height() <= 0.0)
        return QSizeF();
    return QSizeF(imageDrawRect.width() / imageRect.width(),
                  imageDrawRect.height() / imageRect.height());
}

QPointF CropOverlay::mapToImage(const QPointF& widgetPos) const {
    const QSizeF drawScale = imageToDrawScale();
    if (!drawScale.isValid())
        return QPointF(0, 0);
    qreal x = (widgetPos.x() - imageDrawRect.left()) / drawScale.width();
    qreal y = (widgetPos.y() - imageDrawRect.top()) / drawScale.height();
    x = std::clamp(x, 0.0, imageRect.width());
    y = std::clamp(y, 0.0, imageRect.height());
    return {x, y};
}

//------------------------------------------------------------------------------
// 比例辅助函数
//------------------------------------------------------------------------------
void CropOverlay::applyAspectRatio() {
    if (!lockAspectRatio || !hasSelection()) return;
    QRectF newRect = selectionRect;
    QSizeF sz = newRect.size();
    QPointF center = newRect.center();
    if (sz.width() / sz.height() > cachedRatio) {
        sz.setWidth(sz.height() * cachedRatio);
    } else {
        sz.setHeight(sz.width() / cachedRatio);
    }
    newRect.setSize(sz);
    newRect.moveCenter(center);
    if (newRect.left() < 0) newRect.moveLeft(0);
    if (newRect.top() < 0) newRect.moveTop(0);
    if (newRect.right() > imageRect.right()) newRect.moveRight(imageRect.right());
    if (newRect.bottom() > imageRect.bottom()) newRect.moveBottom(imageRect.bottom());
    
    if (!fuzzyCompareRect(selectionRect, newRect)) {
        selectionRect = newRect;
        updateSelectionDrawRect();
        emit selectionChanged(selectionRect.toRect());
    }
}

QPointF CropOverlay::adjustPointForAspectRatio(const QPointF& anchor, const QPointF& point, qreal ratio) const {
    QPointF delta = point - anchor;
    qreal absDx = qAbs(delta.x());
    qreal absDy = qAbs(delta.y());
    if (absDx == 0 && absDy == 0) return point;
    int signX = delta.x() >= 0 ? 1 : -1;
    int signY = delta.y() >= 0 ? 1 : -1;
    if (absDx / absDy > ratio) {
        absDx = absDy * ratio;
    } else {
        absDy = absDx / ratio;
    }
    QPointF newDelta(absDx * signX, absDy * signY);
    return anchor + newDelta;
}

//------------------------------------------------------------------------------
// 交互逻辑 (重点修改 resizeSelection)
//------------------------------------------------------------------------------
void CropOverlay::applyDelta(QRectF &rect, const QPointF &delta) const {
    // 1. 基础位移处理
    switch(cursorAction) {
        case CursorAction::DragTopLeft:     rect.setTopLeft(rect.topLeft() + delta); break;
        case CursorAction::DragTopRight:    rect.setTopRight(rect.topRight() + delta); break;
        case CursorAction::DragBottomLeft:  rect.setBottomLeft(rect.bottomLeft() + delta); break;
        case CursorAction::DragBottomRight: rect.setBottomRight(rect.bottomRight() + delta); break;
        case CursorAction::DragLeft:        rect.setLeft(rect.left() + delta.x()); break;
        case CursorAction::DragRight:       rect.setRight(rect.right() + delta.x()); break;
        case CursorAction::DragTop:         rect.setTop(rect.top() + delta.y()); break;
        case CursorAction::DragBottom:      rect.setBottom(rect.bottom() + delta.y()); break;
        default: break;
    }
}

void CropOverlay::enforceAspectRatio(QRectF &rect, const QPointF &delta) const {
    // 2. 等比缩放限制
    QSizeF sz = rect.size();
    bool widthBased = true;
    switch(cursorAction) {
        case CursorAction::DragLeft:
        case CursorAction::DragRight:
            widthBased = true;
            break;
        case CursorAction::DragTop:
        case CursorAction::DragBottom:
            widthBased = false;
            break;
        default:
            widthBased = (qAbs(delta.x()) >= qAbs(delta.y()));
            break;
    }
    if(widthBased)
        sz.setHeight(sz.width() / cachedRatio);
    else
        sz.setWidth(sz.height() * cachedRatio);
    rect.setSize(sz);
    // 保持固定点
    if(cursorAction == CursorAction::DragTopLeft)
        rect.moveBottomRight(resizeAnchor);
    else if(cursorAction == CursorAction::DragTopRight)
        rect.moveBottomLeft(resizeAnchor);
    else if(cursorAction == CursorAction::DragBottomLeft)
        rect.moveTopRight(resizeAnchor);
    else if(cursorAction == CursorAction::DragBottomRight)
        rect.moveTopLeft(resizeAnchor);
    else if(cursorAction == CursorAction::DragLeft)
        rect.moveRight(resizeAnchor.x());
    else if(cursorAction == CursorAction::DragRight)
        rect.moveLeft(resizeAnchor.x());
    else if(cursorAction == CursorAction::DragTop)
        rect.moveBottom(resizeAnchor.y());
    else if(cursorAction == CursorAction::DragBottom)
        rect.moveTop(resizeAnchor.y());
}

void CropOverlay::constrainWidthBased(QRectF &bounded, const QRectF &requested) const {
    // 水平方向被限制，以宽度为基准调整高度
    const qreal newWidth = bounded.width();
    const bool topClipped = (requested.top() < imageRect.top());
    const bool bottomClipped = (requested.bottom() > imageRect.bottom());
    bounded.setHeight(newWidth / cachedRatio);
    if(topClipped && !bottomClipped) {
        bounded.setTop(imageRect.top());
    } else if(bottomClipped && !topClipped) {
        bounded.setBottom(imageRect.bottom());
    } else if(topClipped && bottomClipped) {
        const qreal newHeight = imageRect.height();
        bounded.setSize(QSizeF(newHeight * cachedRatio, newHeight));
        bounded.moveTop(imageRect.top());
    } else {
        const qreal centerY = std::clamp(bounded.center().y(), imageRect.top(), imageRect.bottom());
        bounded.moveCenter(QPointF(bounded.center().x(), centerY));
    }
}

void CropOverlay::constrainHeightBased(QRectF &bounded, const QRectF &requested) const {
    // 垂直方向被限制，以高度为基准调整宽度
    const qreal newHeight = bounded.height();
    const bool leftClipped = (requested.left() < imageRect.left());
    const bool rightClipped = (requested.right() > imageRect.right());
    bounded.setWidth(newHeight * cachedRatio);
    if(leftClipped && !rightClipped) {
        bounded.setLeft(imageRect.left());
    } else if(rightClipped && !leftClipped) {
        bounded.setRight(imageRect.right());
    } else if(leftClipped && rightClipped) {
        const qreal newWidth = imageRect.width();
        bounded.setSize(QSizeF(newWidth, newWidth / cachedRatio));
        bounded.moveLeft(imageRect.left());
    } else {
        const qreal centerX = std::clamp(bounded.center().x(), imageRect.left(), imageRect.right());
        bounded.moveCenter(QPointF(centerX, bounded.center().y()));
    }
}

void CropOverlay::commitSelection(const QRectF &rect) {
    // ⭐ 单一提交点：fuzzy 比较 + 重绘 + 信号，避免双份拷贝
    if(!fuzzyCompareRect(selectionRect, rect)) {
        selectionRect = rect;
        updateSelectionDrawRect();
        emit selectionChanged(selectionRect.toRect());
    }
}

void CropOverlay::resizeSelection(const QPointF& delta) {
    QRectF newRect = selectionRect;
    applyDelta(newRect, delta);
    if(lockAspectRatio)
        enforceAspectRatio(newRect, delta);

    // 3. 边界约束（保持比例）
    QRectF clippedRect;
    // 优化7：仅在需要时调用 normalized()
    if(newRect.width() < 0 || newRect.height() < 0)
        clippedRect = newRect.normalized().intersected(imageRect);
    else
        clippedRect = newRect.intersected(imageRect);

    if(lockAspectRatio && (clippedRect != newRect)) {
        QRectF boundedRect = clippedRect;
        const bool leftClipped = (newRect.left() < imageRect.left());
        const bool rightClipped = (newRect.right() > imageRect.right());
        const bool topClipped = (newRect.top() < imageRect.top());
        const bool bottomClipped = (newRect.bottom() > imageRect.bottom());
        if(leftClipped || rightClipped) {
            constrainWidthBased(boundedRect, newRect);
        } else if(topClipped || bottomClipped) {
            constrainHeightBased(boundedRect, newRect);
        } else {
            QSizeF sz = boundedRect.size();
            if(sz.width() / sz.height() > cachedRatio)
                sz.setHeight(sz.width() / cachedRatio);
            else
                sz.setWidth(sz.height() * cachedRatio);
            boundedRect.setSize(sz);
            boundedRect.moveCenter(clippedRect.center());
            boundedRect = boundedRect.intersected(imageRect);
        }
        commitSelection(boundedRect);
    } else {
        commitSelection(clippedRect);
    }
}

CursorAction CropOverlay::hoverTarget(const QPointF& pos) const {
    // 使用命中手柄数组（较大）进行检测
    if (hitHandles[0].contains(pos)) return CursorAction::DragTopLeft;
    if (hitHandles[1].contains(pos)) return CursorAction::DragTopRight;
    if (hitHandles[2].contains(pos)) return CursorAction::DragBottomLeft;
    if (hitHandles[3].contains(pos)) return CursorAction::DragBottomRight;
    if (hitHandles[4].contains(pos)) return CursorAction::DragLeft;
    if (hitHandles[5].contains(pos)) return CursorAction::DragRight;
    if (hitHandles[6].contains(pos)) return CursorAction::DragTop;
    if (hitHandles[7].contains(pos)) return CursorAction::DragBottom;
    if (selectionDrawRect.contains(pos)) return CursorAction::DragMove;
    return CursorAction::None;
}

void CropOverlay::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        // 几何尚未就绪时不开始拖拽/选区，避免把锚点静默吸到图像原点
        if (!imageToDrawScale().isValid()) {
            event->accept();
            return;
        }
        moveStartPos = event->position();
        cursorAction = hoverTarget(moveStartPos);
        
        if (!hasSelection()) {
            cursorAction = CursorAction::SelectionStart;
            QPointF imgPos = mapToImage(moveStartPos);
            selectionRect.setTopLeft(imgPos);
            selectionRect.setBottomRight(imgPos);
            resizeAnchor = imgPos;
        }
        
        setResizeAnchorByAction(cursorAction);
        setCursorByAction(cursorAction);
    } else if (event->button() == Qt::RightButton) {
        clearSelection();
    }
}

void CropOverlay::mouseMoveEvent(QMouseEvent *event) {
    if (event->buttons() & Qt::LeftButton) {
        QPointF currentPos = event->position();
        const QSizeF drawScale = imageToDrawScale();
        if (!drawScale.isValid()) {
            // 图像几何尚未就绪，不进入拖拽计算，避免除零。
            moveStartPos = currentPos;
            return;
        }
        QPointF delta((currentPos.x() - moveStartPos.x()) / drawScale.width(),
                      (currentPos.y() - moveStartPos.y()) / drawScale.height());
        
        // 优化8：分支顺序调整，将最常见路径放在前面
        if (cursorAction == CursorAction::DragMove) {
            QRectF newRect = selectionRect;
            newRect.translate(delta);
            if (newRect.left() < 0) newRect.moveLeft(0);
            if (newRect.right() > imageRect.right()) newRect.moveRight(imageRect.right());
            if (newRect.top() < 0) newRect.moveTop(0);
            if (newRect.bottom() > imageRect.bottom()) newRect.moveBottom(imageRect.bottom());
            
            // 优化3：仅当选区实际变化时才更新
            if (!fuzzyCompareRect(selectionRect, newRect)) {
                selectionRect = newRect;
                updateSelectionDrawRect();
                emit selectionChanged(selectionRect.toRect());
            }
        } 
        else if (cursorAction >= CursorAction::DragLeft && cursorAction <= CursorAction::DragBottomRight) {
            // resize group
            resizeSelection(delta);
        }
        else if (cursorAction == CursorAction::SelectionStart) {
            QPointF imgCurrent = mapToImage(currentPos);
            if (lockAspectRatio) {
                imgCurrent = adjustPointForAspectRatio(resizeAnchor, imgCurrent, cachedRatio);
            }
            QRectF newRect = QRectF(resizeAnchor, imgCurrent);
            if (newRect.width() < 0 || newRect.height() < 0) newRect = newRect.normalized();
            newRect = newRect.intersected(imageRect);
            
            if (!fuzzyCompareRect(selectionRect, newRect)) {
                selectionRect = newRect;
                updateSelectionDrawRect();
                emit selectionChanged(selectionRect.toRect());
            }
        }
        
        moveStartPos = currentPos;
    } else {
        setCursorByAction(hoverTarget(event->position()));
    }
}

void CropOverlay::mouseReleaseEvent(QMouseEvent *event) {
    if (cursorAction == CursorAction::SelectionStart && selectionRect.size().isEmpty()) {
        clearSelection();
    }
    cursorAction = CursorAction::None;
    setCursorByAction(hoverTarget(event->position()));
    update(); // 确保手柄样式更新
}

void CropOverlay::setCursorByAction(CursorAction action) {
    if (action == lastCursorAction)
        return;   // 光标未变则跳过，避免高频 setCursor
    lastCursorAction = action;
    switch (action) {
        case CursorAction::DragTopLeft:     
        case CursorAction::DragBottomRight: setCursor(Qt::SizeFDiagCursor); break;
        case CursorAction::DragTopRight:    
        case CursorAction::DragBottomLeft:  setCursor(Qt::SizeBDiagCursor); break;
        case CursorAction::DragLeft:        
        case CursorAction::DragRight:       setCursor(Qt::SizeHorCursor); break;
        case CursorAction::DragTop:         
        case CursorAction::DragBottom:      setCursor(Qt::SizeVerCursor); break;
        case CursorAction::DragMove:        setCursor(Qt::OpenHandCursor); break;
        default:                            setCursor(Qt::ArrowCursor); break;
    }
}

void CropOverlay::setResizeAnchorByAction(CursorAction action) {
    switch (action) {
        case CursorAction::DragTopLeft:     resizeAnchor = selectionRect.bottomRight(); break;
        case CursorAction::DragTopRight:    resizeAnchor = selectionRect.bottomLeft(); break;
        case CursorAction::DragBottomLeft:  resizeAnchor = selectionRect.topRight(); break;
        case CursorAction::DragBottomRight: 
        case CursorAction::SelectionStart:  resizeAnchor = selectionRect.topLeft(); break;
        case CursorAction::DragLeft:        resizeAnchor = selectionRect.topRight(); break;
        case CursorAction::DragRight:       resizeAnchor = selectionRect.topLeft(); break;
        case CursorAction::DragTop:         resizeAnchor = selectionRect.bottomLeft(); break;
        case CursorAction::DragBottom:      resizeAnchor = selectionRect.topLeft(); break;
        default: break;
    }
}

void CropOverlay::onSelectionOutsideChange(const QRect& selection) {
    if (selection.isValid()) {
        QRectF newRect = QRectF(selection).intersected(imageRect);
        if (!fuzzyCompareRect(selectionRect, newRect)) {
            selectionRect = newRect;
            updateSelectionDrawRect();
            emit selectionChanged(selectionRect.toRect());
        }
    }
}

void CropOverlay::keyPressEvent(QKeyEvent *event) {
    if ((event->key() == Qt::Key_Enter || event->key() == Qt::Key_Return) && hasSelection()) {
        (event->modifiers() == Qt::ShiftModifier) ? emit cropSave() : emit cropDefault();
    } else if (event->key() == Qt::Key_Escape) {
        clearSelection();
        emit escPressed();
    } else if (event->matches(QKeySequence::SelectAll)) {
        selectAll();
    } else {
        event->ignore();
    }
}

void CropOverlay::resizeEvent(QResizeEvent *event) {
    updateSelectionDrawRect();
    FloatingWidget::resizeEvent(event);
}

void CropOverlay::recalculateGeometry() {
    setGeometry(0, 0, containerSize().width(), containerSize().height());
}

bool CropOverlay::fuzzyCompareRect(const QRectF& a, const QRectF& b) const {
    const qreal eps = 1e-6;
    return qFuzzyCompare(a.left(), b.left()) &&
           qFuzzyCompare(a.top(), b.top()) &&
           qFuzzyCompare(a.width(), b.width()) &&
           qFuzzyCompare(a.height(), b.height());
}