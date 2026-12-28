#include "core.h"
#include "utils/pathutils.h"
#include <QSettings>
#include <QMimeData>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <vector>

#ifdef __WIN32
#include <tchar.h>
#endif

namespace {
// 目录扫描完成后，模型里保存的是枚举得到的实际路径；用户传入的路径在 Windows 上
// 可能只有大小写不同。indexOfFile() 是精确哈希查找，这里在精确查找失败时按平台
// 规则回退一次，返回模型内实际路径，保证后续 nextOf/prevOf/indexOfFile 可用。
// 只在平台差异真实存在时才走线性回退；模型内路径本身已是 cleanPath 的绝对路径，
// 因此逐项比较不再重复清理（零分配）。
int findModelFileIndex(const DirectoryModel &model, const QString &path,
                       QString *actualPath)
{
    const int exact = model.indexOfFile(path);
    if (exact >= 0) {
        if (actualPath)
            *actualPath = model.filePathAt(exact);
        return exact;
    }

#if defined(Q_OS_WIN)
    // 小目录线性比较足够便宜，不值得为一次 fallback 再 stat；只有大目录或
    // 8.3 短名（路径含 '~'，线性比较无法还原真实长名）才先让文件系统给出
    // 真实路径（一次 syscall），通常能直接命中哈希。
    if(model.fileCount() > 64 || path.contains(QLatin1Char('~'))) {
        const QString canonical = QFileInfo(path).canonicalFilePath();
        if(!canonical.isEmpty() && canonical != path) {
            const int canonicalIndex = model.indexOfFile(canonical);
            if(canonicalIndex >= 0) {
                if (actualPath)
                    *actualPath = model.filePathAt(canonicalIndex);
                return canonicalIndex;
            }

            // 模型键沿用扫描目录的原始拼写：目录若是 8.3 短名，canonical
            // 前缀与索引不一致。canonical 已把文件名还原成长拼写，先用它
            // 廉价筛出同名候选，再对少量候选做一次 canonical 确认。
            const QString canonicalName = QFileInfo(canonical).fileName();
            const int count = model.fileCount();
            for (int i = 0; i < count; ++i) {
                const QString &candidate = model.filePathAt(i);
                // 与 FSEntry::extractFileName 同规则，但返回视图、不分配：
                // Qt 路径通常只用 '/'，Windows 原生拼写也要能取到 basename。
                const qsizetype separator = qMax(candidate.lastIndexOf(QLatin1Char('/')),
                                                 candidate.lastIndexOf(QLatin1Char('\\')));
                const QStringView candidateName = QStringView(candidate).mid(separator + 1);
                if(candidateName.compare(QStringView(canonicalName), Qt::CaseInsensitive) != 0)
                    continue;
                if(samePath(QFileInfo(candidate).canonicalFilePath(), canonical)) {
                    if (actualPath)
                        *actualPath = candidate;
                    return i;
                }
            }
        }
    }

    const QString target = QDir::cleanPath(path);
    const int count = model.fileCount();
    for (int i = 0; i < count; ++i) {
        const QString &candidate = model.filePathAt(i);
        if (candidate.compare(target, Qt::CaseInsensitive) == 0) {
            if (actualPath)
                *actualPath = candidate;
            return i;
        }
    }
#endif
    return -1;
}
} // namespace

Core::Core()
        : loopSlideshow(false),
            shuffle(false),
            slideshow(false),
            folderEndAction(FOLDER_END_NO_ACTION)
{
    loadTranslation();
    initGui();
    initComponents();
    connectComponents();
    initActions();
    readSettings();
    slideshowTimer.setSingleShot(true);
    connect(settings, &Settings::settingsChanged, this, &Core::readSettings);
    connect(settings, &Settings::scriptsSaveRefused, this, [this]() {
        mw->showMessage(tr("Scripts not saved: config has too many entries."), 4000);
    });

    lastClipboardSaveFormat = appSettings.value("clipboard/saveFormat", "jxl").toString().toLower();
    if(lastClipboardSaveFormat.isEmpty())
        lastClipboardSaveFormat = "jxl";
}

void Core::readSettings() {
    loopSlideshow = settings->loopSlideshow();
    folderEndAction = settings->folderEndAction();
    slideshowTimer.setInterval(settings->slideshowInterval());
    // ⭐ 此处原先会 syncRandomizer()（O(n) Fisher-Yates）：settingsChanged 是粗粒度信号，
    // 连改透明网格都会触发无意义的重新洗牌，还会打乱正在进行的乱序播放顺序。
    // syncRandomizer() 不读取任何设置值：目录切换（onModelLoaded/attachModel）与
    // 手动开关 shuffle 时已各自同步，故不再随设置变化重洗
}

void Core::showGui() {

    if(mw && !mw->isVisible()) {
        // ⭐ 关键：先设置为透明（避免首帧被看到）
        mw->setWindowOpacity(0.0);

        mw->showDefault();

        // ⭐ 下一帧再显示出来
        QTimer::singleShot(0, mw.get(), [this]() {
            mw->setWindowOpacity(1.0);
        });
    }

    // setupFullUi 与版本检查只调度一次（视频加载时 guiSetImage 会重复调用 showGui）
    if(fullUiInitialized)
        return;
    fullUiInitialized = true;

    QTimer::singleShot(0, mw.get(), &MW::setupFullUi);

    // 延迟执行版本检查：将 onFirstRun/onUpdate 移到窗口显示之后
    QTimer::singleShot(0, this, [this]() {
        QVersionNumber lastVersion = settings->lastVersion();
        if(settings->firstRun())
            onFirstRun();
        else if(appVersion > lastVersion)
            onUpdate();
    });
}

void Core::initGui() {
    mw = std::make_unique<MW>();
    mw->hide();
}

void Core::attachModel(std::unique_ptr<DirectoryModel> _model) {
    model = std::move(_model);
    if(shuffle)
        syncRandomizer();
}

void Core::initComponents() {
    attachModel(std::make_unique<DirectoryModel>());
}

void Core::connectComponents() {
    connect(scriptManager, &ScriptManager::error, mw.get(), &MW::showError);

    connect(mw.get(), &MW::opened,                this, &Core::loadPath);
    connect(mw.get(), &MW::droppedIn,             this, &Core::onDropIn);
    connect(mw.get(), &MW::copyRequested,         this, &Core::copyCurrentFile);
    connect(mw.get(), &MW::moveRequested,         this, &Core::moveCurrentFile);
    connect(mw.get(), &MW::copyUrlsRequested,     this, &Core::copyPathsTo);
    connect(mw.get(), &MW::moveUrlsRequested,     this, &Core::movePathsTo);
    connect(mw.get(), &MW::cropRequested,         this, &Core::crop);
    connect(mw.get(), &MW::cropAndSaveRequested,  this, &Core::cropAndSave);
    connect(mw.get(), &MW::saveAsClicked,         this, &Core::requestSavePath);
    connect(mw.get(), &MW::saveRequested,         this, &Core::saveCurrentFile);
    connect(mw.get(), &MW::saveAsRequested,       this, &Core::saveCurrentFileAs);
    connect(mw.get(), &MW::resizeRequested,       this, &Core::resize);
    connect(mw.get(), &MW::renameRequested,       this, &Core::renameCurrentSelection);
    connect(mw.get(), &MW::sortingSelected,       this, &Core::sortBy);
    connect(mw.get(), &MW::discardEditsRequested, this, &Core::discardEdits);
    connect(mw.get(), &MW::draggedOut,            this, &Core::onDraggedOut);

    connect(mw.get(), &MW::playbackFinished, this, &Core::onPlaybackFinished);
    connect(mw.get(), &MW::playbackError, this, [this](const QString &message) {
        mw->showMessage(message, 4000);
    });

    connect(mw.get(), &MW::scalingRequested, this, &Core::scalingRequest);
    connect(model->scaler, &Scaler::scalingFinished, this, &Core::onScalingFinished);

    connect(model.get(), &DirectoryModel::fileAdded,      this, &Core::onFileAdded);
    connect(model.get(), &DirectoryModel::fileRemoved,    this, &Core::onFileRemoved);
    connect(model.get(), &DirectoryModel::fileRenamed,    this, &Core::onFileRenamed);
    connect(model.get(), &DirectoryModel::fileModified,   this, &Core::onFileModified);
    connect(model.get(), &DirectoryModel::loaded,         this, &Core::onModelLoaded);
    connect(model.get(), &DirectoryModel::scanApplied,    this, &Core::onModelListRebuilt);
    connect(model.get(), &DirectoryModel::imageReady,     this, &Core::onModelItemReady);
    connect(model.get(), &DirectoryModel::imageUpdated,   this, &Core::onModelItemUpdated);
    connect(model.get(), &DirectoryModel::sortingChanged, this, &Core::onModelSortingChanged);
    connect(model.get(), &DirectoryModel::loadFailed,     this, &Core::onLoadFailed);

    connect(&slideshowTimer, &QTimer::timeout, this, &Core::nextImageSlideshow);
}

void Core::initActions() {
    connect(actionManager, &ActionManager::nextImage, this, &Core::nextImage);
    connect(actionManager, &ActionManager::prevImage, this, &Core::prevImage);
    connect(actionManager, &ActionManager::fitWindow, mw.get(), &MW::fitWindow);
    connect(actionManager, &ActionManager::fitWidth, mw.get(), &MW::fitWidth);
    connect(actionManager, &ActionManager::fitNormal, mw.get(), &MW::fitOriginal);
    connect(actionManager, &ActionManager::fitWindowStretch, mw.get(), &MW::fitWindowStretch);
    connect(actionManager, &ActionManager::toggleFitMode, mw.get(), &MW::switchFitMode);
    connect(actionManager, &ActionManager::toggleFullscreen, mw.get(), &MW::triggerFullScreen);
    connect(actionManager, &ActionManager::lockZoom, mw.get(), &MW::toggleLockZoom);
    connect(actionManager, &ActionManager::lockView, mw.get(), &MW::toggleLockView);
    connect(actionManager, &ActionManager::zoomIn, mw.get(), &MW::zoomIn);
    connect(actionManager, &ActionManager::zoomOut, mw.get(), &MW::zoomOut);
    connect(actionManager, &ActionManager::zoomInCursor, mw.get(), &MW::zoomInCursor);
    connect(actionManager, &ActionManager::zoomOutCursor, mw.get(), &MW::zoomOutCursor);
    connect(actionManager, &ActionManager::scrollUp, mw.get(), &MW::scrollUp);
    connect(actionManager, &ActionManager::scrollDown, mw.get(), &MW::scrollDown);
    connect(actionManager, &ActionManager::scrollLeft, mw.get(), &MW::scrollLeft);
    connect(actionManager, &ActionManager::scrollRight, mw.get(), &MW::scrollRight);
    connect(actionManager, &ActionManager::resize, this, &Core::showResizeDialog);
    connect(actionManager, &ActionManager::flipH, this, &Core::flipH);
    connect(actionManager, &ActionManager::flipV, this, &Core::flipV);
    connect(actionManager, &ActionManager::rotateLeft, this, &Core::rotateLeft);
    connect(actionManager, &ActionManager::rotateRight, this, &Core::rotateRight);
    connect(actionManager, &ActionManager::openSettings, mw.get(), &MW::showSettings);
    connect(actionManager, &ActionManager::crop, this, &Core::toggleCropPanel);
    connect(actionManager, &ActionManager::setWallpaper, this, &Core::setWallpaper);
    connect(actionManager, &ActionManager::open, this, &Core::showOpenDialog);
    connect(actionManager, &ActionManager::save, this, &Core::saveCurrentFile);
    connect(actionManager, &ActionManager::saveAs, this, &Core::requestSavePath);
    connect(actionManager, &ActionManager::exit, this, &Core::close);
    connect(actionManager, &ActionManager::closeFullScreenOrExit, mw.get(), &MW::closeFullScreenOrExit);
    connect(actionManager, &ActionManager::removeFile, this, &Core::removePermanent);
    connect(actionManager, &ActionManager::moveToTrash, this, &Core::moveToTrash);
    connect(actionManager, &ActionManager::copyFile, mw.get(), &MW::triggerCopyOverlay);
    connect(actionManager, &ActionManager::moveFile, mw.get(), &MW::triggerMoveOverlay);
    connect(actionManager, &ActionManager::jumpToFirst, this, &Core::jumpToFirst);
    connect(actionManager, &ActionManager::jumpToLast, this, &Core::jumpToLast);
    connect(actionManager, &ActionManager::runScript, this, &Core::runScript);
    connect(actionManager, &ActionManager::pauseVideo, mw.get(), &MW::pauseVideo);
    connect(actionManager, &ActionManager::seekVideoForward, mw.get(), &MW::seekVideoForward);
    connect(actionManager, &ActionManager::seekVideoBackward, mw.get(), &MW::seekVideoBackward);
    connect(actionManager, &ActionManager::frameStep, mw.get(), &MW::frameStep);
    connect(actionManager, &ActionManager::frameStepBack, mw.get(), &MW::frameStepBack);
    connect(actionManager, &ActionManager::documentView, this, &Core::enableDocumentView);
    connect(actionManager, &ActionManager::reloadImage, this, qOverload<>(&Core::reloadImage));
    connect(actionManager, &ActionManager::copyFileClipboard, this, &Core::copyFileClipboard);
    connect(actionManager, &ActionManager::copyPathClipboard, this, &Core::copyPathClipboard);
    connect(actionManager, &ActionManager::renameFile, this, &Core::showRenameDialog);
    connect(actionManager, &ActionManager::contextMenu, mw.get(), &MW::showContextMenu);
    connect(actionManager, &ActionManager::toggleTransparencyGrid, mw.get(), &MW::toggleTransparencyGrid);
    connect(actionManager, &ActionManager::sortByName, this, &Core::sortByName);
    connect(actionManager, &ActionManager::sortByTime, this, &Core::sortByTime);
    connect(actionManager, &ActionManager::sortBySize, this, &Core::sortBySize);
    connect(actionManager, &ActionManager::toggleImageInfo, this, &Core::onToggleImageInfo);
    connect(actionManager, &ActionManager::toggleShuffle, this, &Core::toggleShuffle);
    connect(actionManager, &ActionManager::showInDirectory, this, &Core::showInDirectory);
    connect(actionManager, &ActionManager::toggleMute, mw.get(), &MW::toggleMute);
    connect(actionManager, &ActionManager::volumeUp, mw.get(), &MW::volumeUp);
    connect(actionManager, &ActionManager::volumeDown, mw.get(), &MW::volumeDown);
    connect(actionManager, &ActionManager::toggleSlideshow, this, &Core::toggleSlideshow);
    connect(actionManager, &ActionManager::goUp, this, &Core::loadParentDir);
    connect(actionManager, &ActionManager::discardEdits, this, &Core::discardEdits);
    connect(actionManager, &ActionManager::nextDirectory, this, &Core::nextDirectory);
    connect(actionManager, &ActionManager::prevDirectory, this, qOverload<>(&Core::prevDirectory));
    connect(actionManager, &ActionManager::print, this, &Core::print);
    connect(actionManager, &ActionManager::toggleFullscreenInfoBar, this, &Core::toggleFullscreenInfoBar);
    connect(actionManager, &ActionManager::pasteFile, this, &Core::openFromClipboard);
    connect(actionManager, &ActionManager::minimize, mw.get(), &MW::minimize);
}

void Core::loadTranslation() {
    if(!translator)
        translator = new QTranslator(this);
    QString trPathFallback = QCoreApplication::applicationDirPath() + "/translations";
#ifdef TRANSLATIONS_PATH
    const QString& trPath = QString(TRANSLATIONS_PATH);
#else
    const QString& trPath = trPathFallback;
#endif
    QString localeName = settings->language();
    if(localeName == "system")
        localeName = QLocale::system().name();
    if(localeName.isEmpty() || localeName == "en_US") {
        QApplication::removeTranslator(translator);
        return;
    }
    QString trFile = trPath + "/" + localeName;
    QString trFileFallback = trPathFallback + "/" + localeName;
    if(!translator->load(trFile)) {
        qDebug() << "Could not load translation file: " << trFile;
        if(!translator->load(trFileFallback)) {
            qDebug() << "Could not load translation file: " << trFileFallback;
            return;
        }
    }
    QApplication::installTranslator(translator);
}

void Core::onUpdate() {
    QVersionNumber lastVer = settings->lastVersion();


    if(lastVer < QVersionNumber(0,9,2)) {
        actionManager->resetDefaults("print");
        actionManager->resetDefaults("openSettings");
    }

    actionManager->adjustFromVersion(lastVer);

    qDebug() << "Updated: " << settings->lastVersion().toString() << ">" << appVersion.toString();
    mw->showMessage(tr("Updated: ") + settings->lastVersion().toString() + " > " + appVersion.toString(), 4000);
    settings->setLastVersion(appVersion);
}

void Core::onFirstRun() {
    mw->showMessage(tr("Welcome to ") + qApp->applicationName() + tr(" version ") + appVersion.toString() + "!", 4000);
    settings->setFirstRun(false);
    settings->setLastVersion(appVersion);
}

void Core::toggleShuffle() {
    if(shuffle) {
        mw->showMessage(tr("Shuffle mode: OFF"));
    } else {
        syncRandomizer();
        mw->showMessage(tr("Shuffle mode: ON"));
    }
    shuffle = !shuffle;
    state.shuffle = shuffle;
    updateInfoString();
}

void Core::toggleSlideshow() {
    if(slideshow) {
        stopSlideshow();
        mw->showMessage(tr("Slideshow: OFF"));

    } else {
        startSlideshow();
        mw->showMessage(tr("Slideshow: ON"));
    }
}

void Core::startSlideshow() {
    if(!slideshow) {
        slideshow = true;
        state.slideshowActive = true;
        mw->setLoopPlayback(false);
        enableDocumentView();
        startSlideshowTimer();
        updateInfoString();
    }
}

void Core::stopSlideshow() {
    if(slideshow) {
        slideshow = false;
        state.slideshowActive = false;
        mw->setLoopPlayback(true);
        slideshowTimer.stop();
        updateInfoString();
    }
}

void Core::onPlaybackFinished() {
    if(slideshow) {
        nextImageSlideshow();
    }
}

void Core::syncRandomizer() {
    if(model) {
        randomizer.setCount(static_cast<size_t>(model->fileCount()));
        randomizer.shuffle();
        const int currentIndex = model->indexOfFile(state.currentFilePath);
        if(currentIndex >= 0)
            randomizer.setCurrent(static_cast<size_t>(currentIndex));
    }
}

// 把当前图从用户拼写锚到目录枚举路径（不重解码）。返回 true 表示当前图
// 已在模型里，可能无需改键；false 表示当前为空或扫描列表里还没有它。
// scanApplied（重放前）调用它让 watcher 事件命中缓存键与 pending 解码；
// onModelLoaded（重放后）再调用一次，覆盖重放期间才进入模型的条目。
bool Core::reanchorCurrentPath() {
    const QString previousPath = state.currentFilePath;
    if(previousPath.isEmpty())
        return false;

    QString actualPath;
    const int currentIndex = findModelFileIndex(*model, previousPath, &actualPath);
    if(currentIndex < 0)
        return false;
    if(actualPath == previousPath)
        return true;

    // 旧键缺失有两种可能：加载仍在途（currentImg 还是上一张或为空），或条目
    // 已被淘汰/缓存禁用而对象仍被显示持有。后者用显示中的对象回填规范键，
    // 避免 cachedImage(actualPath) 命中另一份对象（有解码在途时 rekey() 会
    // 改为迁移 pending，不会让旧对象占住新键）。
    // filePath() 校验归属是必须的：loadPath() 打开新文件时不重置 currentImg，
    // 翻页在途时它仍属于上一张，绝不能回填到当前路径。
    if(state.currentImg &&
       sameFile(state.currentImg->filePath(), previousPath)) {
        model->rekey(previousPath, actualPath, state.currentImg);
        // 显示对象的模型键随重锚更新：缓存淘汰后仍能按新键找回它。
        state.currentImageKey = actualPath;
    } else {
        model->rekey(previousPath, actualPath);
    }
    state.currentFilePath = std::move(actualPath);
    return true;
}

// 扫描列表变化后的统一重锚入口：没有标记时只做幂等重锚；当前图正是扫描
// 快照漏掉的那张时，锚定后强制重解码，仍锚不上则保留标记返回 false。
bool Core::refreshCurrentPathAfterScan(const QString &restoredPath) {
    if(scanMissedCurrentPath.isEmpty()) {
        reanchorCurrentPath();
        return true;
    }

    // 当前路径为空 = 上次确认文件缺席后已关闭显示。watcher 的 ADD 把恢复目标
    // 带回来时，让它重新成为当前图，再走同一套锚定/重解码。恢复用 ADD 的
    // 模型拼写（exact 命中），避免在 POSIX 上依赖标记与模型键的词法一致。
    const bool awaitingRestore = state.currentFilePath.isEmpty();
    if(awaitingRestore) {
        state.currentFilePath = restoredPath.isEmpty() ? scanMissedCurrentPath : restoredPath;
    } else if(!samePath(scanMissedCurrentPath, state.currentFilePath)
              && !sameFile(scanMissedCurrentPath, state.currentFilePath)) {
        // 标记记录的是扫描前的当前路径；显式加载/另存后当前图已切换，标记不再
        // 适用。这里仍要按普通重锚处理新的当前图。
        scanMissedCurrentPath.clear();
        reanchorCurrentPath();
        return true;
    }

    if(!reanchorCurrentPath()) {
        // 目标还没回到模型：保留标记等待下一次 ADD。恢复中的路径不能留下
        // 指向模型外条目的“幽灵当前图”，否则导航/保存都会落到不存在的文件。
        if(awaitingRestore)
            state.currentFilePath.clear();
        return false;
    }

    // 重放中的 ADD/MODIFY 看不到旧拼写上的缓存与 pending，直接改键会把替换前
    // 的像素搬到模型键；丢掉旧对象重新解码，保证显示与磁盘一致。
    scanMissedCurrentPath.clear();
    model->reload(state.currentFilePath);
    return true;
}

// 关闭当前显示并清空其状态；返回关闭前是否有活动图。以文件启动时 main.cpp
// 只靠 firstImageReady 显示窗口，调用方据此保证“首图失败也要显示窗口”。
bool Core::closeCurrentImage() {
    const bool hadActiveImage = state.hasActiveImage;
    mw->closeImage();
    state.hasActiveImage = false;
    state.isEdited = false;
    mw->hideSaveOverlay();
    state.currentImg.reset();
    state.currentImageKey.clear();
    return hadActiveImage;
}

// 扫描快照漏掉当前图、重放和补插都没把它带回模型，且磁盘上已经不存在：
// 撤掉旧显示。恢复目标留在 scanMissedCurrentPath，之后的 ADD 仍能把它带回。
void Core::closeScanMissedCurrentImage() {
    const QString missedPath = state.currentFilePath;
    // 已关闭、只等 watcher ADD 恢复：没有旧显示需要撤，保留标记即可。
    if(missedPath.isEmpty())
        return;

    model->unload(missedPath);
    editedImageCacheKeys.remove(missedPath);

    // 显示已撤掉，幻灯片没有可推进的图片：停掉，避免计时器停在空视图。
    stopSlideshow();
    const bool hadActiveImage = closeCurrentImage();

    // 模型里没有这条路径：继续把它当当前图会让导航/保存指向幽灵条目。
    // 恢复只依赖标记；目录暂时为空也保留它，批量 ADD 时仍能精确恢复目标。
    state.currentFilePath.clear();
    if(!hadActiveImage)
        emit firstImageReady();
}

// 扫描结果替换列表后、扫描期间缓冲的 watcher 事件重放前：先把当前图锚到
// 枚举路径，否则重放的大小写/8.3 事件命中不了缓存键和 pending 解码。
void Core::onModelListRebuilt() {
    // 上次确认文件缺席后显示已关闭，当前路径为空：恢复目标只存在于标记里，
    // 这次扫描重建也可能把它带回模型，不能先清掉。
    const QString awaitingRestorePath = state.currentFilePath.isEmpty()
                                        ? scanMissedCurrentPath : QString();
    scanMissedCurrentPath.clear();
    if(reanchorCurrentPath())
        return;

    // 当前图不在扫描快照里：它可能只在随后的 watcher 重放中才回到模型。
    // 重放按模型拼写处理修改/替换，看不到仍挂在用户拼写上的缓存与 pending，
    // 直接重锚会把替换前的像素搬到模型键。记下这条路径，loaded 后重新锚定并
    // 强制重解码；重放仍未补回时保留标记，交给后续 ADD 或下一次导航。
    scanMissedCurrentPath = state.currentFilePath.isEmpty()
                            ? awaitingRestorePath : state.currentFilePath;
}

void Core::onModelLoaded() {
    if(state.pendingOpen != PendingOpen::None) {
        if(shuffle)
            syncRandomizer();
        openPendingImage();
        return;
    }

    // watcher 事件重放可能新增/改名当前条目（例如扫描快照漏掉的原子替换）：
    // scanApplied 的预重锚看不到这些变化，loaded 后补一次。
    if(!refreshCurrentPathAfterScan()) {
        // 恢复失败时 refreshCurrentPathAfterScan() 会清空当前路径，用标记兜底。
        const QString missedPath = state.currentFilePath.isEmpty()
                                   ? scanMissedCurrentPath : state.currentFilePath;
        // 文件可能仍在磁盘上，只是扫描快照没枚举到（扫描与创建/替换的时序
        // 竞态）：插回模型。insertFile 内部的 stat/后缀校验会拒绝已消失的
        // 文件；成功后显式走同一补偿入口，完成重锚和按磁盘内容的强制重解码。
        // 不能只依赖同步发出的 fileAdded：DirectoryModel 会把自写窗口内的
        // ADD 转成 fileModified，那条路径不会清掉标记。
        if(!missedPath.isEmpty() && model->insertFile(missedPath))
            refreshCurrentPathAfterScan(missedPath);

        // 补偿后标记仍在说明文件确实已消失（或已无法重新插入）。对快照外的
        // 条目，重放产生的 REMOVE 会被丢弃，必须在这里撤掉旧显示；标记保留，
        // 非原子替换随后补发 ADD 时还能恢复。
        if(!scanMissedCurrentPath.isEmpty())
            closeScanMissedCurrentImage();
    }

    // 当前图已由 refreshCurrentPathAfterScan() 锚到枚举路径。
    // 首次打开时扫描尚未完成，loadFileIndex() 看到的邻图为空，这里补一次
    // 预加载；loader 按路径去重，重扫/排序不会重复提交任务。
    if(!state.currentFilePath.isEmpty() && settings->usePreloader()
       && findModelFileIndex(*model, state.currentFilePath, nullptr) >= 0) {
        model->preload(model->nextOf(state.currentFilePath));
        model->preload(model->prevOf(state.currentFilePath));
    }

    if(shuffle)
        syncRandomizer();

    updateInfoString();
}

// 目录列表就绪后打开目标图。空目录也要发 firstImageReady：
// main.cpp 以它作为显示主窗口的时机（命令行传目录启动依赖这条路径）
void Core::openPendingImage() {
    const PendingOpen pending = state.pendingOpen;
    state.pendingOpen = PendingOpen::None;

    if(model->fileCount() > 0) {
        const int index = (pending == PendingOpen::Last) ? model->fileCount() - 1 : 0;
        // 兜底：即使索引异常也要发 firstImageReady，否则命令行启动时主窗口不显示
        if(!loadFileIndex(index, settings->usePreloader()))
            emit firstImageReady();
    } else {
        emit firstImageReady();
        updateInfoString();
    }
}

void Core::rotateLeft() {
    rotateByDegrees(-90);
}

void Core::rotateRight() {
    rotateByDegrees(90);
}

void Core::close() {
    mw->close();
}

void Core::removePermanent() {
    const auto& paths = currentSelection();
    if(!paths.count())
        return;
    if(settings->confirmDelete()) {
        QString msg;
        if(paths.count() > 1)
            msg = tr("Delete ") + QString::number(paths.count()) + tr(" items permanently?");
        else
            msg = tr("Delete item permanently?");
        if(!mw->showConfirmation(tr("Delete permanently"), msg))
            return;
    }
    FileOpResult result = FileOpResult::NOTHING_TO_DO;
    int successCount = 0;
    for(const auto& path : paths) {
        QFileInfo fi(path);
        if(fi.isDir())
            model->removeDir(path, false, true, result);
        else
            result = removeFile(path, false);
        if(result == FileOpResult::SUCCESS)
            successCount++;
    }
    if(paths.count() == 1) {
        if(result == FileOpResult::SUCCESS)
            mw->showMessageSuccess(tr("File removed"));
        else
            outputError(result);
    } else if(paths.count() > 1) {
        mw->showMessageSuccess(tr("Removed: ") + QString::number(successCount) + tr(" files"));
    }
}

void Core::moveToTrash() {
    const auto& paths = currentSelection();
    if(!paths.count())
        return;
    if(settings->confirmTrash()) {
        QString msg;
        if(paths.count() > 1)
            msg = tr("Move ") + QString::number(paths.count()) + tr(" items to trash?");
        else
            msg = tr("Move item to trash?");
        if(!mw->showConfirmation(tr("Move to trash"), msg))
            return;
    }
    FileOpResult result = FileOpResult::NOTHING_TO_DO;
    int successCount = 0;
    for(const auto& path : paths) {
        result = removeFile(path, true);
        if(result == FileOpResult::SUCCESS)
            successCount++;
    }
    if(paths.count() == 1) {
        if(result == FileOpResult::SUCCESS)
            mw->showMessageSuccess(tr("Moved to trash"));
        else
            outputError(result);
    } else if(paths.count() > 1) {
        mw->showMessageSuccess(tr("Moved to trash: ") + QString::number(successCount) + tr(" files"));
    }
}

void Core::reloadImage() {
    reloadImage(selectedPath());
}

void Core::reloadImage(const QString& filePath) {
    if(model->isEmpty())
        return;
    model->reload(filePath);
}

void Core::enableDocumentView() {
    mw->enableDocumentView();
}

void Core::copyFileClipboard() {
    if(model->isEmpty() || state.currentFilePath.isEmpty())
        return;

    QMimeData* mimeData = nullptr;
    if(auto img = currentImage()) {
        mimeData = getMimeDataForImage(img, TARGET_CLIPBOARD);
    } else if(QFileInfo::exists(state.currentFilePath)) {
        // 文件级操作不依赖像素：异步解码在途时仍按路径复制，避免快捷键无声失效。
        mimeData = new QMimeData();
        mimeData->setUrls({QUrl::fromLocalFile(state.currentFilePath)});
    }
    if(!mimeData)
        return;

    QByteArray gnomeFormat = QByteArray("copy\n").append(QUrl(mimeData->text()).toEncoded());
    mimeData->setData("x-special/gnome-copied-files", gnomeFormat);
    mimeData->setData("application/x-kde-cutselection", "0");

    QApplication::clipboard()->setMimeData(mimeData);
    mw->showMessage(tr("File copied"));
}

void Core::copyPathClipboard() {
    if(model->isEmpty())
        return;
    QApplication::clipboard()->setText(selectedPath());
    mw->showMessage(tr("Path copied"));
}

void Core::openFromClipboard() {
    auto cb = QApplication::clipboard();
    auto mimeData = cb->mimeData();
    if(!mimeData)
        return;
#ifdef QT_DEBUG
    qDebug() << "=====================================";
    qDebug() << "hasUrls:" << mimeData->hasUrls();
    qDebug() << "hasImage:" << mimeData->hasImage();
    qDebug() << "hasText:" << mimeData->hasText();
    qDebug() << "TEXT:" << cb->text();
#endif

    if(mimeData->hasUrls()) {
        auto url = mimeData->urls().first();
        QString path = url.toLocalFile();
        if(path.isEmpty()) {
            qDebug() << "Could not load url:" << url;
            qDebug() << "Currently only local files are supported.";
        } else if(loadPath(path)) {
            return;
        }
    }
    if(mimeData->hasImage()) {
        auto image = cb->image();
        if(image.isNull())
            return;
        QString lastPasteDir = appSettings.value("clipboard/lastPasteSaveDir", "").toString();
        QString destPath;
        if (!lastPasteDir.isEmpty() && QDir(lastPasteDir).exists())
            destPath = lastPasteDir + "/";
        else if(!model->isEmpty())
            destPath = model->directoryPath() + "/";
        else
            destPath = QDir::homePath() + "/";
        destPath.append("clipboard." + lastClipboardSaveFormat);
        destPath = mw->getSaveFileName(destPath);
        if(destPath.isEmpty())
            return;

        QFileInfo destFi(destPath);
        if(!destFi.suffix().isEmpty()) {
            lastClipboardSaveFormat = destFi.suffix().toLower();
            appSettings.setValue("clipboard/saveFormat", lastClipboardSaveFormat);
        }
        appSettings.setValue("clipboard/lastPasteSaveDir", QFileInfo(destPath).absolutePath());


        QString tmpPath = destPath + "_" + QString(QCryptographicHash::hash(destPath.toUtf8(), QCryptographicHash::Md5).toHex());
        QFileInfo fi(destPath);
        QString ext = fi.suffix();
        int quality = 95;
        if(QStringView(ext).compare(u"png", Qt::CaseInsensitive) == 0)
            quality = 30;
        else if(QStringView(ext).compare(u"jpg", Qt::CaseInsensitive) == 0 || QStringView(ext).compare(u"jpeg", Qt::CaseInsensitive) == 0)
            quality = settings->ImageSaveQuality();

        bool backupExists = false, success = false, originalExists = false;

        if(QFile::exists(destPath))
            originalExists = true;

        if(originalExists) {
            QFile::remove(tmpPath);
            if(!QFile::copy(destPath, tmpPath)) {
                qDebug() << "Could not create file backup.";
                return;
            }
            backupExists = true;
        }
        success = image.save(destPath, nullptr, quality);

        if(backupExists) {
            if(success) {
                QFile file(tmpPath);
                file.remove();
            } else if(originalExists) {
                QFile::remove(destPath);
                QFile::copy(tmpPath, destPath);
                QFile::remove(tmpPath);
            }
        }
        if(success) {
            QTimer::singleShot(0, this, [this, destPath]() {
                loadPath(destPath);
            });
        }
    }
}

void Core::onDropIn(const QMimeData *mimeData, QObject* source) {
    if(source == this)
        return;
    if(mimeData->hasUrls()) {
        const QList<QUrl> urlList = mimeData->urls();
        if(!urlList.isEmpty())
            loadPath(urlList.first().toLocalFile());
    }
}

// drag'n'drop - drag image out of the program
void Core::onDraggedOut() {
    if (state.currentFilePath.isEmpty() || !model->containsFile(state.currentFilePath))
        return;

    const bool fileExists = QFileInfo::exists(state.currentFilePath);
    auto img = currentImage();

    QMimeData *mimeData = nullptr;
    // 文件级拖出不依赖像素：未编辑（或解码尚未完成）时直接给原始文件 URL。
    // 编辑过或原文件丢失才走完整处理（会生成临时 PNG）。
    if (fileExists && (!img || !img->isEdited())) {
        mimeData = new QMimeData();
        mimeData->setUrls({QUrl::fromLocalFile(state.currentFilePath)});
    } else if (img) {
        mimeData = getMimeDataForImage(img, TARGET_DROP);
        if (!mimeData)
            return;
    } else {
        return;
    }

    QDrag *drag = new QDrag(this);
    drag->setMimeData(mimeData);
    // Qt 文档明确：exec() 后 Qt 会自动销毁 QDrag，不可手动 delete
    drag->exec(Qt::CopyAction | Qt::MoveAction | Qt::LinkAction, Qt::CopyAction);
}

QMimeData* Core::getMimeDataForImage(const std::shared_ptr<Image>& img,
                                     MimeDataTarget target)
{
    QMimeData* mimeData = new QMimeData();
    if (!img)
        return mimeData;

    QString path = img->filePath();

    if (img->type() == STATIC) {
        if (img->isEdited()) {
            // 确保临时目录存在
            const QString tmpDir = settings->tmpDir();
            QDir().mkpath(tmpDir);

            // 为每个原始图片使用独立的临时文件名，防止多图编辑时互相覆盖
            const QString baseName = QStringLiteral("qimgv_edited_%1.png")
                                     .arg(qHash(img->filePath()), 0, 16);
            const QString tmpPath = QDir(tmpDir).filePath(baseName);

            const QImage* image = img->getImage().get();
            if (!image || image->isNull())
                return mimeData;

            // 通过 cacheKey 判断图像内容是否改变
            const qint64 currentKey = image->cacheKey();

            bool needSave = false;
            auto it = editedImageCacheKeys.find(img->filePath());
            if (it == editedImageCacheKeys.end() || it.value() != currentKey) {
                needSave = true;
            } else {
                // cacheKey 匹配，再检查文件是否完好（防止外部误删）
                QFileInfo fi(tmpPath);
                if (!fi.exists() || fi.size() == 0)
                    needSave = true;
            }

            if (needSave) {
                int quality = (target == TARGET_DROP) ? 80 : 30;
                image->save(tmpPath, nullptr, quality);
                editedImageCacheKeys[img->filePath()] = currentKey;
            }

            path = tmpPath;
        }
    }

    // clipboard only
    if (img->type() != VIDEO && target == TARGET_CLIPBOARD) {
        // getImage() 可能为空（动画首帧未就绪、静态图解码失败）：仍保留文件 URL，
        // 不能为了塞图片数据而解引用空指针。
        if (const auto image = img->getImage(); image && !image->isNull())
            mimeData->setImageData(*image);
    }

    mimeData->setUrls({ QUrl::fromLocalFile(path) });
    return mimeData;
}

void Core::applySortingMode(SortingMode mode) {
    // ⭐ 乱序模式的置换建立在“文件下标”之上，而排序会改变下标的含义（同一文件换了下标）。
    // 因此在排序前记录文件顺序，排序后把「旧下标 → 新下标」映射进置换：
    // 每个位置对应的文件不变，正在进行的乱序队列与游标位置都不受影响。
    // 是否重映射取决于 shuffle 状态而非快照是否为空：乱序开着但目录为空时快照同样是空的，
    // 此时也要走 remapShuffleIndices()，由其中的数量校验决定重映射还是回退重建。
    const bool shouldRemap = shuffle;
    QList<QString> previousOrder;
    if(shouldRemap) {
        const int count = model->fileCount();
        previousOrder.reserve(count);
        for(int i = 0; i < count; ++i)
            previousOrder.append(model->filePathAt(i));
    }

    model->setSortingMode(mode);   // 同步 emit sortingChanged，见 onModelSortingChanged

    if(shouldRemap)
        remapShuffleIndices(previousOrder);
}

void Core::remapShuffleIndices(const QList<QString>& previousOrder) {
    const int count = model->fileCount();
    if(previousOrder.size() != count) {   // 排序前后文件数不一致，旧下标已无意义
        syncRandomizer();
        return;
    }

    QHash<QString, int> newIndexOf;
    newIndexOf.reserve(count);
    for(int i = 0; i < count; ++i)
        newIndexOf.insert(model->filePathAt(i), i);

    std::vector<size_t> sigma(static_cast<size_t>(count));
    for(int i = 0; i < count; ++i) {
        const auto it = newIndexOf.constFind(previousOrder.at(i));
        if(it == newIndexOf.cend()) {     // 列表在排序期间发生变化，映射不再一一对应
            syncRandomizer();
            return;
        }
        sigma[static_cast<size_t>(i)] = static_cast<size_t>(*it);
    }

    if(!randomizer.remap(sigma))
        syncRandomizer();
}

void Core::sortBy(SortingMode mode) {
    applySortingMode(mode);
}

void Core::renameCurrentSelection(const QString& newName) {
    if(!model->fileCount() || newName.isEmpty() || selectedPath().isEmpty())
        return;

    FileOpResult result = FileOpResult::NOTHING_TO_DO;
    model->renameEntry(selectedPath(), newName, false, result);

    if(result == FileOpResult::DESTINATION_DIR_EXISTS) {
        mw->toggleRenameOverlay(newName); 
    } else if(result == FileOpResult::DESTINATION_FILE_EXISTS) {
        if(mw->showConfirmation(tr("File exists"), tr("Overwrite file?"))) {
            model->renameEntry(selectedPath(), newName, true, result);
        } else {
            mw->toggleRenameOverlay(newName);
        }
    }
    outputError(result);
}

FileOpResult Core::removeFile(const QString& filePath, bool trash) {
    if(model->isEmpty())
        return FileOpResult::NOTHING_TO_DO;

    bool reopen = false;
    std::shared_ptr<Image> img;
    if(samePath(state.currentFilePath, filePath)) {
        img = currentImage();
        if(img && (img->type() == ANIMATED || img->type() == VIDEO)) {
            mw->closeImage();
            reopen = true;
        }
    }
    FileOpResult result = FileOpResult::NOTHING_TO_DO;
    model->removeFile(filePath, trash, result);
    if(result != FileOpResult::SUCCESS && reopen)
        guiSetImage(img);
    return result;
}

void Core::onFileRemoved(const QString& filePath, int index) {
    editedImageCacheKeys.remove(filePath);
    if(model->isEmpty()) {
        stopSlideshow();
        const bool hadActiveImage = closeCurrentImage();
        state.currentFilePath = "";
        // ⭐ 首图在显示前被删除时也要显示窗口：main.cpp 只在 firstImageReady
        // 里 showGui，删掉最后一个文件同样不能再等 imageReady。
        if(!hadActiveImage)
            emit firstImageReady();
    }
    if(samePath(state.currentFilePath, filePath)) {
        const bool preload = settings->usePreloader();
        if(!loadFileIndex(index, preload))
            if(index > 0)
                loadFileIndex(index - 1, preload);
    }
    updateInfoString();
}

void Core::onFileRenamed(const QString& fromPath, int /*indexFrom*/, const QString& toPath, int indexTo) {
    editedImageCacheKeys.remove(fromPath);
    editedImageCacheKeys.remove(toPath);

    // 扫描漏图撤掉显示后当前路径为空，恢复目标只留在标记里：改名事件无论
    // 带走还是带回目标路径，都要继续跟随，否则标记会停在已消失的旧名。
    const bool restoreMissed = state.currentFilePath.isEmpty()
                               && (isScanMissedCurrentPath(fromPath)
                                   || isScanMissedCurrentPath(toPath));
    if(restoreMissed
       || samePath(state.currentFilePath, fromPath)
       || samePath(state.currentFilePath, toPath)) {
        // 外部 rename 覆盖当前图时，DirectoryModel 已失效 toPath 缓存；
        // 只监听 fromPath 会让视图停留在旧像素，必须按最终索引重载。
        loadFileIndex(indexTo, settings->usePreloader());
    }
}

void Core::onFileAdded(const QString& filePath) {
    // watcher 的 ADD 可能晚于扫描重放（慢速非原子替换等）：这时没有
    // onModelLoaded 兜底，补一次重锚+重解码，否则旧像素会一直占着当前键。
    // 只处理等待恢复那条路径：批量新增时无关文件不应每次都触发 O(n) 重锚。
    if(isScanMissedCurrentPath(filePath))
        refreshCurrentPathAfterScan(filePath);

    updateInfoString();
    // ⭐ 与首图/幻灯片一致：异步解码，避免在 GUI 线程同步读盘。
    // pendingOpen 期间由 openPendingImage() 统一决定打开首图还是末图：
    // 扫描结束时会先重放缓冲的 watcher 事件，这里不能抢先打开第一张。
    if(state.pendingOpen == PendingOpen::None
       && model->fileCount() == 1 && state.currentFilePath.isEmpty())
        loadFileIndex(0, settings->usePreloader());
}

void Core::onFileModified(const QString& filePath) {
    // 当前图加载失败时视图已关闭但路径仍保留；外部写入（尤其是非原子替换
    // 完成后的 MODIFY/ADD）到达后按新内容重试，避免停在空白视图。
    // 正常显示时不在这里重复解码：缓存与在途任务由 DirectoryModel 维护。
    if(state.hasActiveImage || !isCurrentFile(filePath))
        return;

    // watcher 回调可能带着用户拼写（大小写/8.3），reload() 是精确键接口：
    // 先解析到模型条目再重载，避免重试静默落空。
    QString actualPath;
    if(findModelFileIndex(*model, filePath, &actualPath) >= 0)
        model->reload(actualPath);
}

void Core::outputError(const FileOpResult &error) const {
    if(error == FileOpResult::SUCCESS || error == FileOpResult::NOTHING_TO_DO)
        return;
    mw->showError(FileOperations::decodeResult(error));
    qDebug() << FileOperations::decodeResult(error);
}

void Core::showOpenDialog() {
    QString path;
    if(model && !model->directoryPath().isEmpty()) {
        path = model->directoryPath();
    } else {
        path = QDir::homePath();
    }
    mw->showOpenDialog(path);
}

void Core::showInDirectory() {
    if(!model)
        return;
    const QString& path = selectedPath();
    if(path.isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(model->directoryPath()));
        return;
    }
#if defined(__linux__) || defined(__FreeBSD__)
    QString fm = ScriptManager::runCommand("xdg-mime query default inode/directory");
    if(fm.contains("dolphin"))
        ScriptManager::runCommandDetached("dolphin", {"--select", path});
    else if(fm.contains("nautilus"))
        ScriptManager::runCommandDetached("nautilus", {"--select", path});
    else
        QDesktopServices::openUrl(QUrl::fromLocalFile(model->directoryPath()));
#elif __WIN32
    QStringList args;
    args << "/select," << QDir::toNativeSeparators(path);
    QProcess::startDetached("explorer", args);
#elif __APPLE__
    // 路径经 argv 传入而非拼进 AppleScript 字面量, 含引号的文件名不能注入脚本
    QStringList args;
    args << "-e" << "on run argv";
    args << "-e" << "tell application \"Finder\"";
    args << "-e" << "activate";
    args << "-e" << "select POSIX file (item 1 of argv)";
    args << "-e" << "end tell";
    args << "-e" << "end run";
    args << "--" << path;
    QProcess::startDetached("osascript", args);
#else
    QDesktopServices::openUrl(QUrl::fromLocalFile(model->directoryPath()));
#endif
}

void Core::interactiveCopy(const QList<QString>& paths, const QString& destDirectory) {
    DialogResult overwriteFiles;
    for(const auto& path : paths) {
        doInteractiveCopy(path, destDirectory, overwriteFiles);
        if(overwriteFiles.cancel)
            return;
    }
}

void Core::doInteractiveCopy(const QString& path, const QString& destDirectory, DialogResult &overwriteFiles) {
    QFileInfo srcFi(path);
    if(!srcFi.isDir()) {
        FileOpResult result = FileOpResult::NOTHING_TO_DO;
        FileOperations::copyFileTo(path, destDirectory, overwriteFiles, result);
        if(result == FileOpResult::DESTINATION_FILE_EXISTS) {
            if(overwriteFiles.all)
                return;
            overwriteFiles = mw->fileReplaceDialog(srcFi.absoluteFilePath(), destDirectory + "/" + srcFi.fileName(), FILE_TO_FILE, true);
            if(!overwriteFiles || overwriteFiles.cancel)
                return;
            FileOperations::copyFileTo(path, destDirectory, true, result);
        }
        if(result != FileOpResult::SUCCESS && !(result == FileOpResult::DESTINATION_FILE_EXISTS && !overwriteFiles)) {
            mw->showError(FileOperations::decodeResult(result));
            qDebug() << FileOperations::decodeResult(result);
        }
        if(!overwriteFiles.all)
            overwriteFiles.yes = false;
        return;
    }
    QDir srcDir(srcFi.absoluteFilePath());
    QFileInfo dstFi(destDirectory + "/" + srcFi.baseName());
    QDir dstDir(dstFi.absoluteFilePath());
    if(dstFi.exists() && !dstFi.isDir()) {
        if(!overwriteFiles && !overwriteFiles.all) {
            overwriteFiles = mw->fileReplaceDialog(srcFi.absoluteFilePath(), dstFi.absoluteFilePath(), DIR_TO_FILE, true);
            if(!overwriteFiles || overwriteFiles.cancel)
                return;
            if(!overwriteFiles.all)
                overwriteFiles.yes = false;
        }
        FileOpResult result = FileOpResult::NOTHING_TO_DO;
        FileOperations::removeFile(dstFi.absoluteFilePath(), result);
        if(result != FileOpResult::SUCCESS) {
            mw->showError(FileOperations::decodeResult(result));
            qDebug() << FileOperations::decodeResult(result);
            return;
        }
    } else if(!dstDir.mkpath(".")) {
        mw->showError(tr("Could not create directory ") + dstDir.absolutePath());
        qDebug() << "Could not create directory " << dstDir.absolutePath();
        return;
    }
    QStringList entryList = srcDir.entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    for(const auto& entry : entryList) {
        doInteractiveCopy(srcDir.absolutePath() + "/" + entry, dstDir.absolutePath(), overwriteFiles);
        if(overwriteFiles.cancel)
            return;
    }
}

void Core::interactiveMove(const QList<QString>& paths, const QString& destDirectory) {
    DialogResult overwriteFiles;
    for(const auto& path : paths) {
        doInteractiveMove(path, destDirectory, overwriteFiles);
        if(overwriteFiles.cancel)
            return;
    }
}

void Core::doInteractiveMove(const QString& path, const QString& destDirectory, DialogResult &overwriteFiles) {
    QFileInfo srcFi(path);
    if(!srcFi.isDir()) {
        FileOpResult result = FileOpResult::NOTHING_TO_DO;
        model->moveFileTo(path, destDirectory, overwriteFiles, result);
        if(result == FileOpResult::DESTINATION_FILE_EXISTS) {
            if(overwriteFiles.all)
                return;
            overwriteFiles = mw->fileReplaceDialog(srcFi.absoluteFilePath(), destDirectory + "/" + srcFi.fileName(), FILE_TO_FILE, true);
            if(!overwriteFiles || overwriteFiles.cancel)
                return;
            model->moveFileTo(path, destDirectory, true, result);
        }
        if(result != FileOpResult::SUCCESS && !(result == FileOpResult::DESTINATION_FILE_EXISTS && !overwriteFiles)) {
            mw->showError(FileOperations::decodeResult(result));
            qDebug() << FileOperations::decodeResult(result);
        }
        if(!overwriteFiles.all)
            overwriteFiles.yes = false;
        return;
    }
    QDir srcDir(srcFi.absoluteFilePath());
    QFileInfo dstFi(destDirectory + "/" + srcFi.baseName());
    QDir dstDir(dstFi.absoluteFilePath());
    if(dstFi.exists() && !dstFi.isDir()) {
        if(!overwriteFiles && !overwriteFiles.all) {
            overwriteFiles = mw->fileReplaceDialog(srcFi.absoluteFilePath(), dstFi.absoluteFilePath(), DIR_TO_FILE, true);
            if(!overwriteFiles || overwriteFiles.cancel)
                return;
            if(!overwriteFiles.all)
                overwriteFiles.yes = false;
        }
        FileOpResult result = FileOpResult::NOTHING_TO_DO;
        FileOperations::removeFile(dstFi.absoluteFilePath(), result);
        if(result != FileOpResult::SUCCESS) {
            mw->showError(FileOperations::decodeResult(result));
            qDebug() << FileOperations::decodeResult(result);
            return;
        }
    } else if(!dstDir.mkpath(".")) {
        mw->showError(tr("Could not create directory ") + dstDir.absolutePath());
        qDebug() << "Could not create directory " << dstDir.absolutePath();
        return;
    }
    QStringList entryList = srcDir.entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    for(const auto& entry : entryList) {
        doInteractiveMove(srcDir.absolutePath() + "/" + entry, dstDir.absolutePath(), overwriteFiles);
        if(overwriteFiles.cancel)
            return;
    }
    FileOpResult dirRmRes;
    model->removeDir(srcDir.absolutePath(), false, false, dirRmRes);
}

void Core::copyPathsTo(const QList<QString>& paths, const QString& destDirectory) {
    interactiveCopy(paths, destDirectory);
}

void Core::movePathsTo(const QList<QString>& paths, const QString& destDirectory) {
    interactiveMove(paths, destDirectory);
}

void Core::moveCurrentFile(const QString& destDirectory) {
    if(model->isEmpty())
        return;
    mw->setUpdatesEnabled(false);
    // 先持有当前显示对象：closeImage() 只清视图，移动失败时要恢复原图。
    auto previousImage = currentImage();
    mw->closeImage();
    FileOpResult result = FileOpResult::NOTHING_TO_DO;
    model->moveFileTo(selectedPath(), destDirectory, false, result);
    if(result == FileOpResult::SUCCESS) {
        mw->showMessageSuccess(tr("File moved."));
    } else if(result == FileOpResult::DESTINATION_FILE_EXISTS) {
        if(mw->showConfirmation(tr("File exists"), tr("Destination file exists. Overwrite?")))
            model->moveFileTo(selectedPath(), destDirectory, true, result);
    }
    if(result != FileOpResult::SUCCESS) {
        guiSetImage(previousImage);
        updateInfoString();
        if(result != FileOpResult::DESTINATION_FILE_EXISTS)
            outputError(result);
    }
    mw->setUpdatesEnabled(true);
    mw->repaint();
}

void Core::copyCurrentFile(const QString& destDirectory) {
    if(model->isEmpty())
        return;
    FileOpResult result = FileOpResult::NOTHING_TO_DO;
    model->copyFileTo(selectedPath(), destDirectory, false, result);
    if(result == FileOpResult::SUCCESS) {
        mw->showMessageSuccess(tr("File copied."));
    } else if(result == FileOpResult::DESTINATION_FILE_EXISTS) {
        if(mw->showConfirmation(tr("File exists"), tr("Destination file exists. Overwrite?")))
            model->copyFileTo(selectedPath(), destDirectory, true, result);
    }
    if(result != FileOpResult::SUCCESS && result != FileOpResult::DESTINATION_FILE_EXISTS)
        outputError(result);
}

void Core::toggleCropPanel() {
    if(model->isEmpty())
        return;
    if(state.hasActiveImage) {
        mw->triggerCropPanel();
    }
}

void Core::toggleFullscreenInfoBar() {
    mw->toggleFullscreenInfoBar();
}

void Core::requestSavePath() {
    if(model->isEmpty())
        return;
    mw->showSaveDialog(selectedPath());
}

void Core::showResizeDialog() {
    if(model->isEmpty())
        return;
    auto img = currentImage();
    if(!img) {
        reportImageNotReady();
        return;
    }
    mw->showResizeDialog(img->size());
}

// ---------------------------------------------------------------- image operations

std::shared_ptr<Image> Core::residentImage(const QString &filePath) {
    if(!model || filePath.isEmpty())
        return nullptr;

    if(auto img = model->cachedImage(filePath))
        return img;

    // 缓存条目可能已被淘汰/缓存禁用，但当前显示的图仍由 state.currentImg
    // 持有。归属用 currentImageKey（模型键）判定：Image::mPath 保留用户加载
    // 时的拼写，扫描重锚成 8.3/大小写/符号链接目标后不一定再相等。
    if(state.currentImg && !state.currentImageKey.isEmpty()
       && samePath(state.currentImageKey, filePath))
        return state.currentImg;

    return nullptr;
}

void Core::reportImageNotReady() {
    mw->showMessage(tr("Image is not ready yet"), 2000);
}

std::shared_ptr<Image> Core::currentImage() {
    return residentImage(state.currentFilePath);
}

bool Core::isCurrentFile(const QString &filePath) const {
    if(!model || filePath.isEmpty() || state.currentFilePath.isEmpty())
        return false;

    // 回调路径和当前路径都可能保留用户拼写（大小写/8.3/词法差异）。两者都能
    // 映射到模型条目时按条目身份比较，避免同一文件因拼写不同被当成两个文件；
    // 不能直接用 sameFile()：同一文件的两个符号链接是不同目录项，语义不同；
    // 链接只要在模型里就会按精确键命中，只有非模型拼写才走 canonical 回退。
    const int fileIndex = findModelFileIndex(*model, filePath, nullptr);
    if(fileIndex >= 0) {
        const int currentIndex = findModelFileIndex(*model, state.currentFilePath, nullptr);
        if(currentIndex >= 0)
            return currentIndex == fileIndex;
    }
    return samePath(filePath, state.currentFilePath);
}

bool Core::isScanMissedCurrentPath(const QString &filePath) const {
    return !scanMissedCurrentPath.isEmpty()
           && (samePath(filePath, scanMissedCurrentPath)
               || sameFile(filePath, scanMissedCurrentPath));
}

std::shared_ptr<ImageStatic> Core::getEditableImage(const QString &filePath) {
    return std::dynamic_pointer_cast<ImageStatic>(residentImage(filePath));
}

void Core::flipH() {
    edit_template(false, tr("Flip horizontal"), ImageLib::flippedH);
}

void Core::flipV() {
    edit_template(false, tr("Flip vertical"), ImageLib::flippedV);
}

void Core::rotateByDegrees(int degrees) {
    edit_template(false, tr("Rotate"), ImageLib::rotated, degrees);
}

void Core::resize(QSize size) {
    edit_template(false, tr("Resize"), ImageLib::scaled, size);
}

void Core::crop(QRect rect) {
    edit_template(false, tr("Crop"), ImageLib::cropped, rect);
}

void Core::cropAndSave(QRect rect) {
    edit_template(false, tr("Crop"), ImageLib::cropped, rect);
    saveFile(selectedPath());
    updateInfoString();
}

// ---------------------------------------------------------------- image operations ^

bool Core::saveFile(const QString &filePath) {
    return saveFile(filePath, filePath);
}

bool Core::saveFile(const QString &filePath, const QString &newPath) {
    const bool sameTarget = sameSaveTarget(newPath, filePath);
    if(!model->saveFile(filePath, newPath))
        return false;

    mw->hideSaveOverlay();

    if(sameTarget) {
        discardEdits();
    } else {
        // 另存为：A 已经不是当前文件，丢弃 A 的编辑副本时不要刷新视图，
        // 否则会先回退到 A 的原始像素，再异步加载 B，产生可见闪烁。
        discardEditsInternal(filePath, false);
    }
    // 同一文件的不同拼写（大小写/8.3）继续沿用模型里的路径，避免下一次
    // indexOfFile()/缓存键精确查找 miss。
    state.currentFilePath = sameTarget ? filePath : newPath;

    // 同路径保存：ImageStatic::save() 已把编辑缓冲区交换成源图，缓存里的对象
    // 和当前视图拿到的都是最终像素，不需要再 loadPath() 重解码/重上传一次。
    // 另存为才需要打开新路径（若目标在同目录且模型已插入，缓存未命中也会按需解码）。
    if(!sameTarget) {
        QTimer::singleShot(0, this, [this, newPath]() {
            loadPath(newPath);
        });
    } else {
        updateInfoString();
    }

    return true;
}

void Core::saveCurrentFile() {
    saveCurrentFileAs(selectedPath());
}

void Core::saveCurrentFileAs(const QString& destPath) {
    if(model->isEmpty())
        return;
    if(saveFile(selectedPath(), destPath)) {
        mw->showMessageSuccess(tr("File saved"));
        updateInfoString();
    } else {
        mw->showError(tr("Could not save file"));
    }
}

void Core::discardEdits() {
    discardEditsInternal(selectedPath(), true);
}

void Core::discardEditsInternal(const QString &filePath, bool notifyView) {
    if(model->isEmpty() || filePath.isEmpty())
        return;

    std::shared_ptr<Image> img = residentImage(filePath);
    if(img && img->type() == STATIC) {
        auto imgStatic = static_cast<ImageStatic *>(img.get());
        // discardEditedImage() 返回 false 表示本来就没有编辑副本。
        // 此时再 updateImage() 会触发 imageUpdated → guiSetImage() → 视图 reset
        // 和一次纹理重传；保存后这条路径尤其常见，必须跳过。
        if(imgStatic->discardEditedImage())
            model->updateImage(filePath, img, notifyView);
    }
    state.isEdited = false;
    mw->hideSaveOverlay();
}

const QString& Core::selectedPath() {
    return state.currentFilePath;
}

const QList<QString>& Core::currentSelection() {
    mCurrentSelection = { state.currentFilePath };
    return mCurrentSelection;
}

//------------------------

void Core::sortByName() {
    auto mode = SortingMode::SORT_NAME;
    if(model->sortingMode() == mode)
        mode = SortingMode::SORT_NAME_DESC;
    applySortingMode(mode);
}

void Core::sortByTime() {
    auto mode = SortingMode::SORT_TIME;
    if(model->sortingMode() == mode)
        mode = SortingMode::SORT_TIME_DESC;
    applySortingMode(mode);
}

void Core::sortBySize() {
    auto mode = SortingMode::SORT_SIZE;
    if(model->sortingMode() == mode)
        mode = SortingMode::SORT_SIZE_DESC;
    applySortingMode(mode);
}

void Core::showRenameDialog() {
    if(model->isEmpty())
        return;
    QFileInfo fi(selectedPath());
    mw->toggleRenameOverlay(fi.fileName());
}

void Core::runScript(const QString &scriptName) {
    if(model->isEmpty())
        return;
    auto img = currentImage();
    if(!img) {
        mw->showError(tr("Could not open image"));
        return;
    }
    scriptManager->runScript(scriptName, img);
}

void Core::setWallpaper() {
    if(model->isEmpty() || selectedPath().isEmpty())
        return;
    auto img = currentImage();
    if(!img) {
        mw->showError(tr("Could not open image"));
        return;
    }
    if(img->type() != DocumentType::STATIC) {
        mw->showMessage("Set wallpaper: file not supported");
        return;
    }
#ifdef __WIN32
    LONG status;
    HKEY hKey;
    status = RegOpenKeyEx(HKEY_CURRENT_USER, TEXT("Control Panel\\Desktop"), 0, KEY_WRITE, &hKey);
    if((status == ERROR_SUCCESS) && (hKey != nullptr)) {
        LPCTSTR value = TEXT("WallpaperStyle");
        LPCTSTR data  = TEXT("10");
        RegSetValueEx(hKey, value, 0, REG_SZ, reinterpret_cast<const BYTE *>(data),
                      static_cast<DWORD>((_tcslen(data) + 1) * sizeof(TCHAR)));
        RegCloseKey(hKey);
    }
    std::wstring wallpaperPath = selectedPath().toStdWString();
    // API 的 pvParam 是 PVOID 非 const, 但 SPI_SETDESKWALLPAPER 只读该字符串
    SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, const_cast<LPWSTR>(wallpaperPath.c_str()), SPIF_UPDATEINIFILE | SPIF_SENDWININICHANGE);
#else
    auto session = qgetenv("DESKTOP_SESSION").toLower();
    if(session.contains("plasma"))
        ScriptManager::runCommand("plasma-apply-wallpaperimage", {selectedPath()});
    else if(session.contains("gnome"))
        ScriptManager::runCommand("gsettings",
            {"set", "org.gnome.desktop.background", "picture-uri", selectedPath()});
    else
        mw->showMessage("Action is not supported in your desktop session (\"" + session + "\")", 3000);
#endif
}

void Core::print() {
    if(model->isEmpty())
        return;
    PrintDialog p(mw.get());
    auto img = currentImage();
    if(!img) {
        mw->showError(tr("Could not open image"));
        return;
    }
    if(img->type() != DocumentType::STATIC) {
        mw->showError(tr("Can only print static images"));
        return;
    }
    QString pdfPath = model->directoryPath() + "/" + img->baseName() + ".pdf";
    p.setImage(img->getImage());
    p.setOutputPath(pdfPath);
    p.exec();
}

void Core::scalingRequest(QSize size, quint64 viewerToken) {
    if(mw->isVisible() && state.hasActiveImage) {
        // ⭐ 只查缓存：异步加载在途时 resize/滚轮不能在这里同步解码整图。
        // 在 GUI 线程取 QImage 快照交给 worker，worker 不再读 Image。
        std::shared_ptr<Image> forScale = model->cachedImage(state.currentFilePath);
        if(forScale) {
            auto sourceImage = forScale->getImage();
            if(sourceImage)
                model->scaler->requestScaled(
                    // 用当前模型键而不是 Image::mPath：后者可能保留用户输入的
                    // 8.3 短名/大小写，和 state.currentFilePath 精确比较会失配。
                    ScalerRequest(std::move(sourceImage), state.currentFilePath,
                                  size, viewerToken));
        }
    }
}

void Core::onScalingFinished(const QImage& scaled, const ScalerRequest& req) {
    // 路径在请求构造时已快照；不拿 state.currentImg 比较（若干切换路径上它
    // 不保证及时更新）。缩放请求只可能从 state.currentFilePath 命中缓存发出，
    // 因此请求路径就是这里可靠的归属判据。
    if (state.hasActiveImage && samePath(req.path(), state.currentFilePath)) {
        mw->onScalingFinished(scaled, req.viewerToken());
    }
}

void Core::reset() {
    editedImageCacheKeys.clear();
    scanMissedCurrentPath.clear();
    state.hasActiveImage = false;
    state.currentFilePath = "";
    // 旧图不再对应当前路径：清掉引用，避免扫描/加载空窗期读到上一张的元数据
    state.currentImg.reset();
    state.currentImageKey.clear();
    model->setDirectory("");
}

bool Core::loadPath(const QString& path) {
    if(path.isEmpty())
        return false;

    if(path.startsWith("file://", Qt::CaseInsensitive))
        return loadPath(path.mid(7));

    const QString& cleanPath = path;

    stopSlideshow();
    // 单文件分支自行管理；目录分支由 openPendingImage() 消费
    state.pendingOpen = PendingOpen::None;

    QFileInfo fileInfo(cleanPath);

    if(fileInfo.isDir()) {
        // ⭐ 目录枚举在 worker 线程：先登记待打开目标，列表就绪后由 onModelLoaded 打开首图。
        // 顺带修复"以目录作为命令行参数启动时窗口永不显示"：原实现走 isDir 分支
        // 只 setDirectory 后 return false，从不发 firstImageReady，而 main.cpp
        // 只在 firstImageReady 里 showGui。
        state.directoryPath = fileInfo.absoluteFilePath();
        state.pendingOpen = PendingOpen::First;
        if(!setDirectory(state.directoryPath)) {
            state.pendingOpen = PendingOpen::None;
            return false;
        }
        // 该目录已在内存（同一目录重复打开）：不会有 loaded 信号，直接打开
        if(!model->isScanning())
            openPendingImage();
        return true;
    }

    if(!fileInfo.isFile()) {
        mw->showError(tr("Could not open path: ") + cleanPath);
        qDebug() << "Could not open path:" << cleanPath;
        return false;
    }

    // load file
    state.directoryPath = fileInfo.absolutePath();
    // 目录扫描与目标图解码都是异步的，可并行进行：
    // 扫描尚未完成时先增量插入目标图（扫描结果随后会覆盖列表）
    if(!setDirectory(state.directoryPath))
        return false;

    {
        const QString absFilePath = fileInfo.absoluteFilePath();
        // 精确匹配失败时按平台规则回退（Windows 大小写/分隔符差异），
        // 命中现有模型条目就直接复用，避免同一文件以不同大小写插入两次。
        int index = findModelFileIndex(*model, absFilePath, nullptr);

        if(index == -1) {
            // 扫描在 worker 上进行，列表此刻必然为空/未包含目标文件：
            // 直接按后缀校验增量插入，不再依赖 MIME 兜底（后者会拒绝
            // 后缀受支持但 MIME 未收录的文件，导致显式打开失败）
            const QString previous = state.currentFilePath;
            // insertFile 会同步 emit fileAdded，而 onFileAdded 有"首个文件自动打开"
            // 分支；先登记当前路径让该分支跳过，统一由本函数随后加载
            state.currentFilePath = absFilePath;
            if(!model->insertFile(absFilePath)) {
                state.currentFilePath = previous;
                mw->showError(tr("Could not open path: ") + cleanPath);
                return false;
            }
            index = findModelFileIndex(*model, absFilePath, nullptr);
            if(index == -1) {
                state.currentFilePath = previous;
                mw->showError(tr("Could not open path: ") + cleanPath);
                return false;
            }
        }

        mw->enableDocumentView();
        // loadFileIndex() 会把 state.currentFilePath 设为模型条目记录的实际路径：
        // 大小写回退命中时，导航、缓存查找和当前图像都使用同一规范路径。
        return loadFileIndex(index, settings->usePreloader());
    }
}

bool Core::setDirectory(const QString& path) {
    if(model->directoryPath() != path) {
        this->reset();
        if(!model->setDirectory(path)) {
            mw->showError(tr("Could not load folder: ") + path);
            return false;
        }
        mw->setDirectoryPath(path);
    }
    return true;
}

bool Core::loadFileIndex(int index, bool preload) {
    if (!model)
        return false;

    // 显式加载会重新解码当前图，扫描重锚留下的“重放后再刷新”标记不再适用。
    scanMissedCurrentPath.clear();

    const auto& entry = model->fileEntryAt(index);
    const auto& path = entry.path;
    if (path.isEmpty())
        return false;

    state.currentFilePath = path;

    model->load(path);

    if (preload) {
        model->preload(model->nextOf(path));
        model->preload(model->prevOf(path));
    }

    updateInfoString();
    return true;
}

void Core::loadParentDir() {
    if(model->directoryPath().isEmpty())
        return;
    stopSlideshow();
    QFileInfo currentDir(model->directoryPath());
    QFileInfo parentDir(currentDir.absolutePath());
    if(parentDir.exists() && parentDir.isReadable())
        loadPath(parentDir.absoluteFilePath());
}

void Core::nextDirectory() {
    if(model->directoryPath().isEmpty())
        return;
    stopSlideshow();
    // 复用 siblingDirs 成员（内部按父目录 mtime + 排序设置缓存）：原先每次按键都新建
    // 临时 DirectoryManager 并全量重枚举父目录；父目录不存在/不可读时返回 false
    if(!siblingDirs.setDirectoryDirsOnly(QFileInfo(model->directoryPath()).absolutePath()))
        return;
    const QString next = siblingDirs.nextOfDir(model->directoryPath());
    if(!next.isEmpty()) {
        // ⭐ 列表异步枚举，目标图要等 loaded 后才知道索引（onModelLoaded → openPendingImage）
        state.pendingOpen = PendingOpen::First;
        if(!setDirectory(next)) {
            state.pendingOpen = PendingOpen::None;
            return;
        }
        QFileInfo fi(next);
        mw->showMessageDirectory(fi.baseName());
    } else {
        mw->showMessageDirectoryEnd();
    }
}

void Core::prevDirectory(bool selectLast) {
    if(model->directoryPath().isEmpty())
        return;
    // 见 nextDirectory()：复用带缓存的 siblingDirs，避免每次按键重扫父目录
    if(!siblingDirs.setDirectoryDirsOnly(QFileInfo(model->directoryPath()).absolutePath()))
        return;
    const QString prev = siblingDirs.prevOfDir(model->directoryPath());
    if(!prev.isEmpty()) {
        state.pendingOpen = selectLast ? PendingOpen::Last : PendingOpen::First;
        if(!setDirectory(prev)) {
            state.pendingOpen = PendingOpen::None;
            return;
        }
        QFileInfo fi(prev);
        mw->showMessageDirectory(fi.baseName());
    } else {
        mw->showMessageDirectoryStart();
    }
}

void Core::prevDirectory() {
    prevDirectory(false);
}

void Core::nextImage() {
    if(model->isEmpty() && folderEndAction != FOLDER_END_GOTO_ADJACENT)
        return;
    stopSlideshow();
    if(shuffle) {
        loadFileIndex(static_cast<int>(randomizer.next()), false);
        return;
    }
    int newIndex = model->indexOfFile(state.currentFilePath) + 1;
    if(newIndex >= model->fileCount()) {
        if(folderEndAction == FOLDER_END_LOOP) {
            newIndex = 0;
        } else if (folderEndAction == FOLDER_END_GOTO_ADJACENT) {
            nextDirectory();
            return;
        } else {
            if(!model->loaderBusy())
                mw->showMessageDirectoryEnd();
            return;
        }
    }
    loadFileIndex(newIndex, settings->usePreloader());
}

void Core::prevImage() {
    if(model->isEmpty() && folderEndAction != FOLDER_END_GOTO_ADJACENT)
        return;
    stopSlideshow();
    if(shuffle) {
        loadFileIndex(static_cast<int>(randomizer.prev()), false);
        return;
    }

    // 当前路径为空/不在列表（例如扫描漏掉的文件已撤掉显示、等待 watcher
    // 恢复）时从最后一张开始，避免 -2 被误报成“目录开头”。
    const int currentIndex = model->indexOfFile(state.currentFilePath);
    int newIndex = currentIndex < 0 ? model->fileCount() - 1 : currentIndex - 1;
    if(newIndex < 0) {
        if(folderEndAction == FOLDER_END_LOOP) {
            newIndex = model->fileCount() - 1;
        } else if (folderEndAction == FOLDER_END_GOTO_ADJACENT) {
            prevDirectory(true);
            return;
        } else {
            if(!model->loaderBusy())
                mw->showMessageDirectoryStart();
            return;
        }
    }
    loadFileIndex(newIndex, settings->usePreloader());
}

void Core::nextImageSlideshow() {
    if(model->isEmpty())
        return;
    if(shuffle) {
        loadFileIndex(static_cast<int>(randomizer.next()), false);
    } else {
        int newIndex = model->indexOfFile(state.currentFilePath) + 1;
        if(newIndex >= model->fileCount()) {
            if(loopSlideshow) {
                newIndex = 0;
            } else {
                stopSlideshow();
                mw->showMessage(tr("End of directory."));
                return;
            }
        }
        // ⭐ 异步加载：计时器改由 onModelItemReady 在图片就绪后启动，
        // 避免在目标尚未解码时提前开钟。
        loadFileIndex(newIndex, true);
    }
}

void Core::startSlideshowTimer() {
    // ⭐ 异步加载中不要兜底同步解码：图片就绪后 onModelItemReady 会再次调用
    // 只查缓存：异步加载在途时不要在这里同步解码整图
    auto img = model->cachedImage(state.currentFilePath);
    if(!img)
        return;
    if(img->type() == STATIC) {
        slideshowTimer.start();
    } else if(img->type() == ANIMATED) {
        auto anim = dynamic_cast<ImageAnimated *>(img.get());
        if(!anim)
            return;
        // 动画播放与固定停留计时是互斥的：先清掉可能属于上一张图的计时器，
        // 再按单帧/无效或多帧/未知帧数选择唯一的推进方式。
        slideshowTimer.stop();
        // ⭐ 只对"确知单帧"或"首帧都没解出来"的情况起固定停留计时。
        // frameCount() == 0 是帧数未知（imageCount() 扫描失败的动画），
        // startAnimation() 会正常播放它：再挂一个固定计时器会在动画没播完时把图
        // 切走（两个时钟互相抢，长动画被截断）。未知帧数与已知多帧动画统一由
        // playbackFinished 推进；未知帧数之后被 EOF 修正为 1 时，onAnimationTimer()
        // 的 count == 1 分支也会补发 playbackFinished，幻灯片不会停住。
        // !isValid()：没有一个可显示的帧，视图会拒绝播放（不会有 playbackFinished），
        // 只能靠计时器越过这张坏图。
        if(anim->frameCount() == 1 || !anim->isValid()) {
            slideshowTimer.start();
        } else {
            // 幻灯片开启时动画可能正被用户暂停：通过 GUI 控制接口恢复播放，
            // 由动画计时器和解码任务继续推进；固定停留计时器不能同时挂上。
            // 加载在途（mStartAnimationOnFrameReady）由 Viewer 的首帧就绪回调启动，
            // resumeAnimation() 会跳过，避免按旧播放头抢跑。
            mw->resumeAnimation();
        }
    }
}

void Core::jumpToFirst() {
    if(model->isEmpty())
        return;
    stopSlideshow();
    loadFileIndex(0, settings->usePreloader());
    mw->showMessageDirectoryStart();
}

void Core::jumpToLast() {
    if(model->isEmpty())
        return;
    stopSlideshow();
    loadFileIndex(model->fileCount() - 1, settings->usePreloader());
    mw->showMessageDirectoryEnd();
}

void Core::onLoadFailed(const QString &path) {
    mw->showMessage(tr("Load failed: ") + path);
    if(isCurrentFile(path)) {
        // 失败路径没有可用像素：清掉当前显示引用，避免后续像素操作把已关闭的
        // 旧图重新写回缓存/视图。
        const bool hadActiveImage = closeCurrentImage();
        // ⭐ 首图加载失败也要显示窗口：main.cpp 只在 firstImageReady 里 showGui
        if(!hadActiveImage)
            emit firstImageReady();
        // ⭐ 幻灯片异步加载失败时没有 onModelItemReady 可依赖：
        // 直接重启计时，到点后从当前（失败）图前进到下一张，避免整场幻灯片停住
        if(state.slideshowActive)
            slideshowTimer.start();
    }
}

void Core::onModelItemReady(const std::shared_ptr<Image>& img, const QString &path) {
    if(isCurrentFile(path)) {
        // 重新锚定后仍在途的加载会带着用户路径到达（大小写/8.3 短名可能不同）：
        // 缓存 entry 的键就是这条加载路径（Cache::insert 由目录模型显式给键），
        // 这里把键改到当前模型路径。rekey 以被改键的条目为准：目标键即使已被
        // 同一文件的另一次加载占用，也会被刚解码出的这份覆盖，保证
        // state.currentImg 与 cachedImage(state.currentFilePath) 是同一个对象。
        // 旧键若已被淘汰，img 作为 authoritative 直接回填规范键，避免再解码一次。
        if(path != state.currentFilePath)
            model->rekey(path, state.currentFilePath, img);
        state.currentImg = img;
        state.currentImageKey = state.currentFilePath;
        guiSetImage(img);
        emit firstImageReady();
        updateInfoString();

        // 幻灯片：图片就绪（可能刚异步解码完）后才启动停留计时
        if(state.slideshowActive)
            startSlideshowTimer();
    }
}

void Core::onModelItemUpdated(const QString& filePath) {
    if(samePath(filePath, state.currentFilePath)) {
        guiSetImage(residentImage(filePath));
        updateInfoString();
    }
}

void Core::onModelSortingChanged(SortingMode mode) {
    // ⭐ 乱序置换的重映射需要“排序前”的文件顺序，而 sortingChanged 是在排序之后才发出的，
    // 所以那件事在 applySortingMode() 里做；这里只同步界面。
    mw->onSortingChanged(mode);
}

void Core::guiSetImage(const std::shared_ptr<Image>& img) {
    state.hasActiveImage = true;
    if(!img) {
        mw->showMessage(tr("Error: could not load image."));
        return;
    }
    DocumentType type = img->type();
    if(type == STATIC) {
        // Canvas Painter takes QImage directly; avoid the extra QImage→QPixmap
        // conversion and keep the decoded pixels for texture upload.
        const auto image = img->getImage();
        if(image && !image->isNull())
            mw->showImage(*image);
    } else if(type == ANIMATED) {
        auto animated = std::dynamic_pointer_cast<ImageAnimated>(img);
        if(animated)
            mw->showAnimation(animated);
    } else if(type == VIDEO) {
        auto video = dynamic_cast<Video *>(img.get());
        showGui();
        mw->showVideo(video->filePath());
    }
    state.isEdited = img->isEdited();
    img->isEdited() ? mw->showSaveOverlay() : mw->hideSaveOverlay();
    // ⭐ EXIF 仅供信息叠加层使用，默认隐藏：仅在可见时读取，
    // 避免每张图都重复打开文件解析文本元数据
    if (mw->isImageInfoOverlayVisible())
        mw->setExifInfo(img->getExifTags());
}

void Core::onToggleImageInfo() {
    // 叠加层打开前才读取当前图 EXIF（隐藏期间切换图片不产生任何文件 I/O）
    if (!mw->isImageInfoOverlayVisible() && state.currentImg)
        mw->setExifInfo(state.currentImg->getExifTags());
    mw->toggleImageInfoOverlay();
}

void Core::updateInfoString() {
    QSize imageSize(0,0);
    qint64 fileSize = 0;

    const QString& curPath = state.currentFilePath;
    int index = model->indexOfFile(curPath);
    const auto& entry = model->fileEntryAt(index);   // 越界时返回 defaultEntry

    if(index >= 0) {
        // cachedImage() 只查缓存（绝不触发解码），一次查找同时完成 isLoaded+get
        if(auto img = model->cachedImage(curPath)) {
            imageSize = img->size();
            fileSize  = img->fileSize();
        }
    }

    mw->setCurrentInfo(index,
                       model->fileCount(),
                       entry.path,
                       entry.name,
                       imageSize,
                       fileSize,
                       state.slideshowActive,
                       state.shuffle,
                       state.isEdited);
}