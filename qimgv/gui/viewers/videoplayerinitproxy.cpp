#include "videoplayerinitproxy.h"

#ifdef _QIMGV_PLAYER_PLUGIN
    #define QIMGV_PLAYER_PLUGIN _QIMGV_PLAYER_PLUGIN
#else
    #define QIMGV_PLAYER_PLUGIN ""
#endif

// 常量定义（按平台守卫，否则另一平台上是未用变量，-Werror 会拦）
static constexpr const char* PLUGIN_FILE_NAME = QIMGV_PLAYER_PLUGIN;
#ifdef _WIN32
static constexpr const char* WINDOWS_PLUGIN_DIR = "plugins";
#else
static constexpr const char* LINUX_PLUGIN_DIR = "../lib/qimgv";
static constexpr const char* LINUX_ALT_PLUGIN_DIR1 = "/usr/lib/qimgv";
static constexpr const char* LINUX_ALT_PLUGIN_DIR2 = "/usr/lib64/qimgv";
#endif

VideoPlayerInitProxy::VideoPlayerInitProxy(QWidget *parent)
    : VideoPlayer(parent)
{
    setAccessibleName("VideoPlayerInitProxy");
    setMouseTracking(true);
    layout = new QVBoxLayout();
    layout->setContentsMargins(0,0,0,0);
    setLayout(layout);
    connect(settings, &Settings::settingsChanged, this, &VideoPlayerInitProxy::onSettingsChanged);
    libFile = PLUGIN_FILE_NAME;
    
#ifdef _WIN32
    libDirs << QApplication::applicationDirPath() + "/" + WINDOWS_PLUGIN_DIR;
#else
    QDir libPath(QApplication::applicationDirPath() + "/" + LINUX_PLUGIN_DIR);
    libDirs << (libPath.makeAbsolute() ? libPath.path() : ".") 
           << LINUX_ALT_PLUGIN_DIR1 << LINUX_ALT_PLUGIN_DIR2;
#endif
}

void VideoPlayerInitProxy::onSettingsChanged() {
    if(!player)
        return;
    player->setMuted(!settings->playVideoSounds());
    player->setVideoUnscaled(!settings->expandImage());
}

VideoPlayer* VideoPlayerInitProxy::getPlayer() {
    return player;
}

bool VideoPlayerInitProxy::isInitialized() {
    return (player != nullptr);
}

inline bool VideoPlayerInitProxy::initPlayer() {
#ifdef USE_MPV
    // 如果已经初始化，直接返回
    if(player)
        return true;

    // 插件已确认加载失败(符号缺失/创建失败)时短路, 避免每次 showVideo 重复 resolve
    if(playerInitFailed)
        return false;

    // 只在未初始化时搜索和设置一次，避免 QLibrary::setFileName 导致 DLL 重加载
    if(!playerLibInitialized) {
        QFileInfo pluginFile;
        for(const auto& dir : libDirs) {
            pluginFile.setFile(dir + "/" + libFile);
            if(pluginFile.isFile() && pluginFile.isReadable()) {
                playerLib.setFileName(pluginFile.absoluteFilePath());
                playerLibInitialized = true;
                break;
            }
        }

        if(!playerLibInitialized) {
            if(!initErrorNotified) {
                initErrorNotified = true;
                emit playbackError(tr("Video player plugin not found."));
            }
            return false;
        }
    }

    // 加载插件库
    typedef VideoPlayer* (*createPlayerWidgetFn)();
    createPlayerWidgetFn fn = reinterpret_cast<createPlayerWidgetFn>(playerLib.resolve("CreatePlayerWidget"));
    if(!fn) {
        playerInitFailed = true;
        emit playbackError(tr("Video player plugin is incompatible."));
        return false;
    }

    // 创建播放器实例: 插件构造可能抛异常 (如 libmpv 初始化失败),
    // 不能穿过插件边界 terminate, 走已有的加载失败降级路径
    VideoPlayer* pl = nullptr;
    try {
        pl = fn();
    } catch (...) {
        // 构造失败可能是瞬时的 (设备占用等), 不永久短路, 下次播放重试;
        // 符号缺失 (上方) 才永久标记。提示只发一次, 成功后重置
        if(!initErrorNotified) {
            initErrorNotified = true;
            emit playbackError(tr("Failed to initialize video player."));
        }
        return false;
    }
    if(!pl) {
        if(!initErrorNotified) {
            initErrorNotified = true;
            emit playbackError(tr("Failed to initialize video player."));
        }
        return false;
    }
    initErrorNotified = false;

    player = pl;

    // 配置播放器
    player->setMuted(!settings->playVideoSounds());
    player->setVideoUnscaled(!settings->expandImage());
    player->setVolume(settings->volume());

    // 设置父子关系和布局
    player->setParent(this);
    layout->addWidget(player);
    player->hide();
    setFocusProxy(player);

    // 连接信号
    connect(player, &VideoPlayer::durationChanged,   this, &VideoPlayer::durationChanged);
    connect(player, &VideoPlayer::positionChanged,   this, &VideoPlayer::positionChanged);
    connect(player, &VideoPlayer::videoPaused,       this, &VideoPlayer::videoPaused);
    connect(player, &VideoPlayer::playbackFinished,  this, &VideoPlayer::playbackFinished);
    connect(player, &VideoPlayer::playbackError,     this, &VideoPlayer::playbackError);

    // 安装事件过滤器
    if(eventFilterObj)
        player->installEventFilter(eventFilterObj);

    return true;
#else
    return false;
#endif
}

bool VideoPlayerInitProxy::showVideo(QString file) {
    if(!initPlayer())
        return false;
    return player->showVideo(file);
}

void VideoPlayerInitProxy::seek(int pos) {
    if(!player) return;
    player->seek(pos);
}

void VideoPlayerInitProxy::seekRelative(int pos) {
    if(!player) return;
    player->seekRelative(pos);
}

void VideoPlayerInitProxy::pauseResume() {
    if(!player) return;
    player->pauseResume();
}

void VideoPlayerInitProxy::frameStep() {
    if(!player) return;
    player->frameStep();
}

void VideoPlayerInitProxy::frameStepBack() {
    if(!player) return;
    player->frameStepBack();
}

void VideoPlayerInitProxy::stop() {
    if(!player) return;
    player->stop();
}

void VideoPlayerInitProxy::setPaused(bool mode) {
    if(!player) return;
    player->setPaused(mode);
}

void VideoPlayerInitProxy::setMuted(bool mode) {
    if(!player) return;
    player->setMuted(mode);
}

bool VideoPlayerInitProxy::muted() {
    return !player || player->muted();
}

void VideoPlayerInitProxy::volumeUp() {
    if(!player) return;
    player->volumeUp();
    const int vol = player->volume();
    if(settings->volume() != vol)
        settings->setVolume(vol);
}

void VideoPlayerInitProxy::volumeDown() {
    if(!player) return;
    player->volumeDown();
    const int vol = player->volume();
    if(settings->volume() != vol)
        settings->setVolume(vol);
}

void VideoPlayerInitProxy::setVolume(int vol) {
    if(!player) return;
    player->setVolume(vol);
}

int VideoPlayerInitProxy::volume() {
    return player ? player->volume() : 0;
}

void VideoPlayerInitProxy::setVideoUnscaled(bool mode) {
    if(!player) return;
    player->setVideoUnscaled(mode);
}

void VideoPlayerInitProxy::setLoopPlayback(bool mode) {
    if(!player) return;
    player->setLoopPlayback(mode);
}

void VideoPlayerInitProxy::show() {
    if(initPlayer()) {
        // 成功加载时清理错误标签
        if (errorLabel) {
            delete errorLabel;
            errorLabel = nullptr;
        }
        player->show();
    } else if(!errorLabel) {
        errorLabel = new QLabel(this);
        errorLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
        errorLabel->setAlignment(Qt::AlignHCenter | Qt::AlignVCenter);
        
        // 构建错误消息
        QStringList searchPaths;
        for(const auto& path : libDirs) {
            searchPaths << (path + "/");
        }
        QString errString = QString("Could not load %1 from:\n%2")
                                .arg(libFile)
                                .arg(searchPaths.join("\n"));
        
        errorLabel->setText(errString);
        layout->addWidget(errorLabel);
    }
    VideoPlayer::show();
}

void VideoPlayerInitProxy::hide() {
    if(player)
        player->hide();
    VideoPlayer::hide();
}

void VideoPlayerInitProxy::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event)
}

void VideoPlayerInitProxy::installEventFilter(QObject *filterObj) {
    eventFilterObj = filterObj;
    if(player)
        player->installEventFilter(eventFilterObj);
}

void VideoPlayerInitProxy::removeEventFilter(QObject *filterObj) {
    // 必须清掉已存指针: 否则 player 首次创建时又会把已关掉的过滤器装回去
    if(eventFilterObj == filterObj)
        eventFilterObj = nullptr;
    if(player)
        player->removeEventFilter(filterObj);
}