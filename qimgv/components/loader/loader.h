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
    
    bool isBusy() const;
    bool isLoading(const QString &path);

signals:
    void loadFinished(std::shared_ptr<Image>, const QString &path);
    void loadFailed(const QString &path);
    // 任务未产出结果：排队中被 clearTasks() 取消，或过期 preload 结果被丢弃。
    // 订阅方应撤销对该路径的待处理登记，不要继续等待 finished/failed。
    void loadCancelled(const QString &path);

private:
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

    void doLoadAsync(QThreadPool *targetPool, const QString &path, quint64 generation);
    void onLoadFinished(const std::shared_ptr<Image> &image, const QString &path, quint64 generation);
};
