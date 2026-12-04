#pragma once

#include <QObject>
#include <QDebug>
#include <QMutex>
#include <QClipboard>
#include <QDrag>
#include <QDesktopServices>
#include <QTranslator>
#include <QSettings>
#include <QHash>
#include <QImage>
#include "appversion.h"
#include "settings.h"
#include "components/directorymanager/directorymanager.h"
#include "components/directorymodel.h"
#include "components/scriptmanager/scriptmanager.h"
#include "gui/mainwindow.h"
#include "utils/randomizer.h"
#include "gui/dialogs/printdialog.h"
#include "utils/imagefactory.h"

#ifdef __GLIBC__
#include <malloc.h>
#endif

// 目录异步扫描后需要打开的目标图（切目录/以目录启动时用）
enum class PendingOpen {
    None,
    First,
    Last
};

struct State {
    bool hasActiveImage = false;
    // ⭐ 目录枚举是异步的：列表就绪（onModelLoaded）后才打开首图/末图，
    // 取代原先"先开单文件、再延迟 40ms 扫描目录"的补丁式时序
    PendingOpen pendingOpen = PendingOpen::None;
    QString currentFilePath = "";
    QString directoryPath = "";
    std::shared_ptr<Image> currentImg;
    // currentImg 对应的模型键。Image::mPath 保留加载时的用户拼写（保存语义），
    // 目录扫描/大小写/8.3 重锚后可能与模型键不同；缓存淘汰后仍要能找回显示的图。
    QString currentImageKey;
    bool slideshowActive = false;
    bool shuffle = false;
    bool isEdited = false;
};

enum MimeDataTarget {
    TARGET_CLIPBOARD,
    TARGET_DROP
};

class Core : public QObject {
    Q_OBJECT
public:
    Core();
    void showGui();

signals:
    void firstImageReady();

public slots:
    void updateInfoString();
    bool loadPath(const QString& path);

private:
    void initGui();
    void initComponents();
    void connectComponents();
    void initActions();
    void loadTranslation();
    void onUpdate();
    void onFirstRun();

    // ui stuff
    std::unique_ptr<MW> mw;

    State state;
    bool loopSlideshow, shuffle, slideshow;
    FolderEndAction folderEndAction;

    // components
    std::shared_ptr<DirectoryModel> model;
    // next/prevDirectory 复用：内部按父目录 mtime 缓存子目录列表，避免每次按键全量重扫
    DirectoryManager siblingDirs;

    QString lastClipboardSaveFormat = "jxl";

    void rotateByDegrees(int degrees);
    void reset();
    bool setDirectory(const QString& path);
    // 把当前图从用户拼写锚到模型枚举路径；true = 当前图已在模型里。
    bool reanchorCurrentPath();
    // 扫描列表变化后的统一重锚入口：无标记时只做幂等重锚；当前图正是扫描
    // 快照漏掉的那张时，锚定后强制重解码，仍锚不上则保留标记返回 false。
    // restoredPath 是 watcher ADD 实际带回来的模型路径，恢复时优先用它。
    bool refreshCurrentPathAfterScan(const QString &restoredPath = QString());
    // 关闭当前显示并清空其状态；返回关闭前是否有活动图（决定是否补发
    // firstImageReady，保证以文件启动时窗口一定会显示）。
    bool closeCurrentImage();
    // 扫描快照漏掉当前图且已确认磁盘上消失：撤掉旧显示，保留恢复标记。
    void closeScanMissedCurrentImage();

    QMimeData *getMimeDataForImage(const std::shared_ptr<Image>& img, MimeDataTarget target);
    QTranslator *translator = nullptr;

    // 复用 QSettings 实例，避免每次访问注册表都重建（含锁开销）
    QSettings appSettings;
    // 编辑图临时导出时的 cacheKey 缓存（随文件删除/改名/reset 失效）
    QHash<QString, qint64> editedImageCacheKeys;
    // currentSelection() 复用单元素列表，避免每次调用分配
    QList<QString> mCurrentSelection;
    // 扫描快照里缺当前图时的用户拼写。重放按模型拼写处理修改/替换，看不到
    // 旧键上的缓存与 pending：若重放中或之后才回到模型，必须重新锚定并重解码。
    // 确认文件已消失时会关闭显示但保留此标记，watcher 补发 ADD 时按它恢复；
    // 此时 currentFilePath 为空，标记是唯一的恢复目标。
    QString scanMissedCurrentPath;
    // setupFullUi 与版本检查只调度一次
    bool fullUiInitialized = false;

    Randomizer randomizer;
    void syncRandomizer();
    // 排序会改变文件下标，而乱序置换建立在下标之上；因此在排序前后重映射置换
    void applySortingMode(SortingMode mode);
    void remapShuffleIndices(const QList<QString>& previousOrder);
    

    void attachModel(std::unique_ptr<DirectoryModel> _model);
    const QString &selectedPath();
    void guiSetImage(const std::shared_ptr<Image>& img);
    QTimer slideshowTimer;

    void startSlideshowTimer();
    void startSlideshow();
    void stopSlideshow();

    bool saveFile(const QString &filePath, const QString &newPath);
    bool saveFile(const QString &filePath);

    // 返回已驻留（缓存或当前显示中）的图片；绝不触发同步解码。
    // 异步加载尚未完成/缓存已淘汰时返回 nullptr，调用方需自行处理。
    std::shared_ptr<Image> residentImage(const QString &filePath);
    std::shared_ptr<Image> currentImage();
    // 加载/失败回调携带的可能是用户拼写（大小写/8.3/词法差异），先映射回
    // 模型条目再判断是否当前图，避免重锚后回调被误判成别的文件。符号链接是
    // 独立目录项：在模型里时按精确键命中，不会被 canonical 回退合并到目标。
    bool isCurrentFile(const QString &filePath) const;
    // 路径是否指向“扫描快照漏掉、等待 watcher 恢复”的当前图。标记保存的是
    // 用户拼写，事件路径可能是 8.3/大小写变体，需要按平台规则比较。
    bool isScanMissedCurrentPath(const QString &filePath) const;
    // 异步解码在途时，基于像素的动作无法执行：明确提示，避免静默丢失。
    void reportImageNotReady();
    std::shared_ptr<ImageStatic> getEditableImage(const QString &filePath);
    const QList<QString> &currentSelection();

    template<typename Func, typename... Args>
    void edit_template(bool save, const QString& action, Func editFunc, Args&&... as) {
        if(model->isEmpty())
            return;
        if(save && !mw->showConfirmation(action, tr("Perform action \"") + action + "\"? \n\n" + tr("Changes will be saved immediately.")))
            return;

        // 优化：预先提取选中路径，避免循环内重复调用
        const auto& paths = currentSelection();
        for(const auto& path : paths) {
            auto img = getEditableImage(path);
            if(!img) {
                // 动图/视频不支持像素编辑；只有“图还没解码出来”才提示。
                if(!residentImage(path))
                    reportImageNotReady();
                continue;
            }
            const auto source = img->getImage();
            if(!source) {
                mw->showError(tr("Could not open image"));
                continue;
            }

            QImage result = editFunc(*source, as...);
            
            // 优化：返回值安全移动，消除一次QImage拷贝
            img->setEditedImage(std::make_unique<QImage>(std::move(result)));
            
            model->updateImage(path, std::static_pointer_cast<Image>(img));
            if(save) {
                saveFile(path);
                if(state.currentFilePath != path)
                    model->unload(path);
            }
        }
        if(state.hasActiveImage) {
            auto img = currentImage();
            state.isEdited = img && img->isEdited();
        }
        updateInfoString();
    }

    void doInteractiveCopy(const QString& path, const QString& destDirectory, DialogResult &overwriteFiles);
    void doInteractiveMove(const QString& path, const QString& destDirectory, DialogResult &overwriteFiles);

private slots:
    void readSettings();
    void nextImage();
    void prevImage();
    void nextImageSlideshow();
    void jumpToFirst();
    void jumpToLast();
    void onModelItemReady(const std::shared_ptr<Image>& img, const QString& path);
    void onModelItemUpdated(const QString& fileName);
    void onModelListRebuilt();
    void onModelSortingChanged(SortingMode mode);
    void onToggleImageInfo();
    void onLoadFailed(const QString &path);
    void rotateLeft();
    void rotateRight();
    void close();
    void scalingRequest(QSize size, quint64 viewerToken);
    void onScalingFinished(const QImage& scaled, const ScalerRequest& req);
    void copyCurrentFile(const QString& destDirectory);
    void moveCurrentFile(const QString& destDirectory);
    void copyPathsTo(const QList<QString>& paths, const QString& destDirectory);
    void interactiveCopy(const QList<QString>& paths, const QString& destDirectory);
    void interactiveMove(const QList<QString>& paths, const QString& destDirectory);
    void movePathsTo(const QList<QString>& paths, const QString& destDirectory);
    FileOpResult removeFile(const QString& fileName, bool trash);
    void onFileRemoved(const QString& filePath, int index);
    void onFileRenamed(const QString& fromPath, int indexFrom, const QString& toPath, int indexTo);
    void onFileAdded(const QString& filePath);
    void onFileModified(const QString& filePath);
    void showResizeDialog();
    void resize(QSize size);
    void flipH();
    void flipV();
    void crop(QRect rect);
    void cropAndSave(QRect rect);
    void discardEdits();
    void toggleCropPanel();
    void toggleFullscreenInfoBar();
    void requestSavePath();
    void saveCurrentFile();
    void saveCurrentFileAs(const QString& destPath);
    // notifyView=false 用于另存为：只丢弃 A 的编辑副本并刷新缓存字节，
    // 不触发 imageUpdated/视图 reset，等待 B 加载后自然替换。
    void discardEditsInternal(const QString &filePath, bool notifyView);
    void runScript(const QString& scriptName);
    void setWallpaper();
    void removePermanent();
    void moveToTrash();
    void reloadImage();
    void reloadImage(const QString& fileName);
    void copyFileClipboard();
    void copyPathClipboard();
    void openFromClipboard();
    void renameCurrentSelection(const QString& newName);
    void sortBy(SortingMode mode);
    void sortByName();
    void sortByTime();
    void sortBySize();
    void showRenameDialog();
    void onDraggedOut();
    void onDropIn(const QMimeData *mimeData, QObject* source);
    void toggleShuffle();
    void onModelLoaded();
    void outputError(const FileOpResult &error) const;
    void showOpenDialog();
    void showInDirectory();
    bool loadFileIndex(int index, bool preload);
    void enableDocumentView();
    void toggleSlideshow();
    void onPlaybackFinished();
    void loadParentDir();
    void nextDirectory();
    void prevDirectory(bool selectLast);
    void prevDirectory();
    void print();
    // 目录列表就绪后打开 state.pendingOpen 指定的图片；空目录则补发 firstImageReady
    void openPendingImage();
};
