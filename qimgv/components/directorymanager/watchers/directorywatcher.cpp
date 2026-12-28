#include "directorywatcher_p.h"

static constexpr int kThreadWaitMsDestructor = 3000;

#if defined(_WIN32)
#include "windows/windowswatcher.h"
#elif defined(__APPLE__)
#include "dummywatcher.h"
#elif defined(__unix__)
#include "dummywatcher.h"
#else
#include "dummywatcher.h"
#endif

#include <QMetaObject>

DirectoryWatcherPrivate::DirectoryWatcherPrivate(DirectoryWatcher* qq, WatcherWorker* w)
    : QObject(nullptr)
    , q_ptr(qq)
    , worker(w)
    , workerThread(new QThread())
{
    if (worker && workerThread) {
        worker->moveToThread(workerThread.get());
        connect(workerThread.get(), &QThread::started, this, &DirectoryWatcherPrivate::startWorker);
        // 不再连接 finished 到 worker->deleteLater，避免与 unique_ptr 冲突
        // 在析构函数中确保线程停止后手动 reset worker
    }
}

DirectoryWatcherPrivate::~DirectoryWatcherPrivate()
{
    // 确保线程优雅停止
    if (workerThread && workerThread->isRunning()) {
        if (worker)
            worker->setRunning(false);
        workerThread->quit();
        if (!workerThread->wait(kThreadWaitMsDestructor)) {
            // 线程卡在不可中断的系统调用里 (如断开的 SMB 目录):
            // 删除仍在运行的 QThread 会 fatal abort, 销毁 worker 会让
            // run() 访问已释放成员。宁可泄漏这两个对象等进程退出,
            // 也不能 use-after-free。先断开与本对象的连接, 避免迟到
            // 信号投递到已销毁的 DirectoryWatcherPrivate。
            if (worker)
                worker->disconnect();
            workerThread->disconnect();
            // 有意泄漏: 线程可能仍在 run() 中访问这两个对象
            [[maybe_unused]] auto *leakedWorker = worker.release();
            [[maybe_unused]] auto *leakedThread = workerThread.release();
            return;
        }
    }
    // worker 和 workerThread 由 unique_ptr 自动清理
}

void DirectoryWatcherPrivate::startWorker()
{
    if (!worker)
        return;
    // 调用 run()（成员函数指针版本，避免字符串解析）
    QMetaObject::invokeMethod(worker.get(), &WatcherWorker::run, Qt::QueuedConnection);
}

// ==================== DirectoryWatcher 实现 ====================

DirectoryWatcher::DirectoryWatcher(DirectoryWatcherPrivate* ptr)
    : QObject(nullptr)
    , d_ptr(ptr)
{
}

DirectoryWatcher::~DirectoryWatcher()
{
    // 线程停止逻辑在 ~DirectoryWatcherPrivate() 中处理
    delete d_ptr;
}

DirectoryWatcher* DirectoryWatcher::newInstance()
{
#if defined(_WIN32)
    return new WindowsWatcher();
#elif defined(__APPLE__)
    return new DummyWatcher();
#elif defined(__unix__)
    return new DummyWatcher();
#else
    return new DummyWatcher();
#endif
}

void DirectoryWatcher::setWatchPath(const QString& path)
{
    Q_D(DirectoryWatcher);
    d->currentDirectory = path;
}

QString DirectoryWatcher::watchPath() const
{
    Q_D(const DirectoryWatcher);
    return d->currentDirectory;
}

bool DirectoryWatcher::isObserving() const
{
    Q_D(const DirectoryWatcher);
    return d->workerThread && d->workerThread->isRunning();
}

bool DirectoryWatcher::isWatchPathReady(const QString& path) const
{
    Q_UNUSED(path);
    return false;
}

void DirectoryWatcher::observe()
{
    Q_D(DirectoryWatcher);
    if (!d->workerThread || isObserving())
        return;

    d->worker->setRunning(true);
    d->workerThread->start();
    emit observingStarted();
}

void DirectoryWatcher::stopObserving()
{
    Q_D(DirectoryWatcher);

    if (!d->workerThread || !d->workerThread->isRunning())
        return;

    d->worker->setRunning(false);
    d->workerThread->requestInterruption();
    d->workerThread->quit();
    // 不阻塞主线程，线程退出后通过 finished 信号通知清理
}

void DirectoryWatcher::requestWatchPath(const QString& path)
{
    // 子类重写以处理异步路径设置
    Q_UNUSED(path);
}
