#include "mpvwidget.h"
#include <stdexcept>
#include <array>
#include <QEvent>

// mpv 线程回调：用 functor 形式入队，避免每次按名字查元方法。
void MpvWidget::wakeup(void *ctx) {
    MpvWidget *self = static_cast<MpvWidget*>(ctx);
    QMetaObject::invokeMethod(self, [self] { self->on_mpv_events(); }, Qt::QueuedConnection);
}

static void *get_proc_address(void *ctx, const char *name) noexcept {
    Q_UNUSED(ctx);
    QOpenGLContext *glctx = QOpenGLContext::currentContext();
    if (!glctx)
        return nullptr;
    return reinterpret_cast<void *>(glctx->getProcAddress(QByteArray(name)));
}

MpvWidget::MpvWidget(QWidget *parent, Qt::WindowFlags f)
    : QOpenGLWidget(parent, f), m_volume(100)
{
    mpv = mpv_create();
    if(!mpv)
        throw std::runtime_error("could not create mpv context");

    this->setAttribute(Qt::WA_TransparentForMouseEvents, true);

    //mpv_set_option_string(mpv, "terminal", "yes");
    //mpv_set_option_string(mpv, "msg-level", "all=v");
    mpv_set_option_string(mpv, "vo", "libmpv");

    if (mpv_initialize(mpv) < 0) {
        // 构造失败不跑析构, 先释放句柄再抛, 否则泄漏
        mpv_terminate_destroy(mpv);
        mpv = nullptr;
        throw std::runtime_error("could not initialize mpv context");
    }

    // Request hw decoding, just for testing.
    mpv::qt::set_property(mpv, "hwdec", "auto");

    //mpv::qt::set_property(mpv, "video-unscaled", "downscale-big");

    // Loop video
    setRepeat(true);

    // Unmute
    setMuted(false);

    // reply_userdata 用于事件分发时直接区分属性，避免每次 strcmp
    mpv_observe_property(mpv, 1, "duration", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv, 2, "time-pos", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv, 3, "pause", MPV_FORMAT_FLAG);
    mpv_set_wakeup_callback(mpv, wakeup, this);
}

MpvWidget::~MpvWidget() {
    // 先注销回调: wakeup/on_update 在 mpv 线程以裸 this 入队,
    // 销毁期间不能再有新的入队
    if (mpv)
        mpv_set_wakeup_callback(mpv, nullptr, nullptr);
    if (mpv_gl) {
        mpv_render_context_set_update_callback(mpv_gl, nullptr, nullptr);
        makeCurrent();
        mpv_render_context_free(mpv_gl);
        mpv_gl = nullptr;
    }
    if (mpv) {
        mpv_terminate_destroy(mpv);
        mpv = nullptr;
    }
}

void MpvWidget::command(const QVariant& params) {
    mpv::qt::command(mpv, params);
}

void MpvWidget::command(const char *cmd) {
    mpv_command_string(mpv, cmd);
}

void MpvWidget::command(const char **args) {
    mpv_command(mpv, args);
}

void MpvWidget::setProperty(const QString& name, const QVariant& value) {
    mpv::qt::set_property(mpv, name, value);
}

QVariant MpvWidget::getProperty(const QString &name) const {
    return mpv::qt::get_property(mpv, name);
}

void MpvWidget::setOption(const QString& name, const QVariant& value) {
    mpv::qt::set_property(mpv, name, value);
}

void MpvWidget::initializeGL() {
    mpv_opengl_init_params gl_init_params{get_proc_address, nullptr};
    std::array<mpv_render_param, 3> params{
        mpv_render_param{MPV_RENDER_PARAM_API_TYPE, const_cast<char *>(MPV_RENDER_API_TYPE_OPENGL)},
        mpv_render_param{MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl_init_params},
        mpv_render_param{MPV_RENDER_PARAM_INVALID, nullptr}
    };

    // 旧 render context 应已在 aboutToBeDestroyed 时于原上下文释放;
    // 若仍存在 (信号未达), 此处释放是兜底, 上下文可能已不匹配
    if (mpv_gl) {
        mpv_render_context_set_update_callback(mpv_gl, nullptr, nullptr);
        mpv_render_context_free(mpv_gl);
        mpv_gl = nullptr;
    }
    // initializeGL 在 Qt GL/事件机制内调用, 异常穿过它会 terminate;
    // 失败时保持 mpv_gl 为空, paintGL 空守卫降级为不绘制
    if(!mpv || mpv_render_context_create(&mpv_gl, mpv, params.data()) < 0) {
        mpv_gl = nullptr;
        qWarning() << "failed to initialize mpv GL context";
        emit playbackError(tr("Failed to initialize video rendering (OpenGL)."));
        return;
    }
    mpv_render_context_set_update_callback(mpv_gl, MpvWidget::on_update, reinterpret_cast<void *>(this));
    // 上下文销毁前释放 render context, 不能等到新上下文的
    // initializeGL 里跨上下文 free。成员槽 + DirectConnection:
    // lambda 配 UniqueConnection 是 Qt 禁止用法 (断言/无效连接)
    disconnect(m_glCleanupConnection);
    if (QOpenGLContext *ctx = context()) {
        m_glCleanupConnection = connect(ctx, &QOpenGLContext::aboutToBeDestroyed,
                                        this, &MpvWidget::cleanupGL,
                                        Qt::DirectConnection);
    }
}

void MpvWidget::cleanupGL() {
    if (!mpv_gl)
        return;
    // aboutToBeDestroyed 时上下文未必 current, 先 makeCurrent 再释放
    mpv_render_context_set_update_callback(mpv_gl, nullptr, nullptr);
    makeCurrent();
    mpv_render_context_free(mpv_gl);
    mpv_gl = nullptr;
    doneCurrent();
}

void MpvWidget::paintGL() {
    if (!mpv_gl)
        return;
    // 不能用 static: 多个播放器实例会互相覆盖 FBO/参数
    mpv_opengl_fbo mpfbo{static_cast<int>(defaultFramebufferObject()), width(), height(), 0};
    int flip_y{1};
    std::array<mpv_render_param, 3> params{
        mpv_render_param{MPV_RENDER_PARAM_OPENGL_FBO, &mpfbo},
        mpv_render_param{MPV_RENDER_PARAM_FLIP_Y, &flip_y},
        mpv_render_param{MPV_RENDER_PARAM_INVALID, nullptr}
    };
    // See render_gl.h on what OpenGL environment mpv expects, and
    // other API details.
    mpv_render_context_render(mpv_gl, params.data());
}

void MpvWidget::on_mpv_events() {
    // Process all events, until the event queue is empty.
    while (mpv) {
        mpv_event *event = mpv_wait_event(mpv, 0);
        if (event->event_id == MPV_EVENT_NONE) {
            break;
        }
        handle_mpv_event(event);
    }
}

void MpvWidget::handle_mpv_event(mpv_event *event) {
    if (event->event_id != MPV_EVENT_PROPERTY_CHANGE)
        return;
    // 按 reply_userdata 直接分发，避免逐属性 strcmp
    mpv_event_property *prop = reinterpret_cast<mpv_event_property*>(event->data);
    if (!prop)
        return;
    switch (event->reply_userdata) {
    case 2: // time-pos
        if (prop->format == MPV_FORMAT_DOUBLE && prop->data)
            emit positionChanged(static_cast<int>(*reinterpret_cast<double*>(prop->data)));
        break;
    case 1: // duration
        if (prop->format == MPV_FORMAT_DOUBLE && prop->data)
            emit durationChanged(static_cast<int>(*reinterpret_cast<double*>(prop->data)));
        else if (prop->format == MPV_FORMAT_NONE)
            emit playbackFinished();
        break;
    case 3: // pause
        if (prop->format == MPV_FORMAT_FLAG && prop->data)
            emit videoPaused(*reinterpret_cast<int*>(prop->data) == 1);
        break;
    default:
        break; // 忽略不感兴趣的事件
    }
}

// Make Qt invoke mpv_render_context_render() to draw a new/updated video frame.
void MpvWidget::maybeUpdate() {
    // If the Qt window is not visible, Qt's update() will just skip rendering.
    // This confuses mpv's render API, and may lead to small occasional
    // freezes due to video rendering timing out.
    // Handle this by manually redrawing.
    // Note: Qt doesn't seem to provide a way to query whether update() will
    //       be skipped, and the following code still fails when e.g. switching
    //       to a different workspace with a reparenting window manager.
    if(window()->isMinimized()) {
        makeCurrent();
        paintGL();
        context()->swapBuffers(context()->surface());
        doneCurrent();
    } else {
        update();
    }
}

void MpvWidget::on_update(void *ctx) {
    // 每帧渲染回调：functor 入队，避免按名字查元方法
    MpvWidget *self = static_cast<MpvWidget*>(ctx);
    QMetaObject::invokeMethod(self, [self] { self->maybeUpdate(); });
}

void MpvWidget::showEvent(QShowEvent *event) {
    QOpenGLWidget::showEvent(event);
    updateDevicePixelRatio();
}

void MpvWidget::resizeEvent(QResizeEvent *event) {
    QOpenGLWidget::resizeEvent(event);
    updateDevicePixelRatio();
}

void MpvWidget::changeEvent(QEvent *event) {
    QOpenGLWidget::changeEvent(event);
    // 跨屏移动时高 DPI 比例会变化，需刷新缓存
    if (event->type() == QEvent::ScreenChangeInternal)
        updateDevicePixelRatio();
}

void MpvWidget::setMuted(bool mode) {
    if(mode)
        mpv::qt::set_property(mpv, "mute", "yes");
    else
        mpv::qt::set_property(mpv, "mute", "no");
}

bool MpvWidget::muted() const {
    return mpv::qt::get_property_flag(mpv, "mute");
}

int MpvWidget::volume() const {
    return m_volume;
}

void MpvWidget::setVolume(int vol) {
    vol = qBound(0, vol, 100);
    m_volume = vol;
    mpv::qt::set_property(mpv, "volume", vol);
}

void MpvWidget::setRepeat(bool mode) {
    if(mode)
        mpv::qt::set_property(mpv, "loop-file", "inf");
    else
        mpv::qt::set_property(mpv, "loop-file", "no");
}
