#pragma once
#include <QImage>
#include <QPainter>
#include <QPixmap>
#include <QColor>
#include <QRect>
#include <QSize>
#include <memory>

class ImageLib {
public:
    static QImage rotatedRaw(const QImage &src, int grad);
    // Take by-value so callers can move images in to avoid copies (Qt6 move-friendly)
    static QImage rotated(QImage src, int grad);

    static QImage croppedRaw(const QImage &src, QRect newRect);
    // By-value to enable move optimization
    static QImage cropped(QImage src, QRect newRect);

    // Accept by-value for operations that produce a new image; callers may move
    static QImage flippedHRaw(QImage src);
    static QImage flippedH(QImage src);
    static QImage flippedVRaw(QImage src);
    static QImage flippedV(QImage src);

    // Scale helpers accept by-value to allow move-optimization
    static QImage scaled(QImage source, QSize destSize);
    // 目标尺寸已按源图比例算好时（视图 scaledSizeR()）精确铺满：
    // KeepAspectRatio 会用 QSize::scale() 的整数除法重算边长，可能少 1px
    static QImage scaledExact(QImage source, QSize destSize);

    // EXIF 处理：也改为返回 QImage 以保持一致性
    static QImage exifRotated(QImage src, int orientation);

    static void recolor(QPixmap &pixmap, const QColor &color);
};