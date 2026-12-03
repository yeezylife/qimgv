#include "imageviewerv2.h"
#include "sourcecontainers/imageanimated.h"
#include <QApplication>
#include <QCanvasPainter>
#include <QCanvasImagePattern>
#include <QDebug>
#include <QMouseEvent>
#include <QPropertyAnimation>
#include <QResizeEvent>
#include <QShowEvent>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <ranges>
#include <utility>

ImageViewerV2::ImageViewerV2(QWidget* parent)
    : QCanvasPainterWidget(parent)
    , movie(nullptr)
    , animationTimer(nullptr)
    , scaleTimer(nullptr)
    , scrollAnimationX(nullptr)
    , scrollAnimationY(nullptr)
    , mouseInteraction(MOUSE_NONE)
    , scaledImageFitsCache(true)
    , transparencyGrid(false)
    , expandImage(false)
    , keepFitMode(false)
    , loopPlayback(true)
    , mIsFullscreen(false)
    , useFixedZoomLevels(false)
    , trackpadDetection(true)
    , dragsEnabled(true)
    , wayland(false)
    , zoomStep(0.1f)
    , dpr(1.0f)
    , minScale(0.01f)
    , maxScale(500.0f)
    , fitWindowScale(0.125f)
    , fitWindowStretchScale(0.125f)
    , expandLimit(1.0f)
    , lockedScale(1.0f)
    , lastRequestedScale(-1.0f)
    , mViewLock(LOCK_NONE)
    , imageFitMode(FIT_WINDOW)
    , imageFitModeDefault(FIT_WINDOW)
    , zoomThreshold(ZOOM_THRESHOLD_FACTOR)
    , dragThreshold(10)
{
    // 只做图片合成，不需要 MSAA；QRhiWidget 默认使用 RGBA8 后端纹理。
    setSampleCount(1);
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAcceptDrops(false);
    setMouseTracking(false);

    if (qApp->platformName() == "wayland")
        wayland = true;

    dpr = static_cast<float>(devicePixelRatioF());
    zoomThreshold = static_cast<int>(dpr * ZOOM_THRESHOLD_FACTOR);

    initializeTimers();
    setupConnections();

    mCheckerboardImage = QImage(":res/icons/common/other/checkerboard.png");
    lastTouchpadScroll.start();

    initSettings();  // replaced virtual call readSettings()
}

ImageViewerV2::~ImageViewerV2() = default;

void ImageViewerV2::initializeTimers()
{
    animationTimer = new QTimer(this);
    animationTimer->setSingleShot(true);

    scaleTimer = new QTimer(this);
    scaleTimer->setSingleShot(true);
    scaleTimer->setInterval(80);

    scrollAnimationX = new QPropertyAnimation(this, "scrollX", this);
    scrollAnimationX->setEasingCurve(QEasingCurve::OutSine);
    scrollAnimationX->setDuration(ANIMATION_SPEED);

    scrollAnimationY = new QPropertyAnimation(this, "scrollY", this);
    scrollAnimationY->setEasingCurve(QEasingCurve::OutSine);
    scrollAnimationY->setDuration(ANIMATION_SPEED);
}

void ImageViewerV2::setupConnections()
{
    connect(scrollAnimationX, &QPropertyAnimation::finished, this, &ImageViewerV2::onScrollTimelineFinished);
    connect(scrollAnimationY, &QPropertyAnimation::finished, this, &ImageViewerV2::onScrollTimelineFinished);
    connect(animationTimer, &QTimer::timeout, this, &ImageViewerV2::onAnimationTimer, Qt::UniqueConnection);
    connect(scaleTimer, &QTimer::timeout, this, &ImageViewerV2::requestScaling);
    connect(settings, &Settings::settingsChanged, this, &ImageViewerV2::readSettings);
}

bool ImageViewerV2::event(QEvent* ev)
{
    if (ev->type() == QEvent::DevicePixelRatioChange)
        onDPRChanged();
    return QCanvasPainterWidget::event(ev);
}

void ImageViewerV2::onDPRChanged()
{
    const float newDpr = static_cast<float>(devicePixelRatioF());
    if (qFuzzyCompare(1.0f + dpr, 1.0f + newDpr))
        return;

    dpr = newDpr;
    zoomThreshold = static_cast<int>(dpr * ZOOM_THRESHOLD_FACTOR);

    if (!mSourceImage.isNull()) {
        // Unlike the QGraphicsView backend, this path deliberately does not
        // call swapToOriginalImage(): CPU-scaled QImages carry no baked-in
        // DPR, so their texture pixels remain valid across DPR changes; only
        // the logical destination rect changes. In-flight results need no
        // explicit invalidation either: doZoom() invalidates them when the
        // fit scale changes, requestScaling() does so for animations and
        // scale >= DIRECT_DRAW_SCALE, and otherwise scaledSizeR() is
        // unchanged, so a pending result is still valid.
        updateMinScale();
        mSilentScaleChange = true;
        applyFitMode();
        mSilentScaleChange = false;
        requestScaling();
        update();
    }
}

int ImageViewerV2::scrollX() const
{
    return qRound(mViewCenter.x());
}

void ImageViewerV2::setScrollX(int x)
{
    scrollToX(x);
}

int ImageViewerV2::scrollY() const
{
    return qRound(mViewCenter.y());
}

void ImageViewerV2::setScrollY(int y)
{
    scrollToY(y);
}

// ----------------------------------------------------------------------------
// Internal non-virtual helpers
// ----------------------------------------------------------------------------
void ImageViewerV2::initSettings()
{
    transparencyGrid = settings->transparencyGrid();
    expandImage = settings->expandImage();
    expandLimit = static_cast<float>(settings->expandLimit());

    if (expandLimit < 1.0f)
        expandLimit = maxScale;

    keepFitMode = settings->keepFitMode();
    imageFitModeDefault = settings->imageFitMode();
    zoomStep = settings->zoomStep();
    focusIn1to1 = settings->focusPointIn1to1Mode();
    trackpadDetection = settings->trackpadDetection();

    useFixedZoomLevels = settings->useFixedZoomLevels();
    if (useFixedZoomLevels) {
        zoomLevels.clear();
        zoomLevels.reserve(16);

        const auto levelsStr = settings->zoomLevels().split(',');
        std::ranges::transform(levelsStr, std::back_inserter(zoomLevels), [](const QString& s) { return s.toFloat(); });

        std::sort(zoomLevels.begin(), zoomLevels.end());
    }

    onFullscreenModeChanged(mIsFullscreen);
    updateMinScale();
    setFitModeImpl(imageFitModeDefault);
}

void ImageViewerV2::setFitModeImpl(ImageFitMode mode)
{
    // 明确的模式切换：取消去抖中的请求，切完立即算一次
    scaleTimer->stop();

    stopPosAnimation();
    imageFitMode = mode;
    applyFitMode();
    requestScaling();
}

bool ImageViewerV2::imageFitsInternal() const
{
    if (mSourceImage.isNull())
        return true;

    return (mSourceImage.width() <= static_cast<int>(static_cast<float>(width()) * dpr) &&
            mSourceImage.height() <= static_cast<int>(static_cast<float>(height()) * dpr));
}

float ImageViewerV2::currentScaleInternal() const
{
    return mScale;
}

// ----------------------------------------------------------------------------
// Virtual implementations (calling internal non-virtual functions)
// ----------------------------------------------------------------------------
void ImageViewerV2::readSettings()
{
    initSettings();
    update();
}

void ImageViewerV2::setFitMode(ImageFitMode mode)
{
    setFitModeImpl(mode);
}

bool ImageViewerV2::imageFits() const
{
    return imageFitsInternal();
}

void ImageViewerV2::onFullscreenModeChanged(bool mode)
{
    mIsFullscreen = mode;
    updateBackgroundColor();
}

// ============================================================================
// Canvas Painter resources / painting
// ============================================================================
void ImageViewerV2::initializeResources(QCanvasPainter* painter)
{
    Q_UNUSED(painter);
    // initializeResources() is also called after graphicsResourcesInvalidated().
    // Every QCanvasImage belongs to the new QRhi lifetime; drop stale handles.
    mImageTexture = {};
    mSourceTexture = {};
    mCheckerTexture = {};
    mPendingTextureReleases.clear();
    mTextureValid = false;
    mSourceTextureValid = false;
    mSourceTextureUploadSize = {};
    mTextureKey = -1;
    mSourceTextureKey = -1;
    mTextureGeneration = 0;
    mTextureDisplaySerial = 0;
    mSourceTextureGeneration = 0;
}

void ImageViewerV2::graphicsResourcesInvalidated()
{
    // The old textures are gone with the old QRhi; do not try to removeImage()
    // them. The current QImage stays in mDisplayImage and is uploaded again by
    // the next paint().
    mImageTexture = {};
    mSourceTexture = {};
    mCheckerTexture = {};
    mPendingTextureReleases.clear();
    mTextureValid = false;
    mSourceTextureValid = false;
    mSourceTextureUploadSize = {};
    mTextureKey = -1;
    mSourceTextureKey = -1;
    mTextureGeneration = 0;
    mTextureDisplaySerial = 0;
    mSourceTextureGeneration = 0;
    update();
}

void ImageViewerV2::paint(QCanvasPainter* painter)
{
    // Pending textures are released at the end of this paint pass. They are kept
    // until then because addImage() may return one of the still-cached handles
    // (removal is deferred by QCanvasPainter), in which case it becomes current
    // again and must be removed from the release queue.
    if (mDisplayImage.isNull()) {
        releasePendingTextures(painter);
        return;
    }

    QCanvasImage texture;
    if (!movie && !mDisplayingScaled) {
        // Static image at full resolution: keep this texture alive while a
        // scaled version is shown, so zoom interactions do not re-upload it.
        ensureSourceTexture(painter);
        texture = mSourceTexture;
    } else {
        // Animation frame, or CPU-downscaled static image.
        ensureImageTexture(painter);
        texture = mImageTexture;
    }

    if (texture.isNull()) {
        releasePendingTextures(painter);
        return;
    }

    // A texture that was queued for release can still be returned by
    // addImage()'s internal cache (removal is deferred). In that case it is the
    // current texture again, so take it out of the release queue.
    for (qsizetype i = mPendingTextureReleases.size(); i > 0; --i) {
        if (mPendingTextureReleases.at(i - 1).id() == texture.id())
            mPendingTextureReleases.removeAt(i - 1);
    }

    const QRectF imageRect = imageRectViewport();
    const QRectF visible = imageRect.intersected(viewportRectF());
    if (visible.isEmpty()) {
        releasePendingTextures(painter);
        return;
    }

    if (transparencyGrid && sourceImageHasTransparency())
        paintCheckerboard(painter, visible);

    // QCanvasImage is uploaded as raw pixels. Use its real pixel size as source
    // rect, while the destination rect is logical pixels (source size / dpr *
    // view scale). This keeps DPR, fit and zoom independent from the texture's
    // (possibly downsampled) size.
    painter->drawImage(texture,
                       QRectF(0, 0, texture.width(), texture.height()),
                       imageRect);

    releasePendingTextures(painter);
}

void ImageViewerV2::ensureImageTexture(QCanvasPainter* painter)
{
    if (mDisplayImage.isNull())
        return;

    const qint64 key = mDisplayImage.cacheKey();
    if (mTextureValid
        && key == mTextureKey
        && mTextureGeneration == mImageGeneration
        && mTextureDisplaySerial == mDisplaySerial) {
        return;
    }

    const QImage upload = prepareTextureImage(mDisplayImage);
    if (upload.isNull()) {
        invalidateImageTexture();
        return;
    }

    QCanvasImage newTexture = painter->addImage(upload);
    if (newTexture.isNull()) {
        // Do not keep drawing a stale frame if the upload failed.
        qWarning() << "ImageViewerV2: failed to create Canvas Painter texture";
        invalidateImageTexture();
        return;
    }

    if (!mImageTexture.isNull())
        queueTextureRelease(mImageTexture);

    mImageTexture = std::move(newTexture);
    mTextureKey = key;
    mTextureGeneration = mImageGeneration;
    mTextureDisplaySerial = mDisplaySerial;
    mTextureValid = true;
}

void ImageViewerV2::ensureSourceTexture(QCanvasPainter* painter)
{
    if (mSourceImage.isNull())
        return;

    // 适配窗口/缩小时只上传视口大小的预览纹理；放大到 1:1 后
    // sourceTextureUploadTarget() 变为空，这里会自动重传全尺寸源纹理。
    const QSize uploadTarget = sourceTextureUploadTarget();
    const qint64 key = mSourceImage.cacheKey();
    if (mSourceTextureValid
        && key == mSourceTextureKey
        && mSourceTextureGeneration == mImageGeneration
        && mSourceTextureUploadSize == uploadTarget) {
        return;
    }

    const QImage upload = prepareTextureImage(mSourceImage, uploadTarget);
    if (upload.isNull()) {
        invalidateSourceTexture();
        return;
    }

    QCanvasImage newTexture = painter->addImage(upload);
    if (newTexture.isNull()) {
        qWarning() << "ImageViewerV2: failed to create source Canvas Painter texture";
        invalidateSourceTexture();
        return;
    }

    if (!mSourceTexture.isNull())
        queueTextureRelease(mSourceTexture);

    mSourceTexture = std::move(newTexture);
    mSourceTextureKey = key;
    mSourceTextureGeneration = mImageGeneration;
    mSourceTextureUploadSize = uploadTarget;
    mSourceTextureValid = true;
}

void ImageViewerV2::invalidateImageTexture()
{
    if (!mImageTexture.isNull()) {
        queueTextureRelease(mImageTexture);
        mImageTexture = {};
    }
    mTextureValid = false;
    mTextureKey = -1;
}

void ImageViewerV2::invalidateSourceTexture()
{
    if (!mSourceTexture.isNull()) {
        queueTextureRelease(mSourceTexture);
        mSourceTexture = {};
    }
    mSourceTextureValid = false;
    mSourceTextureKey = -1;
    mSourceTextureUploadSize = {};
}

void ImageViewerV2::queueTextureRelease(const QCanvasImage& texture)
{
    if (texture.isNull())
        return;
    for (const QCanvasImage& pending : std::as_const(mPendingTextureReleases)) {
        if (pending.id() == texture.id())
            return;
    }
    mPendingTextureReleases.append(texture);
}

void ImageViewerV2::releasePendingTextures(QCanvasPainter* painter)
{
    for (const QCanvasImage& texture : std::as_const(mPendingTextureReleases))
        painter->removeImage(texture);
    mPendingTextureReleases.clear();
}

QSize ImageViewerV2::sourceTextureUploadTarget() const
{
    // 只有缩小显示且源图比屏上尺寸大时才需要预览纹理。
    // 注意不能用 viewport 尺寸：FIT_WIDTH/FIT_HEIGHT 下图片可能在另一个
    // 方向溢出并被平移，按视口夹取会让可见区域被放大采样而变糊。
    if (mScale >= 1.0f || mSourceImage.isNull())
        return {};

    const QSize displayed = scaledSizeR();
    if (displayed.isEmpty())
        return {};

    // 留 25% 余量并对齐到 256 像素：连续 resize 时目标尺寸不会每帧变化，
    // 避免每个 paint 都做一次全图 SmoothTransformation 重传。
    constexpr qreal kUploadMargin = 1.25;
    const auto quantize = [](qreal value) {
        const int pixels = static_cast<int>(std::ceil(value));
        return ((pixels + 255) / 256) * 256;
    };

    const int maxWidth = quantize(static_cast<qreal>(displayed.width()) * kUploadMargin);
    const int maxHeight = quantize(static_cast<qreal>(displayed.height()) * kUploadMargin);
    if (mSourceImage.width() <= maxWidth && mSourceImage.height() <= maxHeight)
        return {};

    return QSize(maxWidth, maxHeight);
}

QImage ImageViewerV2::prepareTextureImage(const QImage& image, const QSize& maxSize) const
{
    if (image.isNull())
        return QImage();

    const qreal pixelWidth = image.width();
    const qreal pixelHeight = image.height();
    qreal factor = 1.0;

    // 预览上传：把纹理限制在视口像素范围内（scale < 1 的适配显示）。
    // 几何仍按源图逻辑尺寸计算，GPU 只是从小纹理采样。
    if (maxSize.isValid() && maxSize.width() > 0 && maxSize.height() > 0) {
        factor = qMin(factor, qMin(static_cast<qreal>(maxSize.width()) / pixelWidth,
                                   static_cast<qreal>(maxSize.height()) / pixelHeight));
    }

    // Conservative limits that are valid on desktop GPUs. If a source exceeds
    // either the maximum texture dimension or the per-texture VRAM budget, it is
    // downsampled once for upload. The on-screen geometry still uses the
    // original logical size, so the picture is simply sampled from a smaller
    // texture instead of falling back to any CPU painting backend.
    if (pixelWidth > MAX_TEXTURE_DIMENSION || pixelHeight > MAX_TEXTURE_DIMENSION) {
        factor = qMin(factor, qMin(static_cast<qreal>(MAX_TEXTURE_DIMENSION) / pixelWidth,
                                   static_cast<qreal>(MAX_TEXTURE_DIMENSION) / pixelHeight));
    }

    const qreal bytes = pixelWidth * pixelHeight * 4.0;
    if (bytes > static_cast<qreal>(MAX_TEXTURE_BYTES))
        factor = qMin(factor, std::sqrt(static_cast<qreal>(MAX_TEXTURE_BYTES) / bytes));

    if (factor >= 1.0)
        return image;

    const QSize target(qMax(1, qRound(pixelWidth * factor)),
                       qMax(1, qRound(pixelHeight * factor)));
    QImage scaled = image.scaled(target, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    if (scaled.isNull())
        qWarning() << "ImageViewerV2: texture size limit fallback failed for" << image.size();
    return scaled;
}

bool ImageViewerV2::imageHasTransparency(const QImage& image)
{
    if (image.hasAlphaChannel())
        return true;

    // QImageReader may hand us a palette image; hasAlphaChannel() is false for
    // Indexed8 even when the color table contains transparent entries.
    if (image.format() != QImage::Format_Indexed8)
        return false;

    // At most 256 entries, and the caller caches the result per source image.
    const QList<QRgb> palette = image.colorTable();
    return std::ranges::any_of(palette, [](QRgb color) {
        return qAlpha(color) < 255;
    });
}

bool ImageViewerV2::sourceImageHasTransparency()
{
    const qint64 key = mSourceImage.cacheKey();
    if (key != mSourceTransparencyKey) {
        mSourceTransparencyKey = key;
        mSourceHasTransparency = imageHasTransparency(mSourceImage);
    }
    return mSourceHasTransparency;
}

void ImageViewerV2::paintCheckerboard(QCanvasPainter* painter, const QRectF& area)
{
    if (mCheckerboardImage.isNull())
        return;

    if (mCheckerTexture.isNull()) {
        mCheckerTexture = painter->addImage(
            mCheckerboardImage,
            QCanvasPainter::ImageFlags(QCanvasPainter::ImageFlag::Repeat));
        if (mCheckerTexture.isNull())
            return;
    }

    const qreal imageDpr = qMax<qreal>(1.0, mCheckerboardImage.devicePixelRatio());
    const QSizeF tileSize(static_cast<qreal>(mCheckerboardImage.width()) / imageDpr,
                          static_cast<qreal>(mCheckerboardImage.height()) / imageDpr);
    QCanvasImagePattern pattern(mCheckerTexture, area.topLeft(), tileSize);
    painter->setFillStyle(pattern);
    painter->fillRect(area);
}

void ImageViewerV2::updateBackgroundColor()
{
    QColor bgColor = mIsFullscreen ? settings->colorScheme().background_fullscreen
                                   : settings->colorScheme().background;
    const qreal opacity = mIsFullscreen
                              ? 1.0
                              : qBound(0.0, settings->backgroundOpacity(), 1.0);
    bgColor.setAlphaF(static_cast<float>(opacity));
    setFillColor(bgColor);
}

// ============================================================================
// Animation Control
// ============================================================================
void ImageViewerV2::startAnimation()
{
    // 显式起播（含用户按播放键）：不再等待首帧就绪，清掉延迟标志
    mStartAnimationOnFrameReady = false;
    // frameCount() == 0 表示帧数未知（imageCount() 扫描失败的可读动画），
    // 只有确知"仅一帧"时才不该起播；旧条件 > 1 会把未知帧数的动画永久判死
    if (movie && movie->frameCount() != 1) {
        stopAnimation();
        // ⭐ 暂停/切走后预解码会停手，恢复播放时继续在后台顺序解码
        movie->startDecoding();
        emit animationPaused(false);
        animationTimer->start(movie->nextFrameDelay());
    }
}

void ImageViewerV2::resumeAnimation()
{
    // 幻灯片启动时只恢复“已经暂停”的动画：
    // - 已在播放时不要重启计时器，否则会重置帧延迟并与进行中的预解码抢请求；
    // - 首帧仍在后台解码（mStartAnimationOnFrameReady）时由 showAnimationFrame()
    //   的就绪回调启动，提前开始会让计时器按旧播放头抢跑；
    // - 已知单帧/无效动画由 Core 的固定停留计时器处理，不在这里启动。
    if (!movie || mStartAnimationOnFrameReady || animationTimer->isActive())
        return;
    if (movie->frameCount() == 1)
        return;
    startAnimation();
}

void ImageViewerV2::stopAnimation()
{
    if (movie) {
        emit animationPaused(true);
        animationTimer->stop();
        // ⭐ 暂停只挂起解码任务：保留 reader 与已解码窗口，恢复时无需重解码前缀。
        // 真正切走/关闭时由 reset() 调 stopDecoding() 让任务退出、让出线程池
        movie->pauseDecoding();
    }
}

void ImageViewerV2::pauseResume()
{
    if (movie) {
        if (animationTimer->isActive())
            stopAnimation();
        else
            startAnimation();
    }
}

void ImageViewerV2::onAnimationTimer()
{
    if (!movie)
        return;

    const int count = movie->frameCount();
    int next = 0;

    if (count > 0) {
        // 帧数可能刚从"未知"（0）或虚高的扫描值被 EOF 修正：只剩一帧就没有可推进
        // 的目标（循环播放会原地重绘同一帧），停表即可。
        // 非循环（幻灯片）必须补发 playbackFinished，与下面的收尾分支一致：这时
        // Core 的固定停留计时器并没有挂（加载时帧数未知或 >1），不补发就再没有
        // 事件能推进幻灯片了。
        if (count == 1) {
            stopAnimation();
            if (!loopPlayback)
                emit playbackFinished();
            return;
        }
        const int last = count - 1;
        next = (movie->currentFrameNumber() >= last) ? 0 : movie->currentFrameNumber() + 1;

        if (next == 0 && !loopPlayback) {
            // 播放到末尾：交给 stopAnimation() 统一收尾（停表 + animationPaused(true)
            // + 让预解码停手），与下面几个失败分支保持一致
            stopAnimation();
            emit playbackFinished();
            return;
        }
    } else {
        // imageCount() 未知（0/-1）：不能计算 frameCount() - 1，顺序前进即可。
        // EOF 时后台会回填 correctedFrameCount，下一轮再按真实帧数判断循环边界。
        next = movie->currentFrameNumber() + 1;
    }

    if (!movie->jumpToFrame(next)) {
        // ⭐ 该帧仍在后台预解码：不阻塞 GUI、也不终止播放，稍后重试；
        // 预解码已停（缓存到末尾）说明这帧真的取不到，按原逻辑停止
        if (movie->isDecoding()) {
            animationTimer->start(FRAME_PENDING_RETRY_MS);
            return;
        }
        // 帧数在本次 jump 期间被 EOF 修正（截断/损坏动画）：重新走正常边界判断
        // （含循环/结束），否则会在末尾停住而不是回到首帧。
        const int refreshedCount = movie->frameCount();
        if (refreshedCount > 0 && refreshedCount != count) {
            animationTimer->start(0);
            return;
        }
        stopAnimation();
        if (!loopPlayback)
            emit playbackFinished();
        return;
    }

    // 缩小播放时直接走已缩放帧流水线，避免每帧全尺寸上传+绘制缩放。
    // 先把目标尺寸交给解码任务：后续帧在后台解出时就顺手缩放，GUI 线程
    // 不再对每一帧做 SmoothTransformation。
    if (mScale < 1.0f) {
        const QSize target = scaledSizeR();
        if (target.isValid() && !target.isEmpty())
            movie->setScaleTarget(target);
    } else {
        movie->setScaleTarget(QSize());
    }

    if (mScale < 1.0f) {
        // scaledSizeR() 已是设备像素（= 屏上实际占用的像素），再乘 dpr 会多出 dpr² 倍像素
        const QSize target = scaledSizeR();
        if (target.isValid() && !target.isEmpty()) {
            // ⭐ 直接在 QImage 域缩放到目标尺寸，只对缩小后的产物做纹理上传：
            // 全尺寸帧不再每帧上传（4K 动画每帧可省数十 MB 像素拷贝）
            const auto frameImage = movie->getImage();
            if (!frameImage) {
                // 不留下已停住的 single-shot 定时器：能继续解码就重试，否则明确停止。
                // 非循环（幻灯片）时补发 playbackFinished，避免整场幻灯片永久停住。
                if (movie->isDecoding()) {
                    animationTimer->start(FRAME_PENDING_RETRY_MS);
                    return;
                }
                stopAnimation();
                if (!loopPlayback)
                    emit playbackFinished();
                return;
            }
            // 保留当前全尺寸帧，缩放回 1:1 时无需等下一轮解码
            mSourceImage = *frameImage;
            // ⭐ 循环播放时同一帧/同一目标尺寸只缩放一次
            const QImage scaledFrame = scaledFrameFor(movie->currentFrameNumber(), *frameImage, target);
            if (scaledFrame.isNull())
                setAnimationFrame(*frameImage);
            else
                setAnimationScaledFrame(scaledFrame);
            emit frameChanged(movie->currentFrameNumber());
            animationTimer->start(movie->nextFrameDelay());
            return;
        }
    }

    // 直接使用解码器发布的最新帧 QImage，避免 QImage→QPixmap 后再转回 QImage。
    const auto frameImage = movie->getImage();
    if (!frameImage) {
        // 与上面的空 QImage 分支一致：要么安排重试，要么明确结束播放
        if (movie->isDecoding()) {
            animationTimer->start(FRAME_PENDING_RETRY_MS);
            return;
        }
        stopAnimation();
        if (!loopPlayback)
            emit playbackFinished();
        return;
    }
    setAnimationFrame(*frameImage);

    emit frameChanged(movie->currentFrameNumber());
    animationTimer->start(movie->nextFrameDelay());
}

// 缩放帧缓存：按"当前目标尺寸"为键，尺寸变化即整体失效。
// 目标尺寸通常只在窗口缩放/变焦后变化，因此循环播放几乎不再重复缩放。
// This is a CPU cache only; it never registers all animation frames as GPU
// textures. At most the currently displayed frame owns a QCanvasImage.
QImage ImageViewerV2::scaledFrameFor(int frameNumber, const QImage &frame, const QSize &target)
{
    if (mScaledFrameSize != target) {
        clearScaledFrameCache();
        mScaledFrameSize = target;
    }

    auto it = mScaledFrameCache.find(frameNumber);
    if (it != mScaledFrameCache.end()) {
        // 命中即移到 LRU 尾部（MRU），保证淘汰顺序与真实使用顺序一致
        mScaledFrameOrder.removeOne(frameNumber);
        mScaledFrameOrder.append(frameNumber);
        return it.value();
    }

    // 解码任务已按当前目标尺寸预缩放的帧：直接复用，GUI 线程不缩放。
    // 目标尺寸变化后 scaledTarget 不匹配，自动回退到下面的 GUI 缩放。
    if (movie) {
        if (auto preScaled = movie->scaledFrameAt(frameNumber, target))
            return *preScaled;
    }

    // 缓存按约 32MB 估算上限：目标尺寸越大能缓存的帧越少（4K 全屏只缓 1 帧，
    // 此时没有多帧缓存收益），避免长动画在缩小播放时额外吃掉与全尺寸帧缓存同量级的内存
    // 乘法与移位在常量表达式内等价折算，但不触发 signed-bitwise 诊断
    constexpr qsizetype kCacheBudgetBytes = static_cast<qsizetype>(32) * 1024 * 1024;
    const qsizetype frameBytes = qMax<qsizetype>(1, static_cast<qsizetype>(target.width()) * target.height() * 4);
    const qsizetype maxFrames = qMax<qsizetype>(1, kCacheBudgetBytes / frameBytes);

    // 有界 LRU：达到上限后只淘汰最旧的一条，不再整表清空
    while (mScaledFrameCache.size() >= maxFrames) {
        if (mScaledFrameOrder.isEmpty()) {
            // 顺序表意外失配时整体失效兜底，避免缓存退化成无界
            clearScaledFrameCache();
            break;
        }
        mScaledFrameCache.remove(mScaledFrameOrder.takeFirst());
    }

    QImage scaled = frame.scaled(target, Qt::KeepAspectRatio,
                                 Qt::SmoothTransformation);
    mScaledFrameCache.insert(frameNumber, scaled);
    mScaledFrameOrder.append(frameNumber);
    return scaled;
}

void ImageViewerV2::clearScaledFrameCache()
{
    mScaledFrameCache.clear();
    mScaledFrameOrder.clear();
}

void ImageViewerV2::nextFrame()
{
    if (!movie)
        return;

    int next = (movie->currentFrameNumber() == movie->frameCount() - 1)
               ? 0 : movie->currentFrameNumber() + 1;
    showAnimationFrame(next);
}

void ImageViewerV2::prevFrame()
{
    if (!movie)
        return;

    int prev = (movie->currentFrameNumber() == 0)
               ? movie->frameCount() - 1 : movie->currentFrameNumber() - 1;
    showAnimationFrame(prev);
}

bool ImageViewerV2::showAnimationFrame(int frame)
{
    if (!movie || frame < 0)
        return false;
    // frameCount() 为 0 表示帧数未知（可读动画），此时不能把第 0 帧判为越界
    const int count = movie->frameCount();
    if (count > 0 && frame >= count)
        return false;

    if (movie->currentFrameNumber() == frame) {
        if (mStartAnimationOnFrameReady) {
            mStartAnimationOnFrameReady = false;
            startAnimation();
        }
        return true;
    }

    if (!movie->jumpToFrame(frame)) {
        // ⭐ 逐帧浏览/暂停期间预解码可能已停手：先唤醒后台解码。
        // 已到末尾时 startDecoding() 不会启动新任务，此时缺帧就是真不可用。
        movie->startDecoding();
        // ⭐ 该帧还在后台解码：稍后再试一次（一次性定时器，不阻塞 GUI）；
        // 捕获动画实例：重试前若已切到别的动画，帧号相同也不能误用
        if (movie->isDecoding()) {
            const std::shared_ptr<ImageAnimated> animation = movie;
            QTimer::singleShot(FRAME_PENDING_RETRY_MS, this, [this, frame, animation]() {
                if (movie == animation && movie->currentFrameNumber() != frame)
                    showAnimationFrame(frame);
            });
        }
        return false;
    }

    emit frameChanged(movie->currentFrameNumber());
    const auto frameImage = movie->getImage();
    if (frameImage)
        setAnimationFrame(*frameImage);
    // 切回动画时首帧已就绪：现在才开始播放计时，避免计时器从旧播放头抢跑
    if (mStartAnimationOnFrameReady) {
        mStartAnimationOnFrameReady = false;
        startAnimation();
    }
    return true;
}

// ============================================================================
// Display Operations
// ============================================================================
void ImageViewerV2::setSourceImage(const QImage& image)
{
    mSourceImage = image;
    mDisplayImage = image;
    mDisplayingScaled = false;
    ++mDisplaySerial;
    invalidateImageTexture();
}

void ImageViewerV2::setAnimationFrame(const QImage& frame)
{
    setSourceImage(frame);
    update();
}

void ImageViewerV2::setAnimationScaledFrame(const QImage& frame)
{
    if (frame.isNull())
        return;
    mDisplayImage = frame;
    mDisplayingScaled = true;
    ++mDisplaySerial;
    invalidateImageTexture();
    update();
}

void ImageViewerV2::showAnimation(const std::shared_ptr<ImageAnimated>& animation)
{
    if (!animation || !animation->isValid())
        return;

    reset();
    movie = animation;
    // ⭐ 后续帧由 startAnimation() 启动后台预解码：GUI 线程不再同步 read()，
    // 帧未就绪时由 onAnimationTimer/showAnimationFrame 稍后重试
    movie->jumpToFrame(0);

    const auto firstFrame = movie->getImage();
    if (firstFrame)
        setSourceImage(*firstFrame);

    emit durationChanged(movie->frameCount());
    emit frameChanged(0);

    updateMinScale();

    applyInitialFit();

    // 初始适配后即可告诉解码任务目标尺寸（缩小播放的帧在后台预缩放）
    if (mScale < 1.0f) {
        const QSize target = scaledSizeR();
        if (target.isValid() && !target.isEmpty())
            movie->setScaleTarget(target);
    } else {
        movie->setScaleTarget(QSize());
    }

    if (movie->currentFrameNumber() == 0) {
        startAnimation();
    } else {
        // 环形缓冲可能已回收首帧（例如切走再切回动画）：先等后台解出首帧，
        // 由 showAnimationFrame 的重试在首帧就绪后启动播放。
        // 不能先启动计时器：它会按切走前的播放头继续请求后续帧，与首帧请求互相覆盖
        mStartAnimationOnFrameReady = true;
        showAnimationFrame(0);
    }
    update();
}

void ImageViewerV2::showImage(const QImage& image)
{
    showImage(QImage(image));
}

void ImageViewerV2::showImage(QImage&& image)
{
    // ⭐ 复用 reset() 清空旧图（含 viewport 位置重置与刷新），避免双份维护分叉
    reset();

    if (image.isNull())
        return;

    mSourceImage = std::move(image);
    mDisplayImage = mSourceImage;
    mDisplayingScaled = false;
    ++mDisplaySerial;
    invalidateImageTexture();

    updateMinScale();

    applyInitialFit();

    requestScaling();
    update();
}

void ImageViewerV2::reset()
{
    // 关图/切图/切动画统一在此作废旧视图状态，挂起的去抖缩放也必须一起取消
    scaleTimer->stop();
    stopPosAnimation();
    // 缩放帧缓存按"当前动画 + 目标尺寸"有效，动画一变即失效
    clearScaledFrameCache();
    mScaledFrameSize = QSize();

    mSourceImage = QImage();
    mDisplayImage = QImage();
    mDisplayingScaled = false;
    mScale = 1.0f;
    mViewCenter = QPointF(0, 0);

    // Invalidate both the current image lifetime and any pending scaler result.
    ++mImageGeneration;
    ++mDisplaySerial;
    invalidatePendingScaling();
    invalidateImageTexture();
    invalidateSourceTexture();

    stopAnimation();
    // 暂停只是挂起任务（保留 reader）；切走必须真正退出任务，
    // 否则单线程池会被挂起的任务占住，下一个动画永远排不到
    if (movie)
        movie->stopDecoding();
    mStartAnimationOnFrameReady = false;
    movie = nullptr;

    update();
}

void ImageViewerV2::closeImage()
{
    reset();
}

bool ImageViewerV2::setScaledImage(const QImage& newFrame, quint64 requestToken)
{
    return setScaledImage(QImage(newFrame), requestToken);
}

bool ImageViewerV2::setScaledImage(QImage&& newFrame, quint64 requestToken)
{
    // A token of 0 means "no request", and a different token means the image or
    // zoom changed while the worker was running: never let that old result
    // overwrite the current picture.
    if (requestToken == 0 || requestToken != mActiveScalingRequest)
        return false;
    if (newFrame.isNull())
        return false;
    if (!movie && newFrame.size() != scaledSizeR())
        return false;

    mDisplayImage = std::move(newFrame);
    mDisplayingScaled = true;
    ++mDisplaySerial;
    invalidateImageTexture();
    update();
    // 缩放帧换入后显示尺寸可能按整数像素变化；通知由几何所有者统一发出，
    // 调用方（ViewerWidget）不需要再补发。
    emit imageGeometryChanged();
    return true;
}

void ImageViewerV2::swapToOriginalImage()
{
    if (!mDisplayingScaled || mSourceImage.isNull())
        return;

    mDisplayImage = mSourceImage;
    mDisplayingScaled = false;
    ++mDisplaySerial;
    invalidateImageTexture();
    update();
}

bool ImageViewerV2::isDisplaying() const
{
    return !mSourceImage.isNull();
}

// ============================================================================
// Scroll Operations
// ============================================================================
void ImageViewerV2::scrollUp()
{
    scroll(0, -DEFAULT_SCROLL_DISTANCE, true);
}

void ImageViewerV2::scrollDown()
{
    scroll(0, DEFAULT_SCROLL_DISTANCE, true);
}

void ImageViewerV2::scrollLeft()
{
    scroll(-DEFAULT_SCROLL_DISTANCE, 0, true);
}

void ImageViewerV2::scrollRight()
{
    scroll(DEFAULT_SCROLL_DISTANCE, 0, true);
}

void ImageViewerV2::scroll(int dx, int dy, bool animated)
{
    if (animated)
        scrollSmooth(dx, dy);
    else
        scrollPrecise(dx, dy);
}

void ImageViewerV2::scrollSmooth(int dx, int dy)
{
    auto updateAnimation = [this](QPropertyAnimation* animation, int current, int delta) {
        if (!delta)
            return;

        int newEnd = current + delta;

        const bool reversed = ((newEnd < current && current < animation->endValue().toInt()) ||
                               (newEnd > current && current > animation->endValue().toInt()));

        if (animation->state() == QAbstractAnimation::Running && !reversed) {
            newEnd = animation->endValue().toInt() + delta;
        }

        animation->stop();
        animation->setStartValue(current);
        animation->setEndValue(newEnd);
        animation->setDuration(ANIMATION_SPEED);
        animation->start();
    };

    if (dx)
        updateAnimation(scrollAnimationX, scrollX(), dx);

    if (dy)
        updateAnimation(scrollAnimationY, scrollY(), dy);

    saveViewportPos();
}


void ImageViewerV2::scrollPrecise(int dx, int dy)
{
    stopPosAnimation();
    mViewCenter.rx() += dx;
    mViewCenter.ry() += dy;
    adjustViewport();
    saveViewportPos();
}

void ImageViewerV2::scrollToX(int x)
{
    mViewCenter.setX(x);
    adjustViewport();
    update();
}

void ImageViewerV2::scrollToY(int y)
{
    mViewCenter.setY(y);
    adjustViewport();
    update();
}

void ImageViewerV2::onScrollTimelineFinished()
{
    saveViewportPos();
}

void ImageViewerV2::stopPosAnimation()
{
    if (scrollAnimationX->state() == QAbstractAnimation::Running)
        scrollAnimationX->stop();
    if (scrollAnimationY->state() == QAbstractAnimation::Running)
        scrollAnimationY->stop();
}

// ============================================================================
// Settings
// ============================================================================
void ImageViewerV2::toggleTransparencyGrid()
{
    transparencyGrid = !transparencyGrid;
    update();
}

void ImageViewerV2::setLoopPlayback(bool mode)
{
    if (movie && mode && loopPlayback != mode)
        startAnimation();
    loopPlayback = mode;
}

void ImageViewerV2::setExpandImage(bool mode)
{
    expandImage = mode;
    updateMinScale();
    mSilentScaleChange = true;
    applyFitMode();
    mSilentScaleChange = false;
    requestScaling();
}

void ImageViewerV2::show()
{
    setMouseTracking(false);
    QWidget::show();
    setMouseTracking(true);
}

void ImageViewerV2::hide()
{
    setMouseTracking(false);
    QWidget::hide();
}

void ImageViewerV2::requestScaling()
{
    if (mSourceImage.isNull())
        return;

    // 本次调用已经给出最终结论：先取消去抖中的旧请求，避免它稍后再回调一次。
    // 后续真实变焦都会经 scheduleScaling() 重新计时，不会丢请求。
    scaleTimer->stop();

    const qreal scale = static_cast<qreal>(mScale);
    // 1:1 直出、放大由 Canvas Painter 直接采样、动画帧有自己的缩放帧流水线：
    // 这三者都不需要后台 CPU 缩放结果，顺手作废在途结果与去重锁存
    if (movie || scale >= DIRECT_DRAW_SCALE) {
        invalidatePendingScaling();
        return;
    }

    // scaledSizeR() 是设备像素：结果 QImage 会按 dpr 显示，
    // 若再乘 dpr，换入时尺寸会放大 dpr 倍且像素数多出 dpr² 倍
    const QSize requested = scaledSizeR();
    if (requested.isEmpty())
        return;
    if (lastRequestedScale > 0 && qFuzzyCompare(1.0 + scale, 1.0 + lastRequestedScale)) {
        // avoid repeated identical scale requests
        return;
    }
    lastRequestedScale = static_cast<float>(scale);
    const quint64 token = invalidateScalingRequests();
    emit scalingRequested(requested, token);
}

quint64 ImageViewerV2::invalidateScalingRequests()
{
    mActiveScalingRequest = ++mScalingRequestSerial;
    return mActiveScalingRequest;
}

void ImageViewerV2::enableDrags()
{
    dragsEnabled = true;
}

void ImageViewerV2::disableDrags()
{
    dragsEnabled = false;
}

// ============================================================================
// Zoom Operations (with common helper)
// ============================================================================
void ImageViewerV2::zoomIn()
{
    adjustZoom(true, false);
}

void ImageViewerV2::zoomInCursor()
{
    adjustZoom(true, true);
}

void ImageViewerV2::zoomOut()
{
    adjustZoom(false, false);
}

void ImageViewerV2::zoomOutCursor()
{
    adjustZoom(false, true);
}

void ImageViewerV2::adjustZoom(bool zoomIn, bool atCursor)
{
    if (atCursor && underMouse())
        setZoomAnchor(mapFromGlobal(cursor().pos()));
    else
        setZoomAnchor(QPointF(width() / 2.0, height() / 2.0));

    const float current = currentScaleInternal();

    float newScale = zoomIn
        ? current * (1.0f + zoomStep)
        : current * (1.0f - zoomStep);

    if (useFixedZoomLevels && !zoomLevels.isEmpty()) [[unlikely]] {
        if (zoomIn) {
            if (current < zoomLevels.first()) {
                newScale = qMin(current * (1.0f + zoomStep), zoomLevels.first());
            } else if (current >= zoomLevels.last()) {
                newScale = current * (1.0f + zoomStep);
            } else {
                auto it = std::upper_bound(zoomLevels.cbegin(), zoomLevels.cend(), current);
                if (it != zoomLevels.cend())
                    newScale = *it;
            }
        } else {
            if (current > zoomLevels.last()) {
                newScale = qMax(zoomLevels.last(), current * (1.0f - zoomStep));
            } else if (current <= zoomLevels.first()) {
                newScale = current * (1.0f - zoomStep);
            } else {
                auto it = std::lower_bound(zoomLevels.cbegin(), zoomLevels.cend(), current);
                if (it != zoomLevels.cbegin())
                    newScale = *std::prev(it);
            }
        }
    }

    zoomAnchored(newScale);

    imageFitMode = FIT_FREE;

    if (mScale == fitWindowScale)
        imageFitMode = FIT_WINDOW;
    else if (mScale == fitWindowStretchScale)
        imageFitMode = FIT_WINDOW_STRETCH;
}

void ImageViewerV2::setZoomAnchor(QPointF viewportPos)
{
    const QPointF scenePos = mapToScene(viewportPos);
    const qreal safeScale = qMax<qreal>(0.0001, mScale);
    zoomAnchor = QPair<QPointF, QPointF>(
        QPointF(scenePos.x() / safeScale, scenePos.y() / safeScale),
        viewportPos
    );
}

void ImageViewerV2::zoomAnchored(float newScale)
{
    const float current = currentScaleInternal();

    if (current == newScale) {
        // 缩放量不变时仍做一次边缘钳制，等价原调用方的 adjustViewport
        centerOn(clampViewportCenter(viewportCenterScene()));
        emit imageGeometryChanged();
        return;
    }

    const QPointF sceneCenter = viewportCenterScene();

    doZoom(newScale, false);

    const QPointF anchorScene(zoomAnchor.first.x() * static_cast<qreal>(mScale),
                              zoomAnchor.first.y() * static_cast<qreal>(mScale));

    const QPointF mapped = mapFromScene(anchorScene);

    const QPointF diff = zoomAnchor.second - mapped;

    // 锚点保持 + 边缘钳制合并为一次 centerOn（原实现由调用方再调 adjustViewport）
    centerOn(clampViewportCenter(sceneCenter - diff));

    // ⭐ 交互变焦（滚轮/触控板/拖动）连续触发：这里只重排去抖定时器，
    // 停顿 80ms 后才请求一次缩放。期间视图用源图纹理采样做近似显示，
    // 不必为每一个中间缩放比例白算一整张图
    scheduleScaling();
    // 等 centerOn() 完成后再通知，保证消费方读到的是最终显示矩形
    emit imageGeometryChanged();
}

void ImageViewerV2::scheduleScaling()
{
    scaleTimer->start();
}

void ImageViewerV2::doZoom(float newScale, bool center)
{
    if (mSourceImage.isNull())
        return;

    newScale = qBound(minScale, newScale, maxScale);

    const float current = currentScaleInternal();
    if (qFuzzyCompare(1.0f + newScale, 1.0f + current))
        return;

    // ✅ 关键：保持当前 scene 中心不变（仅在调用方需要时执行）。
    // 必须在 scale 改变之前计算，否则取到的是缩放后的中心。
    QPointF sceneCenterBefore;
    if (center)
        sceneCenterBefore = viewportCenterScene();

    mScale = newScale;
    swapToOriginalImage();
    // 旧比例/尺寸下的在途结果已无意义；同时清掉去重锁存，否则 80ms 内
    // 回到相同比例时新请求会被 qFuzzyCompare 吞掉，画面卡在近似采样
    invalidatePendingScaling();

    if (center)
        centerOn(sceneCenterBefore);

    update();
    emit scaleChanged(newScale, mSilentScaleChange);
}

// ============================================================================
// Fit Mode Operations
// ============================================================================
void ImageViewerV2::updateFitWindowScale()
{
    if (mSourceImage.isNull())
        return;

    const float scaleFitX = static_cast<float>(width()) * dpr / static_cast<float>(mSourceImage.width());
    const float scaleFitY = static_cast<float>(height()) * dpr / static_cast<float>(mSourceImage.height());

    fitWindowScale = qMin(scaleFitX, scaleFitY);

    if (expandImage && fitWindowScale > expandLimit)
        fitWindowScale = expandLimit;
}

void ImageViewerV2::updateFitWindowStretchScale()
{
    if (mSourceImage.isNull())
        return;

    fitWindowStretchScale = static_cast<float>(height()) * dpr / static_cast<float>(mSourceImage.height());

    if (expandImage && fitWindowStretchScale > expandLimit)
        fitWindowStretchScale = expandLimit;
}

void ImageViewerV2::updateMinScale()
{
    if (mSourceImage.isNull())
        return;

    updateFitWindowScale();
    updateFitWindowStretchScale();

    if (settings->unlockMinZoom()) {
        minScale = static_cast<float>(qMax(10. / mSourceImage.width(), 10. / mSourceImage.height()));
    } else {
        minScale = imageFitsInternal() ? 1.0f : fitWindowScale;
    }

    if (mViewLock != LOCK_NONE && lockedScale < minScale)
        minScale = lockedScale;
}

void ImageViewerV2::fitWidth()
{
    if (mSourceImage.isNull())
        return;

    float scaleX = static_cast<float>(width()) * dpr / static_cast<float>(mSourceImage.width());

    if (!expandImage && scaleX > 1.0f)
        scaleX = 1.0f;
    if (scaleX > expandLimit)
        scaleX = expandLimit;

    if (currentScaleInternal() != scaleX) {
        swapToOriginalImage();
        doZoom(scaleX);
    }

    // 合并原 centerIfNecessary + 顶部对齐 + snapToEdges 的三次 centerOn 为一次，
    // 每次 centerOn 都会更新视图中心并触发重绘；先算出目标中心再统一钳制，
    // 最终位置与原实现完全一致
    const QRectF img = imageRectScene();
    const int viewportW = width();
    const int viewportH = height();

    QPointF center = viewportCenterScene();
    if (qRound(img.width()) <= viewportW)
        center.setX(img.center().x());
    // 高度判断与 viewport 同为逻辑像素（scene 尺寸）：
    // scaledSizeR() 是设备像素，直接比较在 HiDPI 下会把本可垂直容纳的图误判为超高
    if (qRound(img.height()) <= viewportH)
        center.setY(img.center().y());
    else
        center.setY(0);

    centerOn(snappedCenter(center));
}

void ImageViewerV2::fitWindow()
{
    if (mSourceImage.isNull())
        return;

    if (imageFitsInternal() && !expandImage) {
        fitNormal();
    } else {
        if (currentScaleInternal() != fitWindowScale) {
            swapToOriginalImage();
            doZoom(fitWindowScale);
        }
        // QGraphicsView scrollbar workaround is no longer needed: the view center
        // is a plain value now, so centering can happen immediately.
        centerOnPixmap();
    }
}

void ImageViewerV2::fitNormal()
{
    fitFree(1.0f);
}

void ImageViewerV2::fitWindowStretch()
{
    if (mSourceImage.isNull())
        return;

    updateFitWindowStretchScale();

    if (currentScaleInternal() != fitWindowStretchScale) {
        swapToOriginalImage();
        doZoom(fitWindowStretchScale);
    }

    centerOnPixmap();
}

void ImageViewerV2::fitFree(float scale)
{
    if (mSourceImage.isNull())
        return;

    if (focusIn1to1 == FOCUS_TOP) {
        doZoom(scale);

        // 与原逻辑一致：居中 + 可选顶部对齐后统一钳制，合并为单次 centerOn
        const QRectF img = imageRectScene();
        const int viewportH = height();

        QPointF center = viewportCenterScene();
        if (qRound(img.width()) <= width())
            center.setX(img.center().x());
        // 高度判断与 viewport 同为逻辑像素（scene 尺寸），见 fitWidth() 中的说明
        if (qRound(img.height()) <= viewportH)
            center.setY(img.center().y());
        else {
            center.setX(img.center().x());
            center.setY(0);
        }

        centerOn(snappedCenter(center));
    } else {
        if (focusIn1to1 == FOCUS_CENTER)
            setZoomAnchor(QPointF(width() / 2.0, height() / 2.0));
        else
            setZoomAnchor(mapFromGlobal(cursor().pos()));

        zoomAnchored(scale);
    }
}

void ImageViewerV2::applyInitialFit()
{
    // 打开图片后的自动适配属于非交互缩放：期间 scaleChanged 标记 silent，
    // 缩放指示器据此只同步数值、不触发淡入淡出
    mSilentScaleChange = true;

    if (!keepFitMode || imageFitMode == FIT_FREE)
        imageFitMode = imageFitModeDefault;

    const bool lockedView = (mViewLock != LOCK_NONE);
    if (!lockedView) {
        applyFitMode();
    } else {
        imageFitMode = FIT_FREE;
        fitFree(lockedScale);
        if (mViewLock == LOCK_ALL)
            applySavedViewportPos();
    }

    mSilentScaleChange = false;
    // applyFitMode() 已自行通知；锁定视图路径绕过它，且 applySavedViewportPos()
    // 之后几何才最终稳定，这里补发一次。
    if (lockedView)
        emit imageGeometryChanged();
}

void ImageViewerV2::applyFitMode()
{
    switch (imageFitMode) {
        case FIT_ORIGINAL:       fitNormal(); break;
        case FIT_WIDTH:          fitWidth(); break;
        case FIT_WINDOW:         fitWindow(); break;
        case FIT_WINDOW_STRETCH: fitWindowStretch(); break;
        default: break;
    }
    // fit*() 内部可能只调整 centerOn，FIT_FREE 甚至不改变缩放；
    // 统一在这里等几何稳定后通知
    emit imageGeometryChanged();
}

void ImageViewerV2::setFitOriginal()
{
    setFitModeImpl(FIT_ORIGINAL);
}

void ImageViewerV2::setFitWidth()
{
    setFitModeImpl(FIT_WIDTH);
}

void ImageViewerV2::setFitWindow()
{
    setFitModeImpl(FIT_WINDOW);
}

void ImageViewerV2::setFitWindowStretch()
{
    setFitModeImpl(FIT_WINDOW_STRETCH);
}

void ImageViewerV2::centerOnPixmap()
{
    if (mSourceImage.isNull())
        return;

    const QRectF img = imageRectScene();
    centerOn(img.center());
}

QPointF ImageViewerV2::snappedCenter(QPointF center) const
{
    const QRectF img = imageRectScene();

    // 视口尺寸直接用控件逻辑像素：本类从不设置视图变换，缩放只作用于图片矩形。
    // 用按 topLeft/bottomRight 取角的矩形反查会得到 width()-1（bottomRight 含
    // 边界），贴左/上边时算出的可滚动范围偏小，边缘会留下 1px 缝。
    const qreal vW = static_cast<qreal>(width());
    const qreal vH = static_cast<qreal>(height());

    // 贴边：以传入的目标中心为基准计算最终 vport，钳制到图片边缘内
    if (img.width() > vW) {
        if (img.left() > center.x() - vW / 2.0)
            center.rx() += img.left() - (center.x() - vW / 2.0);
        else if (img.right() < center.x() + vW / 2.0)
            center.rx() += img.right() - (center.x() + vW / 2.0);
    }

    if (img.height() > vH) {
        if (img.top() > center.y() - vH / 2.0)
            center.ry() += img.top() - (center.y() - vH / 2.0);
        else if (img.bottom() < center.y() + vH / 2.0)
            center.ry() += img.bottom() - (center.y() + vH / 2.0);
    }

    return center;
}

QPointF ImageViewerV2::clampViewportCenter(QPointF center) const
{
    if (mSourceImage.isNull())
        return center;

    const QRectF img = imageRectScene();
    const int viewportW = width();
    const int viewportH = height();

    // 居中优先（与 centerIfNecessary 判断条件一致）
    if (qRound(img.width()) <= viewportW)
        center.setX(img.center().x());
    if (qRound(img.height()) <= viewportH)
        center.setY(img.center().y());

    return snappedCenter(center);
}

void ImageViewerV2::adjustViewport()
{
    if (mSourceImage.isNull())
        return;

    const QPointF centerTarget = viewportCenterScene();
    centerOn(clampViewportCenter(centerTarget));

    // centerOn() 用 QPointF::operator== 判断是否需要重绘，而 Qt 6.9 起该比较
    // 是模糊相等：调用方先直接改 mViewCenter、再由本函数反查中心时，
    // viewportCenterScene() 的浮点往返误差会被判成“没变”，centerOn() 提前
    // 返回，不触发重绘。鼠标拖动走 scrollPrecise()、触控板走
    // handleTrackpadScroll()，两者都只经过这里，画面会停在旧中心；滚轮和
    // 方向键另有 update() 所以看起来正常。这里统一补一次重绘：update() 只
    // 置脏标记，连续鼠标事件会合并为一帧，不增加实际绘制次数。
    update();
}

QPointF ImageViewerV2::viewportCenterScene() const
{
    // mViewCenter 以控件宽高的一半为视口中心（800 -> 400），
    // 而 QRect::center() 在偶数尺寸下返回 (w-1)/2（399）。
    // 若用后者反查 scene 坐标，每次都会把视图向左上回移 1px：拖动平移时
    // 每个鼠标事件丢 1px，纵向拖动还会让横向自己漂移。
    // 用浮点半宽（而非 width()/2 的整数除法）反查，奇数尺寸下也不会留下
    // 0.5px 偏差，与 mapToScene()/mapFromScene() 的定义严格互逆。
    return mapToScene(QPointF(width() / 2.0, height() / 2.0));
}

// ============================================================================
// View Lock Operations
// ============================================================================
void ImageViewerV2::toggleLockZoom()
{
    if (!isDisplaying())
        return;

    if (mViewLock != LOCK_ZOOM) {
        mViewLock = LOCK_ZOOM;
        lockZoom();
    } else {
        mViewLock = LOCK_NONE;
    }
}

bool ImageViewerV2::lockZoomEnabled() const
{
    return (mViewLock == LOCK_ZOOM);
}

void ImageViewerV2::lockZoom()
{
    lockedScale = mScale;
    imageFitMode = FIT_FREE;
    saveViewportPos();
}

void ImageViewerV2::toggleLockView()
{
    if (!isDisplaying())
        return;

    if (mViewLock != LOCK_ALL) {
        mViewLock = LOCK_ALL;
        lockZoom();
        saveViewportPos();
    } else {
        mViewLock = LOCK_NONE;
    }
}

bool ImageViewerV2::lockViewEnabled() const
{
    return (mViewLock == LOCK_ALL);
}

void ImageViewerV2::saveViewportPos()
{
    if (mViewLock != LOCK_ALL)
        return;

    const QRectF itemRect = imageRectScene();
    if (itemRect.width() <= 0.0 || itemRect.height() <= 0.0)
        return;

    const QPointF sceneCenter = viewportCenterScene();

    savedViewportPos.setX(qBound(
        0.0,
        (sceneCenter.x() - itemRect.left()) / itemRect.width(),
        1.0));

    savedViewportPos.setY(qBound(
        0.0,
        (sceneCenter.y() - itemRect.top()) / itemRect.height(),
        1.0));
}

void ImageViewerV2::applySavedViewportPos()
{
    const QRectF itemRect = imageRectScene();
    if (itemRect.width() <= 0.0 || itemRect.height() <= 0.0)
        return;

    const QPointF newScenePos(
        itemRect.left() + itemRect.width() * savedViewportPos.x(),
        itemRect.top() + itemRect.height() * savedViewportPos.y()
    );

    centerOn(newScenePos);
    adjustViewport();
}

// ============================================================================
// Mouse Event Handlers
// ============================================================================
void ImageViewerV2::mousePressEvent(QMouseEvent* event)
{
    if (mSourceImage.isNull()) {
        QWidget::mousePressEvent(event);
        return;
    }

    mouseMoveStartPos = event->pos();
    mousePressPos = mouseMoveStartPos;

    // 拖拽/平移期间缩放与视口均不变，手势开始时预计算一次，避免每次 move 重复计算
    scaledImageFitsCache = scaledImageFits();

    if (event->button() & Qt::RightButton) {
        setZoomAnchor(event->pos());
    } else {
        QWidget::mousePressEvent(event);
    }
}

void ImageViewerV2::mouseMoveEvent(QMouseEvent* event)
{
    QWidget::mouseMoveEvent(event);

    if (mSourceImage.isNull() || mouseInteraction == MOUSE_DRAG || mouseInteraction == MOUSE_WHEEL_ZOOM)
        return;

    if (event->buttons() & Qt::LeftButton) {
        if (mouseInteraction == MOUSE_NONE) {
            if (scaledImageFitsCache) {
                if (dragsEnabled)
                    mouseInteraction = MOUSE_DRAG_BEGIN;
            } else {
                mouseInteraction = MOUSE_PAN;
                if (cursor().shape() != Qt::ClosedHandCursor)
                    setCursor(Qt::ClosedHandCursor);
            }
        }

        if (mouseInteraction == MOUSE_DRAG_BEGIN) {
            if ((std::abs(mousePressPos.x() - event->pos().x()) > dragThreshold) ||
                (std::abs(mousePressPos.y() - event->pos().y()) > dragThreshold)) {
                mouseInteraction = MOUSE_NONE;
                emit draggedOut();
            }
        }

        if (mouseInteraction == MOUSE_PAN) {
            mousePan(event);
        }
        return;
    }

    if (event->buttons() & Qt::RightButton) {
        if (mouseInteraction == MOUSE_ZOOM ||
            static_cast<float>(std::abs(mousePressPos.y() - event->pos().y())) >
                static_cast<float>(zoomThreshold) / dpr) {
            if (cursor().shape() != Qt::SizeVerCursor)
                setCursor(Qt::SizeVerCursor);

            mouseInteraction = MOUSE_ZOOM;

            mouseMoveZoom(event);
        }
        return;
    }

    event->ignore();
}

void ImageViewerV2::mouseReleaseEvent(QMouseEvent* event)
{
    unsetCursor();

    if (mSourceImage.isNull() || mouseInteraction == MOUSE_NONE) {
        QWidget::mouseReleaseEvent(event);
        event->ignore();
    }

    mouseInteraction = MOUSE_NONE;
}

void ImageViewerV2::mousePan(QMouseEvent* event)
{
    if (scaledImageFitsCache)
        return;

    mouseMoveStartPos -= event->pos();
    scroll(mouseMoveStartPos.x(), mouseMoveStartPos.y(), false);
    mouseMoveStartPos = event->pos();
    saveViewportPos();
}

void ImageViewerV2::mouseMoveZoom(QMouseEvent* event)
{
    const float stepMultiplier = 0.003f;
    int moveDistance = mouseMoveStartPos.y() - event->pos().y();
    float newScale = currentScaleInternal() * (1.0f + stepMultiplier * static_cast<float>(moveDistance) * dpr);
    mouseMoveStartPos = event->pos();
    imageFitMode = FIT_FREE;

    zoomAnchored(newScale);

    if (mScale == fitWindowScale)
        imageFitMode = FIT_WINDOW;
    else if (mScale == fitWindowStretchScale)
        imageFitMode = FIT_WINDOW_STRETCH;
}

void ImageViewerV2::wheelEvent(QWheelEvent* event)
{
#ifdef __APPLE__
    if (event->phase() == Qt::ScrollBegin || event->phase() == Qt::ScrollEnd) {
        event->accept();
        return;
    }
#endif

    if (event->buttons() & Qt::RightButton) {
        handleWheelZoom(event);
        return;
    }

    if (event->modifiers() != Qt::NoModifier) {
        event->ignore();
        QWidget::wheelEvent(event);
        return;
    }

    QPoint angleDelta = event->angleDelta();

    bool isWheel = true;
    if (trackpadDetection) {
        if (wayland)
            isWheel = (event->phase() == Qt::NoScrollPhase);
        else
            isWheel = angleDelta.y() &&
                      (std::abs(angleDelta.y()) >= 120 &&
                      !(angleDelta.y() % 60)) &&
                      lastTouchpadScroll.elapsed() > 250;
    }

    if (!isWheel) {
        handleTrackpadScroll(event);
    } else if (settings->imageScrolling() == SCROLL_BY_TRACKPAD_AND_WHEEL) {
        handleMouseWheelScroll(event);
    } else {
        event->ignore();
        QWidget::wheelEvent(event);
    }

    saveViewportPos();
}

void ImageViewerV2::handleWheelZoom(QWheelEvent* event)
{
    event->accept();
    mouseInteraction = MOUSE_WHEEL_ZOOM;
    int delta = event->angleDelta().ry();
    if (delta > 0)
        zoomInCursor();
    else if (delta < 0)
        zoomOutCursor();
}

void ImageViewerV2::handleTrackpadScroll(QWheelEvent* event)
{
    lastTouchpadScroll.restart();
    event->accept();

    if (settings->imageScrolling() != SCROLL_NONE) {
        stopPosAnimation();
        const QPoint pixelDelta = event->pixelDelta();
        const QPoint angleDelta = event->angleDelta();
        const int dx = qAbs(angleDelta.x()) > qAbs(pixelDelta.x()) ? angleDelta.x() : pixelDelta.x();
        const int dy = qAbs(angleDelta.y()) > qAbs(pixelDelta.y()) ? angleDelta.y() : pixelDelta.y();

        // Scrollbars used to provide this translation; move the view center
        // directly now (same sign as the old scrollbar delta).
        mViewCenter.rx() -= dx * TRACKPAD_SCROLL_MULTIPLIER;
        mViewCenter.ry() -= dy * TRACKPAD_SCROLL_MULTIPLIER;

        adjustViewport();
    }
}

void ImageViewerV2::handleMouseWheelScroll(QWheelEvent* event)
{
    const QRectF imgRect = scaledRectR();
    int delta = event->angleDelta().y();

    if ((delta < 0 && imgRect.bottom() > height() + 2) ||
        (delta > 0 && imgRect.top() < -2)) {
        event->accept();
        scroll(0, qRound(-delta * WHEEL_SCROLL_MULTIPLIER * settings->mouseScrollingSpeed()), true);
    } else {
        event->ignore();
    }
}

void ImageViewerV2::resizeEvent(QResizeEvent* event)
{
    QCanvasPainterWidget::resizeEvent(event);
    mousePressPos = mapFromGlobal(cursor().pos());

    if (parentWidget() && parentWidget()->isVisible()) {
        stopPosAnimation();
        updateMinScale();

        const bool viewOnly = (imageFitMode == FIT_FREE || imageFitMode == FIT_ORIGINAL);
        if (viewOnly) {
            adjustViewport();
        } else {
            mSilentScaleChange = true;
            applyFitMode();
            mSilentScaleChange = false;
        }

        update();

        scheduleScaling();

        saveViewportPos();
        // applyFitMode() 已通知；FIT_FREE / FIT_ORIGINAL 不经过它。
        // 即使 centerOn 没有移动，viewport 尺寸变化本身也会改变显示矩形。
        if (viewOnly)
            emit imageGeometryChanged();
    }
}

void ImageViewerV2::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);

    if (!qFuzzyCompare(1.0f + dpr, 1.0f + static_cast<float>(devicePixelRatioF())))
        onDPRChanged();

    // If the initial scale request was emitted while the window was still
    // hidden, Core may have skipped it. Show is the first point where a CPU
    // downscale request can be started; otherwise the full image stays sampled
    // by the GPU until the user changes zoom.
    if (!mSourceImage.isNull() && !movie && !mDisplayingScaled && mScale < 1.0f) {
        QTimer::singleShot(0, this, [this]() {
            if (!mSourceImage.isNull() && !movie && !mDisplayingScaled && mScale < 1.0f) {
                lastRequestedScale = -1.0f;
                requestScaling();
            }
        });
    }

    // 延迟执行 FIT_ORIGINAL 计算，避免嵌套事件循环和潜在的性能/递归问题。
    // 这和原来的 processEvents 目的一致：在控件显示后再重新布局/缩放。
    if (imageFitMode == FIT_ORIGINAL) {
        QTimer::singleShot(0, this, [this]() {
            if (imageFitMode == FIT_ORIGINAL) {
                mSilentScaleChange = true;
                applyFitMode();
                mSilentScaleChange = false;
            }
        });
    }
}

// ============================================================================
// Geometry helpers (replace QGraphicsScene / QGraphicsPixmapItem)
// ============================================================================
QSizeF ImageViewerV2::sourceLogicalSize() const
{
    if (mSourceImage.isNull())
        return QSizeF();
    const qreal imageDpr = qMax<qreal>(0.0001, static_cast<qreal>(dpr));
    return QSizeF(static_cast<qreal>(mSourceImage.width()) / imageDpr,
                  static_cast<qreal>(mSourceImage.height()) / imageDpr);
}

QSizeF ImageViewerV2::displayedLogicalSize() const
{
    // 统一无图契约：scaledRectR()/imageRectViewport() 在无源图时必须为空。
    if (mSourceImage.isNull())
        return QSizeF(0, 0);

    if (mDisplayingScaled && !mDisplayImage.isNull()) {
        const qreal imageDpr = qMax<qreal>(0.0001, static_cast<qreal>(dpr));
        return QSizeF(static_cast<qreal>(mDisplayImage.width()) / imageDpr,
                      static_cast<qreal>(mDisplayImage.height()) / imageDpr);
    }

    const QSizeF source = sourceLogicalSize();
    const qreal scale = static_cast<qreal>(mScale);
    return QSizeF(source.width() * scale, source.height() * scale);
}

QRectF ImageViewerV2::imageRectScene() const
{
    const QSizeF imageSize = displayedLogicalSize();
    return QRectF(QPointF(0, 0), imageSize);
}

QRectF ImageViewerV2::viewportRectF() const
{
    return QRectF(0, 0, width(), height());
}

QPointF ImageViewerV2::mapToScene(QPoint viewportPos) const
{
    return mapToScene(QPointF(viewportPos));
}

QPointF ImageViewerV2::mapToScene(QPointF viewportPos) const
{
    return QPointF(mViewCenter.x() + viewportPos.x() - width() / 2.0,
                   mViewCenter.y() + viewportPos.y() - height() / 2.0);
}

QPointF ImageViewerV2::mapFromScene(QPointF scenePos) const
{
    return QPointF(width() / 2.0 + scenePos.x() - mViewCenter.x(),
                   height() / 2.0 + scenePos.y() - mViewCenter.y());
}

QRectF ImageViewerV2::imageRectViewport() const
{
    const QSizeF imageSize = displayedLogicalSize();
    if (imageSize.isEmpty())
        return QRectF();
    return QRectF(mapFromScene(QPointF(0, 0)), imageSize);
}

void ImageViewerV2::centerOn(QPointF scenePos)
{
    if (mViewCenter == scenePos)
        return;
    mViewCenter = scenePos;
    update();
    // 平移/滚动只改变 mViewCenter，同样会移动 imageRectViewport()。
    // 在这里统一通知；缩放/fit 路径会在最终状态再补发一次，消费方需容忍重复。
    emit imageGeometryChanged();
}

void ImageViewerV2::centerOn(qreal x, qreal y)
{
    centerOn(QPointF(x, y));
}

// ============================================================================
// Query Methods
// ============================================================================
ImageFitMode ImageViewerV2::fitMode() const
{
    return imageFitMode;
}

bool ImageViewerV2::scaledImageFits() const
{
    if (mSourceImage.isNull())
        return true;

    // scaledSizeR() 与 imageFitsInternal() 同为设备像素口径：
    // viewport 是逻辑像素，需乘 dpr 换算，否则 HiDPI 下会误判"图放不下"
    const QSize sz = scaledSizeR();
    return (sz.width() <= static_cast<int>(static_cast<float>(width()) * dpr) &&
            sz.height() <= static_cast<int>(static_cast<float>(height()) * dpr));
}

QWidget* ImageViewerV2::widget()
{
    return this;
}

bool ImageViewerV2::hasAnimation() const
{
    return (movie != nullptr);
}

QSize ImageViewerV2::scaledSizeR() const
{
    if (mSourceImage.isNull())
        return QSize(0, 0);

    const float s = currentScaleInternal();
    return QSize(qRound(static_cast<float>(mSourceImage.width()) * s),
                 qRound(static_cast<float>(mSourceImage.height()) * s));
}

QRectF ImageViewerV2::scaledRectR() const
{
    // 返回与绘制完全一致的浮点矩形（Widget 逻辑像素）。几何消费方
    // （如裁剪遮罩）需要整数像素时再自行向外取整，避免提前取整引入
    // 子像素误差。imageRectViewport() 在无图时已经返回空矩形。
    return imageRectViewport();
}

QSize ImageViewerV2::sourceSize() const
{
    if (mSourceImage.isNull())
        return QSize(0, 0);
    return mSourceImage.size();
}
