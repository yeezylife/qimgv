#pragma once

#include <QThreadPool>
#include <QHash>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>
#include "loaderrunnable.h"

class Loader : public QObject {
    Q_OBJECT

    friend class LoaderRunnable;

public:
    explicit Loader();
    ~Loader();

    // 只提供异步加载：同步入口会让 GUI 线程直接解码大图。
    void loadAsyncPriority(const QString &path);
    void loadAsync(const QString &path);
    void clearTasks();
    // 作废某路径的加载：排队中的任务直接取消；已在运行的任务无法停止，但会立刻
    // 从任务表移除并 emit loadCancelled，完成后的结果按任务身份丢弃。
    // 作废后同一路径可以立即重新提交，不会被旧任务挡住。
    void invalidate(const QString &path);
    // 把 oldPath 的任务改挂到 newPath（目录扫描后用户拼写 → 枚举路径）。
    // 任务仍在跑时完成回调按任务身份识别，结果会以新键路径送出。
    // newPath 已有任务时（同一文件的重复解码）丢弃旧任务，保留模型键那个。
    enum class RekeyResult {
        Migrated,     // 任务已改挂到 newPath
        KeptExisting, // newPath 已有任务：作废旧任务，保留模型键上的任务
        NoTask        // oldPath 没有在途任务，或参数无效（oldPath == newPath / newPath 为空）
    };
    // 无效参数返回 NoTask，调用方应先跳过；Migrated/KeptExisting 都保证
    // newPath 上仍有存活任务，后者会作废旧任务并同步 emit loadCancelled(oldPath)。
    RekeyResult rekeyTask(const QString &oldPath, const QString &newPath);
    
    bool isBusy() const;
    bool isLoading(const QString &path);

signals:
    void loadFinished(std::shared_ptr<Image>, const QString &path);
    void loadFailed(const QString &path);
    // 该任务不会产出结果：排队中被取消，或结果因代际过期/任务被作废而丢弃。
    // 订阅方应撤销该路径的待处理登记，不要继续等待 finished/failed。
    void loadCancelled(const QString &path);

private:
    // 任务表按路径去重；invalidate() 会移除运行中的条目，rekeyTask() 会改键，
    // 因此完成回调必须校验任务身份，不能只按路径删除。结果路径以任务表当前
    // 键为准（rekey 后旧拼写事件不再携带权威路径）。
    QHash<QString, std::shared_ptr<LoaderRunnable>> tasks;
    QThreadPool *pool;         // 预加载线程池
    QThreadPool *priorityPool; // 当前图片专用，避免被运行中的 preload 卡住

    // ⭐ 翻页代际：priority 加载递增，过期 preload 结果直接丢弃，不进缓存
    std::atomic<quint64> mGeneration{0};
    QString mPriorityPath;
    // ⭐ 已取消任务的归置区：run() 取消分支不再逐任务投递空事件（N 次主线程唤醒）；
    // 排队任务主要靠自身 self 自持引用保证 run() 前存活，归置区仅批量持有已取消项，
    // 在下次 clearTasks/析构时统一释放
    std::vector<std::shared_ptr<LoaderRunnable>> mCancelledHolders;

    // 任务已从任务表摘出后的统一丢弃路径：取消排队中的任务并同步通知订阅方。
    // 运行中的任务无法停止，其完成事件会因任务身份不再匹配而被丢弃。
    void discardTask(const QString &path, std::shared_ptr<LoaderRunnable> runnable);

    void doLoadAsync(QThreadPool *targetPool, const QString &path, quint64 generation);
    void onLoadFinished(const std::shared_ptr<Image> &image, quint64 generation,
                        const std::shared_ptr<LoaderRunnable> &runnable);
};
