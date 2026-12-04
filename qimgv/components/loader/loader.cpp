#include "loader.h"
#include "settings.h"
#include <QMutableHashIterator>
#include <QList>
#include <utility>

Loader::Loader() {
    pool = new QThreadPool(this);
    pool->setMaxThreadCount(2);
    // 当前图片走独立单线程池：即使两个 preload 线程都被占用，优先级加载也能立即开始
    priorityPool = new QThreadPool(this);
    priorityPool->setMaxThreadCount(1);

    // 🚀 减少 QHash rehash
    tasks.reserve(32);
}

Loader::~Loader() {
    // 1. 只 CAS 标记取消排队中的任务，不移入归置区：析构函数不得抛异常，
    //    而归置区 push_back 扩容可能抛 bad_alloc；tasks 哈希本身持有引用，
    //    足以保证 run() 前对象存活（取消任务的 run() 仍会被执行，见取消分支）
    for(auto it = tasks.cbegin(), end = tasks.cend(); it != end; ++it)
        it.value()->tryCancel();
    // 2. 等待运行中任务完成（结果事件已投递，其捕获的 self 引用维系对象存活）
    pool->waitForDone();
    priorityPool->waitForDone();
    // 3. 释放哈希与归置区引用；残留事件在 ~QObject 时被丢弃，随之释放引用并销毁对象。
    //    不能手动 delete（对象可能仍被待处理事件引用）。
    tasks.clear();
    mCancelledHolders.clear();
    // pool / priorityPool 作为子对象随后析构
}

void Loader::clearTasks() {
    // 注意：析构路径不用此函数（归置区 push_back 可能抛异常），见 ~Loader。
    // 单遍 O(n)：只取消"排队中"的任务，保留运行中的任务让其完成并进缓存，
    // 不再逐任务 tryTake（tryTake 每次扫描队列，任务多时为 O(n²)）。
    // ⭐ 取消的任务移入归置区统一持有，run() 取消分支无需投递空事件，
    // 归置区在下次 clearTasks/析构时批量释放（单次而非 N 次主线程唤醒）。
    mCancelledHolders.clear();
    QMutableHashIterator<QString, std::shared_ptr<LoaderRunnable>> it(tasks);
    QList<QString> cancelled;

    while (it.hasNext()) {
        it.next();
        LoaderRunnable *runnable = it.value().get();

        if (runnable->tryCancel()) {
            // CAS 成功：任务尚未启动，已被取消 → 移出哈希，转由归置区持有到下次 clearTasks/析构批量释放
            cancelled.append(it.key());
            // 有意拷贝而非 move：push_back 若抛异常，哈希条目仍保持完整，
            // 不会留下 moved-from 的空 shared_ptr 供后续遍历解引用。
            mCancelledHolders.push_back(it.value());
            it.remove();
        }
        // CAS 失败：任务已在运行，保留，完成后结果仍会进缓存（preload 在正常翻页时真正生效）
    }

    // 哈希遍历结束后再通知：订阅方可能再次调用 Loader，不能在迭代中重入。
    for(const QString &path : std::as_const(cancelled))
        emit loadCancelled(path);
}

void Loader::invalidate(const QString &path) {
    // take() 一次查找并摘出任务，局部 shared_ptr 接管任务表的引用（不存在时为空）。
    // 任务已离开任务表，同一路径可以立即重新提交，不会被旧任务挡住。
    if(auto runnable = tasks.take(path))
        discardTask(path, std::move(runnable));
}

void Loader::discardTask(const QString &path, std::shared_ptr<LoaderRunnable> runnable) {
    Q_ASSERT(runnable);
    if(mPriorityPath == path)
        mPriorityPath.clear();
    // 运行中的任务无法停止，只能让完成事件按任务身份丢弃；排队中的移入归置区。
    if(runnable->tryCancel())
        mCancelledHolders.push_back(std::move(runnable));
    emit loadCancelled(path);
}

Loader::RekeyResult Loader::rekeyTask(const QString &oldPath, const QString &newPath) {
    if(oldPath == newPath || newPath.isEmpty())
        return RekeyResult::NoTask;

    // 一次查找摘出任务：表引用转由局部 shared_ptr 接管，随后移入新键或作废。
    auto runnable = tasks.take(oldPath);
    if(!runnable)
        return RekeyResult::NoTask;

    // newPath 已有任务（同一文件的另一种拼写/重复解码）：模型键上的那个才是
    // 后续 watcher 事件能找到的，旧拼写任务直接作废。
    if(tasks.contains(newPath)) {
        // 旧任务若是当前图，优先级必须随存活任务转移，否则存活任务的结果
        // 会在 onLoadFinished() 里因代际过期被丢弃。先转移再作废，同步的
        // loadCancelled 处理器不会看到短暂的空优先级。
        if(mPriorityPath == oldPath)
            mPriorityPath = newPath;
        discardTask(oldPath, std::move(runnable));
        return RekeyResult::KeptExisting;
    }

    tasks.insert(newPath, std::move(runnable));
    if(mPriorityPath == oldPath)
        mPriorityPath = newPath;
    return RekeyResult::Migrated;
}

bool Loader::isBusy() const {
    return !tasks.isEmpty();
}

bool Loader::isLoading(const QString &path) {
    return tasks.contains(path);
}

void Loader::loadAsyncPriority(const QString &path) {
    // ⭐ 新翻页递增代际，运行中的旧 preload 即过期，结果在 onLoadFinished 直接丢弃
    const quint64 gen = mGeneration.fetch_add(1, std::memory_order_relaxed) + 1;
    mPriorityPath = path;
    clearTasks(); // 清理当前任务，优先加载新任务
    doLoadAsync(priorityPool, path, gen);
}

void Loader::loadAsync(const QString &path) {
    doLoadAsync(pool, path, mGeneration.load(std::memory_order_relaxed));
}

void Loader::doLoadAsync(QThreadPool *targetPool, const QString &path, quint64 generation) {
    if (tasks.contains(path)) {
        return; // 已在加载中（含运行中的 preload，其结果会进缓存）
    }
    
    // GUI 线程快照设置，随任务带入 worker，避免解码线程访问 Settings
    auto runnable = std::make_shared<LoaderRunnable>(this, path,
        settings->memoryAllocationLimit(), settings->jxlAnimation(), settings->videoPlayback(),
        generation);
    runnable->setAutoDelete(false); // 生命周期由 shared_ptr 管理，QThreadPool 不得自动 delete
    runnable->self = runnable; // 排队/运行期间维系对象存活
    tasks.insert(path, runnable);
    targetPool->start(runnable.get());
}

void Loader::onLoadFinished(const std::shared_ptr<Image> &image, quint64 generation,
                            const std::shared_ptr<LoaderRunnable> &runnable) {
    // 任务可能已被 rekeyTask() 改到枚举路径，完成事件里不再携带可信路径：
    // 只按任务身份查找，结果路径以任务表当前键为准。
    auto it = tasks.begin();
    for(; it != tasks.end(); ++it) {
        if(it.value() == runnable)
            break;
    }
    if(it == tasks.end())
        return; // 已作废/被替换：结果不能删掉或覆盖同路径的新任务

    const QString path = it.key();
    tasks.erase(it);
    // ⭐ 过期 preload 直接丢弃：不进缓存、不 emit imageReady，避免挤掉有用条目
    const quint64 current = mGeneration.load(std::memory_order_relaxed);
    if(generation < current && path != mPriorityPath) {
        // 结果被丢弃：通知订阅方撤销待处理登记，否则该路径会永远停在“加载中”
        emit loadCancelled(path);
        return;
    }
    // 事件捕获的 self 引用在事件处理完后自动释放并销毁对象，无需 deleteLater
    if (!image) emit loadFailed(path);
    else emit loadFinished(image, path);
}
