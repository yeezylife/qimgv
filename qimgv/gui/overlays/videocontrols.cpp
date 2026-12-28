#include "videocontrols.h"
#include "ui_videocontrols.h"

VideoControls::VideoControls(FloatingWidgetContainer *parent) :
    OverlayWidget(parent),
    ui(new Ui::VideoControls)
{
    ui->setupUi(this);
    this->setAttribute(Qt::WA_NoMousePropagation, true);
    hide();
    ui->pauseButton->setIconPath(":res/icons/common/buttons/videocontrols/play24.png");
    ui->pauseButton->setAction("pauseVideo");
    ui->prevFrameButton->setIconPath(":res/icons/common/buttons/videocontrols/skip-backwards24.png");
    ui->prevFrameButton->setAction("frameStepBack");
    ui->nextFrameButton->setIconPath(":res/icons/common/buttons/videocontrols/skip-forward24.png");
    ui->nextFrameButton->setAction("frameStep");
    ui->muteButton->setIconPath(":/res/icons/common/buttons/videocontrols/mute-on24.png");
    ui->muteButton->setAction("toggleMute");

    lastPosition = -1;
    lastDuration = -1;
    lastPositionMode = mode;
    lastDurationMode = mode;

    readSettings();
    connect(settings, &Settings::settingsChanged, this, &VideoControls::readSettings);

    connect(ui->seekBar, &VideoSlider::sliderMovedX, this, &VideoControls::seek);

    if(parent)
        setContainerSize(parent->size());
}

void VideoControls::readSettings() {
    if(settings->panelEnabled() && settings->panelPosition() == PanelPosition::PANEL_BOTTOM)
        setPosition(FloatingWidgetPosition::TOP);
    else
        setPosition(FloatingWidgetPosition::BOTTOM);
}

VideoControls::~VideoControls() {
    delete ui;
}

void VideoControls::setMode(PlaybackMode _mode) {
    mode = _mode;
    ui->muteButton->setVisible( (mode == PLAYBACK_VIDEO) );
}

// helper used by duration/position setters
static QString formatSeconds(int value, PlaybackMode mode, bool forPosition=false) {
    if(mode == PLAYBACK_VIDEO) {
        int hours = value / 3600;
        int minutes = (value % 3600) / 60;
        int seconds = value % 60;

        if(hours)
            return QString::asprintf("%02d:%02d:%02d", hours, minutes, seconds);

        return QString::asprintf("%02d:%02d", minutes, seconds);
    }

    return forPosition
        ? QString::number(value + 1)
        : QString::number(value);
}

void VideoControls::setPlaybackDuration(int duration) {
    // 时长与格式化模式均未变才跳过，避免重复 setRange/setText；
    // 若 mode 变了（视频↔动画）即使时长相同也要重刷新格式
    if(duration == lastDuration && mode == lastDurationMode)
        return;
    lastDuration = duration;
    lastDurationMode = mode;
    QString durationStr = formatSeconds(duration, mode, false);
    ui->seekBar->setRange(0, duration - 1);
    ui->durationLabel->setText(durationStr);
    // positionLabel will be set empty here, avoid redundant setText/recalculate
    ui->positionLabel->setText("");
}

void VideoControls::setPlaybackPosition(int newPosition) {
    if(newPosition == lastPosition && mode == lastPositionMode)
        return;
    QString positionStr = formatSeconds(newPosition, mode, true);
    ui->positionLabel->setText(positionStr);
    ui->seekBar->blockSignals(true);
    ui->seekBar->setValue(newPosition);
    ui->seekBar->blockSignals(false);
    lastPosition = newPosition;
    lastPositionMode = mode;
}

void VideoControls::onPlaybackPaused(bool paused) {
    if(paused)
        ui->pauseButton->setIconPath(":res/icons/common/buttons/videocontrols/play24.png");
    else
        ui->pauseButton->setIconPath(":res/icons/common/buttons/videocontrols/pause24.png");
}

void VideoControls::onVideoMuted(bool muted) {
    if(muted)
        ui->muteButton->setIconPath(":res/icons/common/buttons/videocontrols/mute-on24.png");
    else
        ui->muteButton->setIconPath(":res/icons/common/buttons/videocontrols/mute-off24.png");
}
