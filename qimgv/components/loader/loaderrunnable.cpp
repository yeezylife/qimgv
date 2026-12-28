#include "loaderrunnable.h"
#include "loader.h"
#include "utils/imagefactory.h"
#include <QMetaObject>
#include <utility>

LoaderRunnable::LoaderRunnable(Loader *loader_, const QString &path_,
                                 int allocationLimitMB_, bool jxlAnimation_, bool videoPlayback_,
                                 quint64 generation_)
    : loader(loader_), path(path_),
      allocationLimitMB(allocationLimitMB_), jxlAnimation(jxlAnimation_),
      videoPlayback(videoPlayback_), generation(generation_) {}

void LoaderRunnable::run() {
    if (tryStart()) {
        // 赢得启动权：正常解码并投递结果（设置来自构造时的 GUI 线程快照）。
        // 路径不进事件：Loader 可能已把任务重锚到目录枚举拼写，结果路径
        // 以任务表当前键为准。
        auto image = ImageFactory::createImage(path, allocationLimitMB, jxlAnimation, videoPlayback);
        // 结果经排队连接送回主线程；keepAlive 捕获在事件处理期间维系任务对象存活（无需 deleteLater）
        QMetaObject::invokeMethod(loader,
            [host = loader, image = std::move(image), gen = generation, keepAlive = self]() {
                host->onLoadFinished(image, gen, keepAlive);
            }, Qt::QueuedConnection);
    } else {
        // 已被 clearTasks/invalidate 取消：排队期间靠 self 自持存活，取消后转由归置区批量持有，
        // 此处直接释放本线程引用，不再投递空 keepAlive 事件（快速滚动时每取消一任务一次主线程唤醒纯开销）
    }
    // 释放本线程持有的引用；正常任务由事件 keepAlive 维系到主线程处理完，
    // 取消任务由 Loader::mCancelledHolders 维系到下次 clearTasks 批量释放
    self.reset();
}
