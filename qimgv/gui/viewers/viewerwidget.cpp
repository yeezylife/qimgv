/*
 * This widget combines ImageViewer / VideoPlayer.
 * Only one is displayed at a time.
 */

#include "viewerwidget.h"
#include "sourcecontainers/imageanimated.h"

ViewerWidget::ViewerWidget(QWidget *parent)
    : FloatingWidgetContainer(parent),
      imageViewer(nullptr),
      videoPlayer(nullptr),
      contextMenu(nullptr),
      currentWidget(UNSET),
      mInteractionEnabled(false),
      mWaylandCursorWorkaround(false),
      mIsFullscreen(false)
{
    setAttribute(Qt::WA_TranslucentBackground, true);
    setMouseTracking(true);
#ifdef Q_OS_LINUX
    // we cant check cursor position on wayland until the mouse is moved
    // use this to skip cursor check once
    if(qgetenv("XDG_SESSION_TYPE") == "wayland")
        mWaylandCursorWorkaround = true;
#endif
    layout = new QVBoxLayout();
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    this->setLayout(layout);

    imageViewer = new ImageViewerV2(this);
    layout->addWidget(imageViewer);
    imageViewer->hide();

    connect(imageViewer, &ImageViewerV2::scalingRequested, this, &ViewerWidget::scalingRequested);
    connect(imageViewer, &ImageViewerV2::scaleChanged, this, &ViewerWidget::onScaleChanged);
    // 几何刷新与 scaleChanged 解耦：DPI/resize/平移变化不一定改变 mScale
    connect(imageViewer, &ImageViewerV2::imageGeometryChanged, this, &ViewerWidget::imageGeometryChanged);
    connect(imageViewer, &ImageViewerV2::playbackFinished, this, &ViewerWidget::onAnimationPlaybackFinished);
    connect(this, &ViewerWidget::toggleTransparencyGrid, imageViewer, &ImageViewerV2::toggleTransparencyGrid);

    videoPlayer = new VideoPlayerInitProxy(this);
    layout->addWidget(videoPlayer);
    videoPlayer->hide();
    videoControls = std::make_unique<VideoControlsProxyWrapper>(this);

    // tmp no wrapper
    zoomIndicator = std::make_unique<ZoomIndicatorOverlayProxy>(this);
    clickZoneOverlay = new ClickZoneOverlay(this);

    connect(videoPlayer, &VideoPlayer::playbackFinished, this, &ViewerWidget::onVideoPlaybackFinished);
    connect(videoPlayer, &VideoPlayer::playbackError, this, &ViewerWidget::playbackError);

    connect(videoControls.get(), &VideoControlsProxyWrapper::seekBackward,  this, &ViewerWidget::seekBackward);
    connect(videoControls.get(), &VideoControlsProxyWrapper::seekForward, this, &ViewerWidget::seekForward);
    connect(videoControls.get(), &VideoControlsProxyWrapper::seek,      this, &ViewerWidget::seek);

    enableImageViewer();
    setInteractionEnabled(true);

    connect(&cursorTimer, &QTimer::timeout, this, &ViewerWidget::hideCursor);

    connect(settings, &Settings::settingsChanged, this, &ViewerWidget::readSettings);
    readSettings();
}

QRectF ViewerWidget::imageRect() {
    if(imageViewer && currentWidget == IMAGEVIEWER)
        return imageViewer->scaledRectR();
    return QRectF();
}

QSize ViewerWidget::sourceSize() {
    if(currentWidget == IMAGEVIEWER)
        return imageViewer->sourceSize();
    return QSize(0,0);
}

// hide videoPlayer, show imageViewer
void ViewerWidget::enableImageViewer() {
    if(currentWidget == IMAGEVIEWER)
        return;

    disableVideoPlayer();

    videoControls->setMode(PLAYBACK_ANIMATION);

    // 防止重复连接（Qt::UniqueConnection）
    connect(imageViewer, &ImageViewerV2::durationChanged,
            videoControls.get(), &VideoControlsProxyWrapper::setPlaybackDuration,
            Qt::UniqueConnection);

    connect(imageViewer, &ImageViewerV2::frameChanged,
            videoControls.get(), &VideoControlsProxyWrapper::setPlaybackPosition,
            Qt::UniqueConnection);

    connect(imageViewer, &ImageViewerV2::animationPaused,
            videoControls.get(), &VideoControlsProxyWrapper::onPlaybackPaused,
            Qt::UniqueConnection);

    imageViewer->show();
    currentWidget = IMAGEVIEWER;
}

// hide imageViewer, show videoPlayer
void ViewerWidget::enableVideoPlayer() {
    if(currentWidget == VIDEOPLAYER)
        return;

    disableImageViewer();

    videoControls->setMode(PLAYBACK_VIDEO);

    connect(videoPlayer, &VideoPlayer::durationChanged,
            videoControls.get(), &VideoControlsProxyWrapper::setPlaybackDuration,
            Qt::UniqueConnection);

    connect(videoPlayer, &VideoPlayer::positionChanged,
            videoControls.get(), &VideoControlsProxyWrapper::setPlaybackPosition,
            Qt::UniqueConnection);

    connect(videoPlayer, &VideoPlayer::videoPaused,
            videoControls.get(), &VideoControlsProxyWrapper::onPlaybackPaused,
            Qt::UniqueConnection);

    videoPlayer->show();
    currentWidget = VIDEOPLAYER;
}

void ViewerWidget::disableImageViewer() {
    if(currentWidget == IMAGEVIEWER) {
        currentWidget = UNSET;
        imageViewer->closeImage();
        imageViewer->hide();
        zoomIndicator->hide();
        disconnect(imageViewer, &ImageViewerV2::durationChanged, videoControls.get(), &VideoControlsProxyWrapper::setPlaybackDuration);
        disconnect(imageViewer, &ImageViewerV2::frameChanged,    videoControls.get(), &VideoControlsProxyWrapper::setPlaybackPosition);
        disconnect(imageViewer, &ImageViewerV2::animationPaused, videoControls.get(), &VideoControlsProxyWrapper::onPlaybackPaused);
    }
}

void ViewerWidget::disableVideoPlayer() {
    if(currentWidget == VIDEOPLAYER) {
        currentWidget = UNSET;
        //videoControls->hide();
        disconnect(videoPlayer, &VideoPlayer::durationChanged, videoControls.get(), &VideoControlsProxyWrapper::setPlaybackDuration);
        disconnect(videoPlayer, &VideoPlayer::positionChanged, videoControls.get(), &VideoControlsProxyWrapper::setPlaybackPosition);
        disconnect(videoPlayer, &VideoPlayer::videoPaused,     videoControls.get(), &VideoControlsProxyWrapper::onPlaybackPaused);
        videoPlayer->setPaused(true);
        // even after calling hide() the player sends a few video frames
        // which paints over the imageviewer, causing corruption
        // so we do not HIDE it, but rather just cover it by imageviewer's widget
        // seems to work fine, might even feel a bit snappier
        if(!videoPlayer->isInitialized())
            videoPlayer->hide();
    }
}

void ViewerWidget::onScaleChanged(qreal scale, bool silent) {
    zoomIndicator->setScale(scale);   // 始终同步比例数值
    if(scale == 1.0f) {
        zoomIndicator->hide();
        return;
    }
    if(settings->zoomIndicatorMode() == ZoomIndicatorMode::INDICATOR_ENABLED) {
        zoomIndicator->show();
    } else if(settings->zoomIndicatorMode() == ZoomIndicatorMode::INDICATOR_AUTO && !silent) {
        // 打开图片/窗口缩放等非交互适配不闪动，仅由用户主动缩放才淡入淡出
        zoomIndicator->show(1500);
    }
}

void ViewerWidget::onVideoPlaybackFinished() {
    if(currentWidget == VIDEOPLAYER)
        emit playbackFinished();
}

void ViewerWidget::onAnimationPlaybackFinished() {
    if(currentWidget == IMAGEVIEWER)
        emit playbackFinished();
}

void ViewerWidget::setInteractionEnabled(bool mode) {
    if(mInteractionEnabled == mode)
        return;
    mInteractionEnabled = mode;
    if(mInteractionEnabled) {
        connect(this, &ViewerWidget::toggleLockZoom, imageViewer, &ImageViewerV2::toggleLockZoom);
        connect(this, &ViewerWidget::toggleLockView, imageViewer, &ImageViewerV2::toggleLockView);
        connect(this, &ViewerWidget::zoomIn,         imageViewer, &ImageViewerV2::zoomIn);
        connect(this, &ViewerWidget::zoomOut,        imageViewer, &ImageViewerV2::zoomOut);
        connect(this, &ViewerWidget::zoomInCursor,   imageViewer, &ImageViewerV2::zoomInCursor);
        connect(this, &ViewerWidget::zoomOutCursor,  imageViewer, &ImageViewerV2::zoomOutCursor);
        connect(this, &ViewerWidget::scrollUp,       imageViewer, &ImageViewerV2::scrollUp);
        connect(this, &ViewerWidget::scrollDown,     imageViewer, &ImageViewerV2::scrollDown);
        connect(this, &ViewerWidget::scrollLeft,     imageViewer, &ImageViewerV2::scrollLeft);
        connect(this, &ViewerWidget::scrollRight,    imageViewer, &ImageViewerV2::scrollRight);
        connect(this, &ViewerWidget::fitWindow,      imageViewer, &ImageViewerV2::setFitWindow);
        connect(this, &ViewerWidget::fitWidth,       imageViewer, &ImageViewerV2::setFitWidth);
        connect(this, &ViewerWidget::fitOriginal,    imageViewer, &ImageViewerV2::setFitOriginal);
        connect(this, &ViewerWidget::fitWindowStretch, imageViewer, &ImageViewerV2::setFitWindowStretch);
        connect(imageViewer, &ImageViewerV2::draggedOut, this, &ViewerWidget::draggedOut);
        imageViewer->setAttribute(Qt::WA_TransparentForMouseEvents, false);
    } else {
        disconnect(this, &ViewerWidget::zoomIn,        imageViewer, &ImageViewerV2::zoomIn);
        disconnect(this, &ViewerWidget::zoomOut,       imageViewer, &ImageViewerV2::zoomOut);
        disconnect(this, &ViewerWidget::zoomInCursor,  imageViewer, &ImageViewerV2::zoomInCursor);
        disconnect(this, &ViewerWidget::zoomOutCursor, imageViewer, &ImageViewerV2::zoomOutCursor);
        disconnect(this, &ViewerWidget::scrollUp,      imageViewer, &ImageViewerV2::scrollUp);
        disconnect(this, &ViewerWidget::scrollDown,    imageViewer, &ImageViewerV2::scrollDown);
        disconnect(this, &ViewerWidget::scrollLeft,    imageViewer, &ImageViewerV2::scrollLeft);
        disconnect(this, &ViewerWidget::scrollRight,   imageViewer, &ImageViewerV2::scrollRight);
        disconnect(this, &ViewerWidget::fitWindow,     imageViewer, &ImageViewerV2::setFitWindow);
        disconnect(this, &ViewerWidget::fitWidth,      imageViewer, &ImageViewerV2::setFitWidth);
        disconnect(this, &ViewerWidget::fitOriginal,   imageViewer, &ImageViewerV2::setFitOriginal);
        disconnect(this, &ViewerWidget::fitWindowStretch, imageViewer, &ImageViewerV2::setFitWindowStretch);
        disconnect(imageViewer, &ImageViewerV2::draggedOut, this, &ViewerWidget::draggedOut);
        imageViewer->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        hideContextMenu();
    }
}

bool ViewerWidget::interactionEnabled() {
    return mInteractionEnabled;
}

bool ViewerWidget::showImage(const QImage& image) {
    if(image.isNull())
        return false;
    stopPlayback();
    videoControls->hide();
    enableImageViewer();
    imageViewer->showImage(image);
    hideCursorTimed(false);
    return true;
}

bool ViewerWidget::showAnimation(const std::shared_ptr<ImageAnimated>& image) {
    if(!image)
        return false;
    stopPlayback();
    enableImageViewer();
    imageViewer->showAnimation(image);
    hideCursorTimed(false);
    return true;
}

bool ViewerWidget::showVideo(QString file) {
    stopPlayback();
    enableVideoPlayer();
    videoPlayer->showVideo(std::move(file));
    hideCursorTimed(false);
    return true;
}

void ViewerWidget::stopPlayback() {
    if(currentWidget == IMAGEVIEWER && imageViewer->hasAnimation())
        imageViewer->stopAnimation();
    if(currentWidget == VIDEOPLAYER) {
        // stopping is visibly slower
        //videoPlayer->stop();
        videoPlayer->setPaused(true);
    }
}

void ViewerWidget::startPlayback() {
    if(currentWidget == IMAGEVIEWER && imageViewer->hasAnimation())
        imageViewer->startAnimation();
    if(currentWidget == VIDEOPLAYER) {
        // stopping is visibly slower
        //videoPlayer->stop();
        videoPlayer->setPaused(false);
    }
}

void ViewerWidget::resumeAnimation() {
    if(currentWidget == IMAGEVIEWER && imageViewer->hasAnimation())
        imageViewer->resumeAnimation();
}

void ViewerWidget::setFitMode(ImageFitMode mode) {
    if(mode == FIT_WINDOW)
        emit fitWindow();
    else if(mode == FIT_WIDTH)
        emit fitWidth();
    else if(mode == FIT_ORIGINAL)
        emit fitOriginal();
}

ImageFitMode ViewerWidget::fitMode() {
    return imageViewer->fitMode();
}

void ViewerWidget::onScalingFinished(const QImage& scaled, quint64 requestToken) {
    // 帧换入成功时由 ImageViewerV2 自行发出 imageGeometryChanged，
    // 过期/尺寸不匹配的结果不会触发遮罩重算。
    imageViewer->setScaledImage(scaled, requestToken);
}

void ViewerWidget::closeImage() {
    imageViewer->closeImage();
    videoPlayer->stop();
    showCursor();
}

void ViewerWidget::pauseResumePlayback() {
    if(currentWidget == VIDEOPLAYER)
        videoPlayer->pauseResume();
    else if(imageViewer->hasAnimation())
        imageViewer->pauseResume();
}

void ViewerWidget::seek(int pos) {
    if(currentWidget == VIDEOPLAYER) {
        videoPlayer->seek(pos);
    } else if(imageViewer->hasAnimation()) {
        imageViewer->stopAnimation();
        imageViewer->showAnimationFrame(pos);
    }
}

void ViewerWidget::seekRelative(int pos) {
    if(currentWidget == VIDEOPLAYER)
        videoPlayer->seekRelative(pos);
}

void ViewerWidget::seekBackward() {
    if(currentWidget == VIDEOPLAYER)
        videoPlayer->seekRelative(-10);
}

void ViewerWidget::seekForward() {
    if(currentWidget == VIDEOPLAYER)
        videoPlayer->seekRelative(10);
}

void ViewerWidget::frameStep() {
    if(currentWidget == VIDEOPLAYER)
        videoPlayer->frameStep();
    else if(imageViewer->hasAnimation()) {
        imageViewer->stopAnimation();
        imageViewer->nextFrame();
    }
}

void ViewerWidget::frameStepBack() {
    if(currentWidget == VIDEOPLAYER)
        videoPlayer->frameStepBack();
    else if(imageViewer->hasAnimation()) {
        imageViewer->stopAnimation();
        imageViewer->prevFrame();
    }
}

void ViewerWidget::toggleMute() {
    if(currentWidget == VIDEOPLAYER) {
        videoPlayer->setMuted(!videoPlayer->muted());
        videoControls->onVideoMuted(videoPlayer->muted());
    }
}

void ViewerWidget::volumeUp() {
    if(currentWidget == VIDEOPLAYER)
        videoPlayer->volumeUp();
}

void ViewerWidget::volumeDown() {
    if(currentWidget == VIDEOPLAYER) {
        videoPlayer->volumeDown();
    }
}

bool ViewerWidget::isDisplaying() {
    if(currentWidget == IMAGEVIEWER && imageViewer->isDisplaying())
        return true;
    if(currentWidget == VIDEOPLAYER)
        return true;
    return false;
}


bool ViewerWidget::lockZoomEnabled() {
    return imageViewer->lockZoomEnabled();
}

bool ViewerWidget::lockViewEnabled() {
    return imageViewer->lockViewEnabled();
}

void ViewerWidget::mousePressEvent(QMouseEvent *event) {
    hideContextMenu();
    event->ignore();
}

void ViewerWidget::mouseReleaseEvent(QMouseEvent *event) {
    showCursor();
    hideCursorTimed(false);
    event->ignore();
}

void ViewerWidget::mouseMoveEvent(QMouseEvent *event) {
    mWaylandCursorWorkaround = false;

    const bool noButton =
        !(event->buttons() & Qt::LeftButton) &&
        !(event->buttons() & Qt::RightButton);

    if(noButton) {
        showCursor();
        hideCursorTimed(true);
    }

    if(currentWidget == VIDEOPLAYER || imageViewer->hasAnimation()) {
        const QPoint pos = event->position().toPoint();
        const QRect area = videoControlsArea();

        if(area.contains(pos)) {
            if(!videoControls->isVisible())
                videoControls->show();
        } else if(videoControls->isVisible()) {
            videoControls->hide();
        }
    }

    event->ignore();
}

void ViewerWidget::setCursorAutohideSuspended(bool suspended) {
    mCursorAutohideSuspended = suspended;
    if(suspended)
        showCursor();
}

void ViewerWidget::hideCursorTimed(bool restartTimer) {
    if(mCursorAutohideSuspended)
        return;
    if(restartTimer || !cursorTimer.isActive())
        cursorTimer.start(CURSOR_HIDE_TIMEOUT_MS);
}

void ViewerWidget::hideCursor() {
    cursorTimer.stop();

    if(mCursorAutohideSuspended)
        return;

    if(!isDisplaying() || !isActiveWindow())
        return;

    if(contextMenu && contextMenu->isVisible())
        return;

    if(!settings->cursorAutohide())
        return;

    if(mWaylandCursorWorkaround) {
        setCursor(QCursor(Qt::BlankCursor));
        videoControls->hide();
        return;
    }

    const QPoint globalPos = QCursor::pos();
    const QPoint pos = mapFromGlobal(globalPos);

    if(clickZoneOverlay->leftZone().contains(pos) ||
       clickZoneOverlay->rightZone().contains(pos))
        return;

    // O(1) 替代 widgetAt 的 O(n) 遍历
    bool inTarget = false;

    if(imageViewer) {
        const QPoint p = imageViewer->mapFrom(this, pos);
        if(imageViewer->rect().contains(p))
            inTarget = true;
    }

    if(!inTarget && videoPlayer && videoPlayer->getPlayer()) {
        auto *player = videoPlayer->getPlayer();
        const QPoint p = player->mapFrom(this, pos);
        if(player->rect().contains(p))
            inTarget = true;
    }

    if(inTarget) {
        if(!videoControls->isVisible() || !videoControlsArea().contains(pos)) {
            setCursor(QCursor(Qt::BlankCursor));
            videoControls->hide();
        }
    }
}

QRect ViewerWidget::videoControlsArea() {
    // 缓存，避免每次鼠标移动都查询设置并构造 QRect
    if(!mVideoControlsAreaValid) {
        if(settings->panelEnabled() && settings->panelPosition() == PANEL_BOTTOM)
            mVideoControlsArea = QRect(0, 0, width(), 160);
        else
            mVideoControlsArea = QRect(0, height() - 160, width(), 160);
        mVideoControlsAreaValid = true;
    }
    return mVideoControlsArea;
}

// click zone input crutch
// --
// we can't process mouse events in the overlay
// cause they won't propagate to the ImageViewer, only to overlay's container (this widget)
// so we just grab them before they reach ImageViewer and do the needful
bool ViewerWidget::eventFilter(QObject *object, QEvent *event) {
    const auto type = event->type();

    if(type == QEvent::MouseButtonPress || type == QEvent::MouseButtonDblClick) {
        if(width() <= 250)
            return false;

        auto *mouseEvent = static_cast<QMouseEvent*>(event);

        if(mouseEvent->button() != Qt::LeftButton || mouseEvent->modifiers()) {
            clickZoneOverlay->disableHighlight();
            return false;
        }

        const QPoint pos = mouseEvent->position().toPoint();

        if(clickZoneOverlay->leftZone().contains(pos)) {
            clickZoneOverlay->setPressed(true);
            clickZoneOverlay->highlightLeft();
            imageViewer->disableDrags();
            actionManager->invokeAction("prevImage");
            return true;
        }

        if(clickZoneOverlay->rightZone().contains(pos)) {
            clickZoneOverlay->setPressed(true);
            clickZoneOverlay->highlightRight();
            imageViewer->disableDrags();
            actionManager->invokeAction("nextImage");
            return true;
        }
    }

    if(type == QEvent::ContextMenu) {
        clickZoneOverlay->disableHighlight();
        return false;
    }

    if(type == QEvent::MouseButtonRelease) {
        clickZoneOverlay->setPressed(false);
        imageViewer->enableDrags();
    }

    if(type == QEvent::MouseMove || type == QEvent::Enter) {
        QPoint pos;

        if(type == QEvent::MouseMove) {
            auto *mouseEvent = static_cast<QMouseEvent*>(event);
            if(mouseEvent->buttons())
                return false;
            pos = mouseEvent->position().toPoint();
        } else {
            auto *enterEvent = static_cast<QEnterEvent*>(event);
            pos = enterEvent->position().toPoint();
        }

        if(clickZoneOverlay->leftZone().contains(pos)) {
            clickZoneOverlay->setPressed(false);
            clickZoneOverlay->highlightLeft();
            if(cursor().shape() != Qt::PointingHandCursor)
                setCursor(Qt::PointingHandCursor);
            return true;
        }

        if(clickZoneOverlay->rightZone().contains(pos)) {
            clickZoneOverlay->setPressed(false);
            clickZoneOverlay->highlightRight();
            if(cursor().shape() != Qt::PointingHandCursor)
                setCursor(Qt::PointingHandCursor);
            return true;
        }

        clickZoneOverlay->disableHighlight();
        if(cursor().shape() != Qt::ArrowCursor)
            setCursor(Qt::ArrowCursor);
    }

    if(type == QEvent::Leave) {
        clickZoneOverlay->disableHighlight();
        if(cursor().shape() != Qt::ArrowCursor)
            setCursor(Qt::ArrowCursor);
    }

    return false;
}

void ViewerWidget::showCursor() {
    cursorTimer.stop();
    if(cursor().shape() == Qt::BlankCursor)
        setCursor(QCursor(Qt::ArrowCursor));
}

void ViewerWidget::showContextMenu() {
    QPoint pos = cursor().pos();
    showContextMenu(pos);
}

void ViewerWidget::showContextMenu(QPoint pos) {
    if(isVisible() && interactionEnabled()) {
        if(!contextMenu) {
            contextMenu = new ContextMenu(this);
            connect(contextMenu, &ContextMenu::showScriptSettings, this, &ViewerWidget::showScriptSettings);
        }
        contextMenu->setImageEntriesEnabled(isDisplaying());
        if(!contextMenu->isVisible())
            contextMenu->showAt(pos);
        else
            contextMenu->hide();
    }
}

void ViewerWidget::onFullscreenModeChanged(bool mode) {
    imageViewer->onFullscreenModeChanged(mode);
    mIsFullscreen = mode;
}

void ViewerWidget::readSettings() {
    // 面板相关设置可能变化，使 videoControlsArea 缓存失效
    mVideoControlsAreaValid = false;
    videoControls->onVideoMuted(!settings->playVideoSounds());
    if(settings->clickableEdges()) {
        imageViewer->installEventFilter(this);
        videoPlayer->installEventFilter(this);
        clickZoneOverlay->show();
    } else {
        imageViewer->removeEventFilter(this);
        videoPlayer->removeEventFilter(this);
        imageViewer->enableDrags();
        clickZoneOverlay->hide();
    }
}

void ViewerWidget::setLoopPlayback(bool mode) {
    imageViewer->setLoopPlayback(mode);
    videoPlayer->setLoopPlayback(mode);
}

void ViewerWidget::hideContextMenu() {
    if(contextMenu)
        contextMenu->hide();
}

void ViewerWidget::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    hideContextMenu();
}

// block native tab-switching so we can use it in shortcuts
bool ViewerWidget::focusNextPrevChild(bool mode) {
    return false;
}

void ViewerWidget::keyPressEvent(QKeyEvent *event) {
    event->accept();
    if(currentWidget == VIDEOPLAYER && event->key() == Qt::Key_Space) {
        videoPlayer->pauseResume();
        return;
    }
    // ⭐ 快捷键字符串只构建一次：Up 特判与最终分发复用同一结果（processEvent 内部会再构建一次）
    const QString shortcut = ShortcutBuilder::fromEvent(event);
    if(currentWidget == IMAGEVIEWER && imageViewer->isDisplaying()) {
        // switch to fitWidth via up arrow
        if(shortcut == "Up" && !actionManager->actionForShortcut(shortcut).isEmpty()) {
            if(imageViewer->fitMode() == FIT_WINDOW && imageViewer->scaledImageFits()) {
                imageViewer->setFitWidth();
                return;
            }
        }
    }
    actionManager->invokeActionForShortcut(shortcut);
}

void ViewerWidget::leaveEvent(QEvent *event) {
    QWidget::leaveEvent(event);
    videoControls->hide();
}

void ViewerWidget::resizeEvent(QResizeEvent *event) {
    // 尺寸变化会影响 videoControlsArea 的宽度/高度
    mVideoControlsAreaValid = false;
    FloatingWidgetContainer::resizeEvent(event);
}
