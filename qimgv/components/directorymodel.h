#pragma once
#include <QObject>
#include <QHash>
#include "cache/cache.h"
#include "directorymanager/directorymanager.h"
#include "scaler/scaler.h"
#include "loader/loader.h"
#include "utils/fileoperations.h"

class DirectoryModel : public QObject {
    Q_OBJECT
public:
    explicit DirectoryModel(QObject *parent = nullptr);
    ~DirectoryModel();
    Scaler *scaler;
    void load(const QString &filePath, bool asyncHint);
    void preload(const QString &filePath);
    int fileCount() const;
    int dirCount() const;
    int indexOfFile(const QString &filePath) const;
    int indexOfDir(const QString &filePath) const;
    const QString &fileNameAt(int index) const;
    bool containsFile(const QString &filePath) const;
    bool isEmpty() const;
    // 目录枚举在 worker 线程进行：true 表示当前目录列表尚未就绪（loaded 未发出）
    bool isScanning() const;
    const QString &nextOf(const QString &filePath) const;
    const QString &prevOf(const QString &filePath) const;
    const QString &firstFile() const;
    const QString &lastFile() const;
    bool forceInsert(const QString &filePath);
    // 后缀校验后增量插入（用于显式打开不在当前列表中的文件）；内部会 emit fileAdded
    bool insertFile(const QString &filePath);
    void copyFileTo(const QString &srcFile, const QString &destDirPath, bool force, FileOpResult &result);
    void moveFileTo(const QString &srcFile, const QString &destDirPath, bool force, FileOpResult &result);
    void renameEntry(const QString &oldFilePath, const QString &newName, bool force, FileOpResult &result);
    void removeFile(const QString &filePath, bool trash, FileOpResult &result);
    void removeDir(const QString &dirPath, bool trash, bool recursive, FileOpResult &result);
    bool setDirectory(const QString &path);
    void unload(int index);
    bool loaderBusy() const;
    std::shared_ptr<Image> getImageAt(int index);
    std::shared_ptr<Image> getImage(const QString &filePath);
    // 仅查缓存，绝不触发解码（GUI 线程 resize/滚轮等高频路径使用）
    std::shared_ptr<Image> cachedImage(const QString &filePath);
    // notifyView=false：只刷新缓存字节，不 emit imageUpdated（另存为丢弃源文件
    // 编辑副本时避免先回退视图）。
    void updateImage(const QString &filePath, const std::shared_ptr<Image> &img,
                     bool notifyView = true);
    void setSortingMode(SortingMode mode);
    SortingMode sortingMode() const;
    // 目录扫描完成后把图片缓存的键从用户传入路径改为枚举路径（Core::onModelLoaded），
    // 否则按当前路径做的 isLoaded()/cachedImage() 精确查找会全部 miss。
    // 被改键的对象是权威对象：新键若属于另一对象（同一文件的另一次加载），会被它覆盖，
    // 保证成功后 cachedImage(newPath) 命中的就是当前显示的那个对象，不会留下两份条目。
    // 旧键已被淘汰时用 authoritative（调用方仍持有、且确认属于该路径的对象）回填，
    // 不重新解码；authoritative 为空则返回 false（加载仍在途，等 onModelItemReady 补）。
    bool rekey(const QString &oldPath, const QString &newPath,
               const std::shared_ptr<Image> &authoritative = nullptr);
    const QString directoryPath() const;
    void unload(const QString &filePath);
    bool isLoaded(int index) const;
    bool isLoaded(const QString& filePath) const;
    void reload(const QString &filePath);
    const QString &filePathAt(int index) const;
    const FSEntry &fileEntryAt(int index) const;
    size_t totalCount() const;
    const QString &dirNameAt(int index) const;
    const QString &dirPathAt(int index) const;
    bool autoRefresh();
    bool saveFile(const QString &filePath);
    bool saveFile(const QString &filePath, const QString &destPath);
    bool containsDir(const QString &dirPath) const;

signals:
    void fileRemoved(const QString &filePath, int index);
    void fileRenamed(const QString &fromPath, int indexFrom, const QString &toPath, int indexTo);
    void fileAdded(QString filePath);
    void fileModified(QString filePath);
    void loaded(QString filePath);
    void loadFailed(const QString &path);
    void sortingChanged(SortingMode);
    void indexChanged(int oldIndex, int index);
    void imageReady(std::shared_ptr<Image> img, const QString&);
    void imageUpdated(QString filePath);

private:
    DirectoryManager dirManager;
    Loader loader;
    Cache cache;
    // 自己发起保存时置位：DirectoryManager::updateFileEntry() 会同步 emit
    // fileModified，但这个变更的最终像素已经在缓存对象里，不能按外部修改把
    // 条目丢掉再同步重解码一遍。
    bool mSelfWrite = false;
    // QSaveFile 提交后 watcher 还会异步补 modify/add/remove 事件。不能只按
    // 路径判断来源，否则窗口期内真正的外部修改会被吞掉；记录保存后的
    // size+mtime，事件到达时文件状态仍一致才认为是本次保存。
    struct SelfWriteState {
        qint64 size = 0;
        qint64 modifiedMs = 0;
        quint64 token = 0;
    };
    QHash<QString, SelfWriteState> mSelfWrittenPaths;
    quint64 mSelfWriteSerial = 0;
    bool isExpectedSelfWrite(const QString &path);

private slots:
    void onImageReady(const std::shared_ptr<Image> &img, const QString &path);
    void onSortingChanged();
    void onFileAdded(const QString &filePath);
    void onFileRemoved(const QString &filePath, int index);
    void onFileRenamed(const QString &fromPath, int indexFrom, const QString &toPath, int indexTo);
    void onFileModified(const QString &filePath);
};