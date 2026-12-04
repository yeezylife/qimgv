#include "directorymodel.h"
#include "sourcecontainers/fsentry.h"
#include "utils/pathutils.h"
#include <QDateTime>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QTimer>
#include <utility>

namespace {
// QSaveFile 提交后 watcher 事件的抑制窗口。窗口只用于覆盖“本次保存”的
// 异步事件；事件到达时还会校验 size+mtime，状态不符按外部修改处理。
constexpr int kSelfWriteSuppressMs = 2000;

// watcher 事件路径和保存对话框路径可能大小写/8.3 拼写不同；用 canonical
// 路径做标记键（文件不存在时退回 cleanPath），避免因此漏抑制。
// 已持有 QFileInfo 时复用它，避免重复构造。
QString selfWriteKey(const QFileInfo &info) {
    QString canonical = info.canonicalFilePath();
    if(!canonical.isEmpty())
        return canonical;
    return QDir::cleanPath(info.filePath());
}

QString selfWriteKey(const QString &path) {
    return selfWriteKey(QFileInfo(path));
}
} // namespace

DirectoryModel::DirectoryModel(QObject *parent)
    : QObject(parent) {
    scaler = new Scaler();

    connect(&dirManager, &DirectoryManager::fileRemoved, this, &DirectoryModel::onFileRemoved);
    connect(&dirManager, &DirectoryManager::fileAdded, this, &DirectoryModel::onFileAdded);
    connect(&dirManager, &DirectoryManager::fileRenamed, this, &DirectoryModel::onFileRenamed);
    connect(&dirManager, &DirectoryManager::fileModified, this, &DirectoryModel::onFileModified);
    connect(&dirManager, &DirectoryManager::scanApplied, this, &DirectoryModel::scanApplied);
    connect(&dirManager, &DirectoryManager::loaded, this, &DirectoryModel::loaded);
    connect(&dirManager, &DirectoryManager::sortingChanged, this, &DirectoryModel::onSortingChanged);
    connect(&loader, &Loader::loadFinished, this, &DirectoryModel::onImageReady);
    connect(&loader, &Loader::loadFailed, this, &DirectoryModel::onLoadFailed);
    connect(&loader, &Loader::loadCancelled, this, &DirectoryModel::onLoadCancelled);
}

DirectoryModel::~DirectoryModel() {
    loader.clearTasks();
    delete scaler;
}

size_t DirectoryModel::totalCount() const {
    return dirManager.totalCount();
}

int DirectoryModel::fileCount() const {
    return static_cast<int>(dirManager.fileCount());
}

int DirectoryModel::dirCount() const {
    return static_cast<int>(dirManager.dirCount());
}

int DirectoryModel::indexOfFile(const QString &filePath) const {
    return dirManager.indexOfFile(filePath);
}

int DirectoryModel::indexOfDir(const QString &filePath) const {
    return dirManager.indexOfDir(filePath);
}

SortingMode DirectoryModel::sortingMode() const {
    return dirManager.sortingMode();
}

const FSEntry &DirectoryModel::fileEntryAt(int index) const {
    return dirManager.fileEntryAt(index);
}

const QString &DirectoryModel::fileNameAt(int index) const {
    return dirManager.fileNameAt(index);
}

const QString &DirectoryModel::filePathAt(int index) const {
    return dirManager.filePathAt(index);
}

const QString &DirectoryModel::dirNameAt(int index) const {
    return dirManager.dirNameAt(index);
}

const QString &DirectoryModel::dirPathAt(int index) const {
    return dirManager.dirPathAt(index);
}

bool DirectoryModel::autoRefresh() {
    return dirManager.fileWatcherActive();
}

const QString DirectoryModel::directoryPath() const {
    return dirManager.directoryPath();
}

bool DirectoryModel::containsFile(const QString &filePath) const {
    return dirManager.containsFile(filePath);
}

bool DirectoryModel::containsDir(const QString &dirPath) const {
    return dirManager.containsDir(dirPath);
}

bool DirectoryModel::isEmpty() const {
    return dirManager.isEmpty();
}

bool DirectoryModel::isScanning() const {
    return dirManager.isScanning();
}

const QString &DirectoryModel::firstFile() const {
    return dirManager.firstFile();
}

const QString &DirectoryModel::lastFile() const {
    return dirManager.lastFile();
}

const QString &DirectoryModel::nextOf(const QString &filePath) const {
    return dirManager.nextOfFile(filePath);
}

const QString &DirectoryModel::prevOf(const QString &filePath) const {
    return dirManager.prevOfFile(filePath);
}

// -----------------------------------------------------------------------------
bool DirectoryModel::forceInsert(const QString &filePath) {
    return dirManager.forceInsertFileEntry(filePath);
}

bool DirectoryModel::insertFile(const QString &filePath) {
    return dirManager.insertFileEntry(filePath);
}

void DirectoryModel::setSortingMode(SortingMode mode) {
    dirManager.setSortingMode(mode);
}

void DirectoryModel::removeFile(const QString &filePath, bool trash, FileOpResult &result) {
    bool prevIgnore = dirManager.ignoreWatcherEvents();
    dirManager.setIgnoreWatcherEvents(true);
    auto watcherGuard = qScopeGuard([&]() {
        dirManager.setIgnoreWatcherEvents(prevIgnore);
    });

    if(trash)
        FileOperations::moveToTrash(filePath, result);
    else
        FileOperations::removeFile(filePath, result);

    if(result != FileOpResult::SUCCESS)
        return;

    dirManager.removeFileEntry(filePath);
}

void DirectoryModel::renameEntry(const QString &oldPath, const QString &newName, bool force, FileOpResult &result) {
    bool isDir = dirManager.isDir(oldPath);

    bool prevIgnore = dirManager.ignoreWatcherEvents();
    dirManager.setIgnoreWatcherEvents(true);
    auto watcherGuard = qScopeGuard([&]() {
        dirManager.setIgnoreWatcherEvents(prevIgnore);
    });

    FileOperations::rename(oldPath, newName, force, result);

    if(result != FileOpResult::SUCCESS)
        return;

    if (isDir) {
        dirManager.renameDirEntry(DirPath(oldPath),
                                 DirName(newName));
    } else {
        dirManager.renameFileEntry(FilePath(oldPath),
                                  FileName(newName));
    }
}

void DirectoryModel::removeDir(const QString &dirPath, bool trash, bool recursive, FileOpResult &result) {
    bool prevIgnore = dirManager.ignoreWatcherEvents();
    dirManager.setIgnoreWatcherEvents(true);
    auto watcherGuard = qScopeGuard([&]() {
        dirManager.setIgnoreWatcherEvents(prevIgnore);
    });

    if(trash) {
        FileOperations::moveToTrash(dirPath, result);
    } else {
        FileOperations::removeDir(dirPath, recursive, result);
    }

    if(result != FileOpResult::SUCCESS)
        return;

    dirManager.removeDirEntry(dirPath);
}

void DirectoryModel::copyFileTo(const QString &srcFile, const QString &destDirPath, bool force, FileOpResult &result) {
    FileOperations::copyFileTo(srcFile, destDirPath, force, result);
}

void DirectoryModel::moveFileTo(const QString &srcFile, const QString &destDirPath, bool force, FileOpResult &result) {
    bool prevIgnore = dirManager.ignoreWatcherEvents();
    dirManager.setIgnoreWatcherEvents(true);
    auto watcherGuard = qScopeGuard([&]() {
        dirManager.setIgnoreWatcherEvents(prevIgnore);
    });

    FileOperations::moveFileTo(srcFile, destDirPath, force, result);

    if(result == FileOpResult::SUCCESS) {
        if(destDirPath != this->directoryPath())
            dirManager.removeFileEntry(srcFile);
    }
}

// -----------------------------------------------------------------------------
bool DirectoryModel::setDirectory(const QString &path) {
    const bool changing = !samePath(dirManager.directoryPath(), path);
    const bool ok = dirManager.setDirectory(path);
    // 旧目录在途的解码不能落进新目录的缓存/视图；空路径 = 关闭目录，一并作废
    if(changing && (ok || path.isEmpty()))
        discardAllLoads();
    return ok;
}

void DirectoryModel::unload(int index) {
    unload(filePathAt(index));
}

void DirectoryModel::unload(const QString &filePath) {
    discardLoad(filePath);
    cache.remove(filePath);
}

bool DirectoryModel::rekey(const QString &oldPath, const QString &newPath,
                           const std::shared_ptr<Image> &authoritative) {
    if(oldPath == newPath)
        return true;

    // 解码在途时，显示对象可能比这次解码旧：不要用它占住新键，否则晚到的新
    // 像素会被 onImageReady() 的“缓存优先”分支挡掉。交给 rekeyPending() 把
    // 登记落到存活任务的键上即可。
    const bool loadPending = mPendingLoads.contains(oldPath)
                             || mPendingLoads.contains(newPath);
    const bool rekeyed = cache.rekey(oldPath, newPath,
                                     loadPending ? nullptr : authoritative);
    if(rekeyed) {
        // 缓存里已有权威对象：旧键/新键上尚未完成的异步解码都已成为过期结果。
        discardLoad(oldPath);
        discardLoad(newPath);
    } else {
        // 旧键不在缓存：加载可能仍在途（也可能没有权威对象可回填）。把登记
        // 与任务迁移到新键，结果到达后由 Core::onModelItemReady() 完成重锚。
        rekeyPending(oldPath, newPath);
    }
    return rekeyed;
}

void DirectoryModel::rekeyPending(const QString &oldPath, const QString &newPath) {
    if(oldPath == newPath || newPath.isEmpty() || !mPendingLoads.contains(oldPath))
        return;

    // 完成回调按任务身份送出结果，路径取任务表当前键。任务改挂成功、或保留
    // 模型键上已存在的任务，都会让结果以 newPath 送达；只有任务已结束这种
    // 异常窗口才不迁移登记。
    const Loader::RekeyResult result = loader.rekeyTask(oldPath, newPath);
    if(result == Loader::RekeyResult::NoTask)
        return;

    // 目标键上可能残留旧访问/旧拼写的缓存条目；它会在 onImageReady() 的
    // 缓存优先分支挡住刚落地的像素。无论任务改挂还是保留模型键上的任务，
    // 都先腾出键位，再把登记统一落到存活任务的键上。
    cache.remove(newPath);
    mPendingLoads.remove(oldPath);
    mPendingLoads.insert(newPath);
}

void DirectoryModel::discardLoad(const QString &filePath) {
    mPendingLoads.remove(filePath);
    loader.invalidate(filePath);
}

void DirectoryModel::discardAllLoads() {
    // 先整体摘出登记再逐条作废：invalidate() 会同步 emit loadCancelled，边遍历
    // 边让槽修改 QSet 是未定义的行为。摘出快照后同样不依赖信号重入。
    const QSet<QString> pending = std::exchange(mPendingLoads, QSet<QString>{});
    for(const QString &path : pending)
        loader.invalidate(path);
}

bool DirectoryModel::loaderBusy() const {
    return loader.isBusy();
}

void DirectoryModel::onImageReady(const std::shared_ptr<Image> &img, const QString &path) {
    // 只有本次请求仍登记在案才允许落缓存：本地编辑/保存、删除/改名、切换目录
    // 都会撤销登记并作废 Loader 任务，晚到结果不会覆盖用户编辑或复活已移除的条目。
    if(!mPendingLoads.remove(path))
        return;

    if(!img) {
        emit loadFailed(path);
        return;
    }

    // 极端情况下登记仍在但缓存已有条目（例如期间发生过直接写入）：以缓存为准，
    // 但仍把当前像素交给订阅方，避免等待中的导航收不到 imageReady。
    // 扫描重锚迁移/保留存活任务时已先清掉目标键，不会在这里命中旧拼写的像素。
    if(auto cached = cache.get(path)) {
        emit imageReady(cached, path);
        return;
    }

    // 键用请求路径而不是 img->filePath()：目录模型是缓存键的唯一来源；
    // 扫描重锚后由 Core::onModelItemReady() 再 rekey 到模型路径。
    cache.insert(path, img);
    emit imageReady(img, path);
}

void DirectoryModel::onLoadFailed(const QString &path) {
    if(mPendingLoads.remove(path))
        emit loadFailed(path);
}

void DirectoryModel::onLoadCancelled(const QString &path) {
    // 任务被取消/作废：不会再有任何回调（运行中任务的结果也会按身份丢弃），
    // 撤销登记即可。
    mPendingLoads.remove(path);
}

bool DirectoryModel::saveFile(const QString &filePath) {
    return saveFile(filePath, filePath);
}

bool DirectoryModel::saveFile(const QString &filePath, const QString &destPath) {
    if(!containsFile(filePath))
        return false;
    auto img = cache.get(filePath);
    if(!img)
        return false;

    // 大对象不要在保存调用栈里同步销毁；下一轮事件循环释放。
    const auto deferRelease = [this](std::shared_ptr<Image> oldImage) {
        if(!oldImage)
            return;
        QTimer::singleShot(0, this, [deferredImage = std::move(oldImage)]() mutable {
            deferredImage.reset();
        });
    };

    // 目标可能是模型里已有文件的另一种拼写（大小写/8.3 短名/符号链接）。
    // QSaveFile 会解析到链接目标再写入（悬空链接也写到目标路径），所以这里
    // 用同语义的 resolvedSaveTargetPath()；canonical 解析成功时它返回
    // canonical 形式，可直接作为模型查找键，再映射到模型实际路径。
    const QString resolvedTargetPath = resolvedSaveTargetPath(destPath);

    QString targetPath = destPath;
    if(!resolvedTargetPath.isEmpty()) {
        const int targetIndex = dirManager.indexOfFile(resolvedTargetPath);
        if(targetIndex >= 0)
            targetPath = dirManager.filePathAt(targetIndex);
    }

    const auto invalidateCache = [&](const QString &path) {
        // 不能用 samePath 跳过：源路径和链接别名可能是同一文件的不同缓存键，
        // 这里只保护已经重新插入的源键本身。
        if(path.isEmpty() || path == filePath)
            return;
        // 目标字节已被本次保存覆盖：目标上的在途解码（通常是 preload）也必须
        // 作废，否则晚到的旧像素会重新写回缓存，而 watcher 会把本次写当成自写。
        discardLoad(path);
        if(auto displaced = cache.take(path))
            deferRelease(std::move(displaced));
    };
    const auto ensureModelEntry = [&](const QString &path) {
        if(path.isEmpty())
            return;

        // 精确键失败时按 canonical / 平台路径规则回退，避免 Windows 大小写
        // 或 8.3 拼写把同一个目录项插入两次。
        int index = dirManager.indexOfFile(path);
        if(index < 0) {
            const QFileInfo pathInfo(path);
            // 符号链接不要用 canonical 去匹配目标条目：链接本身若不在模型里，
            // 应作为独立目录项插入，而不是把目标条目当链接更新。
            if(!pathInfo.isSymLink()) {
                const QString canonical = pathInfo.canonicalFilePath();
                if(!canonical.isEmpty())
                    index = dirManager.indexOfFile(canonical);
            }
            if(index < 0) {
                const int count = static_cast<int>(dirManager.fileCount());
                for(int i = 0; i < count; ++i) {
                    if(samePath(dirManager.filePathAt(i), path)) {
                        index = i;
                        break;
                    }
                }
            }
        }
        if(index >= 0) {
            dirManager.updateFileEntry(dirManager.filePathAt(index));
            return;
        }

        // 源路径的另一种拼写（大小写等）不需要再插一条；其他链接/真实目标
        // 是独立目录项，可以插入。
        if(samePath(path, filePath))
            return;
        // 只把当前目录内的条目加进模型；真实目标在其他目录时不要污染列表。
        if(samePath(QFileInfo(path).absolutePath(), QFileInfo(filePath).absolutePath()))
            dirManager.insertFileEntry(path);
    };

    // 保存成功后无条件登记目标文件状态（覆盖已有文件或另存为新文件都登记）。
    // watcher 的异步事件只有在 size+mtime 仍与本次写入一致时才抑制；
    // 外部修改会因状态不符而正常重载。
    const bool sameTarget = sameSaveTarget(targetPath, filePath);

    if(img->save(destPath)) {
        // 无论覆盖旧文件还是另存为新文件，都要登记目标状态：insertFileEntry()
        // 之后 watcher 的 ADDED/rename 可能晚于异步 loadPath() 到达，不登记会
        // 让新文件刚解码进缓存就被当成外部修改再触发一次重解码。
        //
        // 键统一在保存后取一次：目标可能到保存时才创建（此前目标不存在，
        // 对它调用 canonicalFilePath() 为空），也可能在解析后被外部删除/改名。
        // 保存后的 selfWriteKey(fi)（正常为 canonical）才是 watcher 事件
        // 实际使用的键；键与下面登记的 size/mtime 取自同一个 fi 快照。
        // 目标存在时它也与 canonical(resolvedTargetPath) 指向同一文件，
        // 可直接用于失效旧缓存（canonical/8.3 长名键），省掉对
        // resolvedTargetPath 再做一次 canonicalFilePath()。
        const QFileInfo fi(targetPath);
        const QString postSaveTargetKey =
            fi.exists() ? selfWriteKey(fi) : QString();

        if(!postSaveTargetKey.isEmpty()) {
            const quint64 token = ++mSelfWriteSerial;
            mSelfWrittenPaths.insert(postSaveTargetKey,
                {fi.size(), fi.lastModified().toMSecsSinceEpoch(), token});
            QTimer::singleShot(kSelfWriteSuppressMs, this, [this, postSaveTargetKey, token]() {
                auto it = mSelfWrittenPaths.find(postSaveTargetKey);
                if(it != mSelfWrittenPaths.end() && it->token == token)
                    mSelfWrittenPaths.erase(it);
            });
        }
        // 保存写入的最终像素已知；updateFileEntry() 会同步发出 fileModified，
        // 用作用域 guard 标记“自写”，让 onFileModified() 只刷新元数据、
        // 不清缓存重解码（save-as 的目标缓存已在上面显式 remove）。
        const bool prevSelfWrite = mSelfWrite;
        mSelfWrite = true;
        auto selfWriteGuard = qScopeGuard([&]() {
            mSelfWrite = prevSelfWrite;
        });

        if(sameTarget) {
            // replace：先刷新缓存字节计数（原图+编辑副本已合并），再刷新模型元数据。
            // 用模型里的 filePath（而不是可能为 8.3/不同大小写的 destPath）更新，
            // 否则 containsFile() 精确查找会 miss，FSEntry 元数据保持旧值。
            // 保存写入的像素比任何在途解码都新：作废任务并撤销登记，避免晚到结果覆盖。
            discardLoad(filePath);
            cache.insert(filePath, img);
            dirManager.updateFileEntry(filePath);

            // QSaveFile 实际写入 resolvedTargetPath；targetPath/destPath 可能是
            // 同一文件的其他缓存键或链接目录项，全部失效并刷新元数据。
            invalidateCache(targetPath);
            invalidateCache(destPath);
            invalidateCache(resolvedTargetPath);
            // canonical 解析成功时 postSaveTargetKey 与 resolvedTargetPath 相同，
            // 这次失效是幂等重复；解析失败时二者可能不同，保留它以覆盖保存前
            // canonical 为空、保存后才解析成功的情况。
            invalidateCache(postSaveTargetKey);
            ensureModelEntry(targetPath);
            ensureModelEntry(destPath);
            ensureModelEntry(resolvedTargetPath);
        } else {
            // save to new path (save as)
            // 目标真实路径、模型路径、链接拼写都可能已有旧缓存；全部失效。
            // postSaveTargetKey 补上保存后才出现的 canonical/8.3 长名键
            // （目标此前不存在时 resolvedTargetPath 只有父目录是 canonical）。
            invalidateCache(targetPath);
            invalidateCache(destPath);
            invalidateCache(resolvedTargetPath);
            invalidateCache(postSaveTargetKey);

            ensureModelEntry(targetPath);
            ensureModelEntry(destPath);
            ensureModelEntry(resolvedTargetPath);
        }
        return true;
    }
    return false;
}

// dirManager events
void DirectoryModel::onSortingChanged() {
    emit sortingChanged(sortingMode());
}

bool DirectoryModel::isExpectedSelfWrite(const QString &path) {
    if(mSelfWrittenPaths.isEmpty())
        return false;

    auto it = mSelfWrittenPaths.find(selfWriteKey(path));
    if(it == mSelfWrittenPaths.end())
        return false;

    // 只有磁盘状态仍等于本次保存结果时才抑制。若外部程序在抑制窗口内
    // 又改了文件，size/mtime 会不匹配：删掉标记，按外部修改处理。
    // 这里比较 size+mtime 而不是内容：避免每个 watcher 事件都读整文件；
    // 极端情况下“同尺寸且时间戳被保留”的外部改写仍会被当成自写。
    const QFileInfo fi(path);
    if(fi.exists()
       && fi.size() == it->size
       && fi.lastModified().toMSecsSinceEpoch() == it->modifiedMs) {
        return true;
    }

    mSelfWrittenPaths.erase(it);
    return false;
}

void DirectoryModel::onFileAdded(const QString &filePath) {
    // 自己保存的异步 add 事件：条目已在模型里，不要按“新增文件”再通知一次。
    if(isExpectedSelfWrite(filePath)) {
        emit fileModified(filePath);
        return;
    }
    emit fileAdded(filePath);
}

void DirectoryModel::onFileModified(const QString &filePath) {
    // reload() 自己刷新元数据产生的信号：重载马上会按新内容重新解码，
    // 不能再外发触发订阅方 reload()（会递归/重复提交）。
    if(mReloadInProgress)
        return;

    if(mSelfWrite) {
        // 同步 updateFileEntry() 发出的信号：缓存已是最终像素。
        emit fileModified(filePath);
        return;
    }
    // watcher 异步补发的自写事件：状态仍匹配才跳过重解码。
    if(isExpectedSelfWrite(filePath)) {
        emit fileModified(filePath);
        return;
    }

    // 外部修改：让缓存失效并后台重载。不能走 priority 通道 —— 那会 bump
    // 代际并 clearTasks()，把用户正在等待的翻页加载取消/丢弃。
    // 在途解码可能读的是修改前的字节：一并作废，否则晚到结果会把外部修改覆盖回去。
    const bool wasCached = cache.take(filePath) != nullptr;
    if(wasCached || mPendingLoads.contains(filePath)) {
        discardLoad(filePath);
        scheduleDecode(filePath, false);
    }

    emit fileModified(filePath);
}

void DirectoryModel::onFileRemoved(const QString &filePath, int index) {
    // QSaveFile 的原子替换在部分平台会先报 REMOVED：本次保存且磁盘状态
    // 仍匹配时不能当成真删除，否则 Core 会跳到下一张图。
    if(isExpectedSelfWrite(filePath)) {
        emit fileModified(filePath);
        return;
    }

    // 外部原子替换也可能是 REMOVED 但文件仍在：只对已缓存或有在途解码的路径做一次
    // stat，避免批量删除时在 GUI 线程为每个未缓存文件调用 QFileInfo::exists()。
    if((cache.contains(filePath) || mPendingLoads.contains(filePath))
       && QFileInfo::exists(filePath)) {
        onFileModified(filePath);
        return;
    }

    unload(filePath);
    emit fileRemoved(filePath, index);
}

void DirectoryModel::onFileRenamed(const QString &fromPath, int indexFrom, const QString &toPath, int indexTo) {
    // QSaveFile 的临时文件 -> 目标路径 rename 也走这里：目标缓存已是本次
    // 保存的最终像素，不能按普通覆盖重命名失效。
    if(isExpectedSelfWrite(toPath)) {
        emit fileModified(toPath);
        return;
    }
    unload(fromPath);
    // 覆盖式重命名（toPath 已存在）会让目标路径的缓存像素过期。
    unload(toPath);
    emit fileRenamed(fromPath, indexFrom, toPath, indexTo);
}

bool DirectoryModel::isLoaded(int index) const {
    return cache.contains(filePathAt(index));
}

bool DirectoryModel::isLoaded(const QString& filePath) const {
    return cache.contains(filePath);
}

std::shared_ptr<Image> DirectoryModel::cachedImage(const QString &filePath) {
    return cache.get(filePath);
}

void DirectoryModel::updateImage(const QString &filePath, const std::shared_ptr<Image> &img,
                                 bool notifyView) {
    if(!containsFile(filePath))
        return;

    // 本地写入（旋转/裁剪/丢弃编辑）比任何在途解码都新：作废 Loader 任务并撤销
    // 登记，晚到的解码结果随后会被 Loader 按任务身份丢弃。
    discardLoad(filePath);

    // insert 返回"是否新增"：已存在则原地更新（返回 false），免去一次 contains 加锁查找。
    // ⭐ 键必须用调用方给出的 filePath：rekey 之后缓存键是枚举路径，而 img 内部
    // 仍保存加载时的路径，按对象路径插入会把旧键重新建出来（同一张图两份条目）
    if(cache.insert(filePath, img))
        emit imageReady(img, filePath);
    else if(notifyView)
        emit imageUpdated(filePath);
}

void DirectoryModel::load(const QString &filePath) {
    scheduleDecode(filePath, true);
}

void DirectoryModel::scheduleDecode(const QString &filePath, bool priority) {
    if(!containsFile(filePath))
        return;

    if(loader.isLoading(filePath)) {
        if(mPendingLoads.contains(filePath)) {
            // 已在途：优先级请求只需把它提升为当前图，避免早先 preload 的代际
            // 在翻页后被当作过期结果丢弃。
            if(priority) {
                loader.loadAsyncPriority(filePath);
                // clearTasks() 可能取消并重启排队中的同一路径：重新登记新任务。
                mPendingLoads.insert(filePath);
            }
            return;
        }
        // 任务仍在跑但登记已被本地更新/删除/切换目录作废：先让 Loader 丢弃它，
        // 再按本次请求重新解码 —— 否则旧结果被丢弃后该路径将永远无人加载。
        discardLoad(filePath);
    }

    if (auto img = cache.get(filePath)) {
        emit imageReady(img, filePath);
        return;
    }

    // 解码一律交给 Loader worker；登记在案的结果才允许进入缓存/视图。
    mPendingLoads.insert(filePath);
    if(priority)
        loader.loadAsyncPriority(filePath);
    else
        loader.loadAsync(filePath);
}

void DirectoryModel::reload(const QString &filePath) {
    if(!containsFile(filePath))
        return;

    // 用户显式重载：即使条目已被淘汰/缓存禁用也要重新调度，且要能压过在途的
    // 旧解码。先作废旧任务再刷新元数据；刷新期间 mReloadInProgress 会吞掉
    // updateFileEntry() 同步发出的 fileModified，重载本身随后会提交新的解码。
    discardLoad(filePath);
    cache.remove(filePath);
    {
        QScopedValueRollback<bool> reloadGuard(mReloadInProgress, true);
        dirManager.updateFileEntry(filePath);
    }
    scheduleDecode(filePath, true);
}

void DirectoryModel::preload(const QString &filePath) {
    if(containsFile(filePath) && !cache.contains(filePath))
        scheduleDecode(filePath, false);
}
