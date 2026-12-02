#include "directorymodel.h"
#include "sourcecontainers/fsentry.h"
#include <QScopeGuard>
#include <QTimer>

DirectoryModel::DirectoryModel(QObject *parent)
    : QObject(parent) {
    scaler = new Scaler();

    connect(&dirManager, &DirectoryManager::fileRemoved, this, &DirectoryModel::onFileRemoved);
    connect(&dirManager, &DirectoryManager::fileAdded, this, &DirectoryModel::onFileAdded);
    connect(&dirManager, &DirectoryManager::fileRenamed, this, &DirectoryModel::onFileRenamed);
    connect(&dirManager, &DirectoryManager::fileModified, this, &DirectoryModel::onFileModified);
    connect(&dirManager, &DirectoryManager::loaded, this, &DirectoryModel::loaded);
    connect(&dirManager, &DirectoryManager::sortingChanged, this, &DirectoryModel::onSortingChanged);
    connect(&loader, &Loader::loadFinished, this, &DirectoryModel::onImageReady);
    connect(&loader, &Loader::loadFailed, this, &DirectoryModel::loadFailed);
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
    return dirManager.setDirectory(path);
}

void DirectoryModel::unload(int index) {
    QString filePath = this->filePathAt(index);
    cache.remove(filePath);
}

void DirectoryModel::unload(const QString &filePath) {
    cache.remove(filePath);
}

bool DirectoryModel::rekey(const QString &oldPath, const QString &newPath,
                           const std::shared_ptr<Image> &authoritative) {
    return cache.rekey(oldPath, newPath, authoritative);
}

bool DirectoryModel::loaderBusy() const {
    return loader.isBusy();
}

void DirectoryModel::onImageReady(const std::shared_ptr<Image> &img, const QString &path) {
    if(!img) {
        emit loadFailed(path);
        return;
    }

    // ✅ 直接insert即可，内部自动处理存在的情况（原地更新 + 移到MRU头）。
    // 键用加载路径而不是 img->filePath()：目录模型是缓存键的唯一来源
    // （见 Cache::insert 注释），扫描完成后 rekey 到枚举路径才不会分叉
    cache.insert(path, img);
    emit imageReady(img, path);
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

    // 同路径保存：先登记，watcher 的异步 modify/add 事件到达时消费一次。
    // 只有同路径覆盖需要；另存为的新路径本来就要正常插入/加载。
    const bool samePath = (filePath == destPath);
    if(samePath)
        mSelfWrittenPaths.insert(destPath);

    if(img->save(destPath)) {
        if(samePath) {
            // 极少数平台 watcher 可能不送事件：超时后清掉标记，避免吞掉后续
            // 一次真正的“外部修改”。
            QTimer::singleShot(2000, this, [this, destPath]() {
                mSelfWrittenPaths.remove(destPath);
            });
        }
        // 保存写入的是缓存里同一个 Image 对象（ImageStatic::save 已把编辑缓冲区
        // 交换成源图）。updateFileEntry() 会同步发出 fileModified；用一个作用域
        // guard 标记“自写”，让 onFileModified() 只刷新元数据、不清缓存重解码。
        const bool prevSelfWrite = mSelfWrite;
        mSelfWrite = true;
        auto selfWriteGuard = qScopeGuard([&]() {
            mSelfWrite = prevSelfWrite;
        });

        if(filePath == destPath) {
            // replace
            dirManager.updateFileEntry(destPath);
            // 保存后原图/编辑副本合并成一份，刷新缓存字节计数（不重新解码）
            cache.insert(filePath, img);
        } else {
            // save to new path (save as)
            // only manage files in the same directory
            QFileInfo fiSrc(filePath);
            QFileInfo fiDest(destPath);
            if(fiSrc.absolutePath() == fiDest.absolutePath()) {
                // 先查模型再决定分支，避免 overwrite 路径上 insertFileEntry
                // 多做一次 directory_entry stat 后才在 containsFile 处失败
                if(dirManager.containsFile(destPath)) {
                    // destination file exists - overwrite
                    dirManager.updateFileEntry(destPath);
                } else if(dirManager.insertFileEntry(destPath)) {
                    // 新文件已插入，insertFileEntry 内部已 emit fileAdded，此处不再重复 emit
                }
            }
        }
        return true;
    }
    if(samePath)
        mSelfWrittenPaths.remove(destPath);
    return false;
}

// dirManager events
void DirectoryModel::onSortingChanged() {
    emit sortingChanged(sortingMode());
}

void DirectoryModel::onFileAdded(const QString &filePath) {
    // 自己保存的异步 add 事件：条目已在模型里，不要按“新增文件”再通知一次。
    if(mSelfWrittenPaths.remove(filePath)) {
        emit fileModified(filePath);
        return;
    }
    emit fileAdded(filePath);
}

void DirectoryModel::onFileModified(const QString &filePath) {
    if(mSelfWrite) {
        // 同步 updateFileEntry() 发出的信号：缓存已是最终像素。
        emit fileModified(filePath);
        return;
    }
    // watcher 异步补发的自写事件：消费一次标记，跳过重解码。
    if(mSelfWrittenPaths.remove(filePath)) {
        emit fileModified(filePath);
        return;
    }

    // 外部修改：让缓存失效并按需重载（这里仍保持同步，见异步重载计划）。
    if(cache.take(filePath))
        load(filePath, false);

    emit fileModified(filePath);
}

void DirectoryModel::onFileRemoved(const QString &filePath, int index) {
    // QSaveFile 的原子替换在部分平台会先报 REMOVED：文件仍在磁盘时不能当成
    // 真删除，否则 Core 会跳到下一张图。
    if(mSelfWrittenPaths.remove(filePath) || QFileInfo::exists(filePath)) {
        emit fileModified(filePath);
        return;
    }
    unload(filePath);
    emit fileRemoved(filePath, index);
}

void DirectoryModel::onFileRenamed(const QString &fromPath, int indexFrom, const QString &toPath, int indexTo) {
    unload(fromPath);
    emit fileRenamed(fromPath, indexFrom, toPath, indexTo);
}

bool DirectoryModel::isLoaded(int index) const {
    return cache.contains(filePathAt(index));
}

bool DirectoryModel::isLoaded(const QString& filePath) const {
    return cache.contains(filePath);
}

std::shared_ptr<Image> DirectoryModel::getImageAt(int index) {
    return getImage(filePathAt(index));
}

// returns cached image
// if image is not cached, loads it in the main thread
// for async access use loadAsync(), then catch onImageReady()
std::shared_ptr<Image> DirectoryModel::getImage(const QString &filePath) {
    if (auto img = cache.get(filePath))
        return img;
    return loader.load(filePath);
}

std::shared_ptr<Image> DirectoryModel::cachedImage(const QString &filePath) {
    return cache.get(filePath);
}

void DirectoryModel::updateImage(const QString &filePath, const std::shared_ptr<Image> &img) {
    if(!containsFile(filePath))
        return;

    // insert 返回"是否新增"：已存在则原地更新（返回 false），免去一次 contains 加锁查找。
    // ⭐ 键必须用调用方给出的 filePath：rekey 之后缓存键是枚举路径，而 img 内部
    // 仍保存加载时的路径，按对象路径插入会把旧键重新建出来（同一张图两份条目）
    if(cache.insert(filePath, img))
        emit imageReady(img, filePath);
    else
        emit imageUpdated(filePath);
}

void DirectoryModel::load(const QString &filePath, bool asyncHint) {
    if(!containsFile(filePath) || loader.isLoading(filePath))
        return;

    if (auto img = cache.get(filePath)) {
        emit imageReady(img, filePath);
        return;
    }

    if(asyncHint) {
        loader.loadAsyncPriority(filePath);
        return;
    }

    auto img = loader.load(filePath);
    if(img) {
        cache.insert(filePath, img);
        emit imageReady(img, filePath);
    } else {
        emit loadFailed(filePath);
    }
}

void DirectoryModel::reload(const QString &filePath) {
    if(cache.contains(filePath)) {
        cache.remove(filePath);
        dirManager.updateFileEntry(filePath);
        load(filePath, false);
    }
}

void DirectoryModel::preload(const QString &filePath) {
    if(containsFile(filePath) && !cache.contains(filePath))
        loader.loadAsync(filePath);
}