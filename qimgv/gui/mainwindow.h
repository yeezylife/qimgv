#pragma once
#include <QHBoxLayout>
#include <QTimer>
#include <QHash>
#include <QLocale>
#include <QSize>
#include <QString>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QCloseEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QResizeEvent>
#include <QShowEvent>
#include <QKeyEvent>
#include <QWheelEvent>
#include <QEvent>
#include <QPointer>
#include <memory>
#include <QImage>
#include "gui/customwidgets/floatingwidgetcontainer.h"
#include "gui/viewers/viewerwidget.h"
#include "gui/overlays/controlsoverlay.h"
#include "gui/overlays/fullscreeninfooverlayproxy.h"
#include "gui/overlays/floatingmessageproxy.h"
#include "gui/overlays/saveconfirmoverlay.h"
#include "gui/panels/sidepanel/sidepanel.h"
#include "gui/panels/croppanel/croppanel.h"
#include "gui/overlays/cropoverlay.h"
#include "gui/overlays/copyoverlay.h"
#include "gui/overlays/changelogwindow.h"
#include "gui/overlays/imageinfooverlayproxy.h"
#include "gui/overlays/renameoverlay.h"
#include "gui/dialogs/resizedialog.h"
#include "gui/centralwidget.h"
#include "gui/dialogs/filereplacedialog.h"
#include "components/actionmanager/actionmanager.h"
#include "settings.h"
#include "gui/dialogs/settingsdialog.h"
#include "gui/viewers/documentwidget.h"
#include "gui/panels/infobar/infobarproxy.h"
#include "utils/win11window.h"
#ifdef USE_KDE_BLUR
#include <KWindowEffects>
#endif

struct CurrentInfo {
    int index = 0;
    int fileCount = 0;
    QString fileName;
    QString filePath;
    QString directoryName;
    QString directoryPath;
    QSize imageSize;
    qint64 fileSize = 0;
    bool slideshow = false;
    bool shuffle = false;
    bool edited = false;
};

class ImageAnimated;

// 优化：info bar 输出缓存，文本未变化时跳过 setInfo
struct InfoBarCache {
    QString position;
    QString fileName;
    QString info;
};

enum ActiveSidePanel {
    SIDEPANEL_CROP,
    SIDEPANEL_NONE
};

class MW : public FloatingWidgetContainer
{
    Q_OBJECT
public:
    explicit MW(QWidget *parent = nullptr);
    bool isCropPanelActive();
    void onScalingFinished(const QImage& scaled, quint64 requestToken);
    void showImage(const QImage& image);
    void showAnimation(const std::shared_ptr<ImageAnimated>& image);
    void showVideo(QString file);
    // 幻灯片启动时恢复已暂停的动画播放（只对当前显示中的有效动画生效）
    void resumeAnimation();
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    void setCurrentInfo(int fileIndex, int fileCount, const QString& filePath, const QString& fileName, QSize imageSize, qint64 fileSize, bool slideshow, bool shuffle, bool edited);
    void setExifInfo(const QHash<QString, QString> &exifInfo);
    bool isImageInfoOverlayVisible() const;

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    bool showConfirmation(const QString& title, const QString& msg);
    DialogResult fileReplaceDialog(const QString &source, const QString &target, FileReplaceMode mode, bool multiple);

private:
    ViewerWidget *viewerWidget = nullptr;
    QHBoxLayout *layout;
    QTimer windowGeometryChangeTimer;
    int currentDisplay = 0;
    bool showInfoBarFullscreen = false;
    bool showInfoBarWindowed = false;
    bool maximized = false;
    DocumentWidget *docWidget = nullptr;
    CentralWidget *centralWidget = nullptr;
    ActiveSidePanel activeSidePanel = SIDEPANEL_NONE;
    SidePanel *sidePanel = nullptr;
    CopyOverlay *copyOverlay = nullptr;
    SaveConfirmOverlay *saveOverlay = nullptr;
    RenameOverlay *renameOverlay = nullptr;
    std::unique_ptr<FloatingMessageProxy> floatingMessage;
    CropPanel *cropPanel = nullptr;
    CropOverlay *cropOverlay = nullptr;
    QPointer<ChangelogWindow> changelogWindow;
    std::unique_ptr<ImageInfoOverlayProxy> imageInfoOverlay;
    ControlsOverlay *controlsOverlay = nullptr;
    std::unique_ptr<FullscreenInfoOverlayProxy> infoBarFullscreen;
    InfoBarProxy *infoBarWindowed = nullptr;
    CurrentInfo info{};
    QHash<QString, QString> m_exifInfo;  // 优化：使用 QHash 代替 QMap
    bool fullUiInitialized = false;
    bool firstShowHandled = false;
    QString m_lastWindowTitle;
    InfoBarCache m_windowedBar;
    InfoBarCache m_fullscreenBar;
    QLocale m_locale;
    FullscreenChromeState m_fullscreenChromeState;

    void saveWindowGeometry();
    void restoreWindowGeometry();
    void saveCurrentDisplay();
    void setupUi();

    void applyWindowedBackground();
    void applyFullscreenBackground();
    void mouseDoubleClickEvent(QMouseEvent *event) override;

    void setupCropPanel();
    void setupCopyOverlay();
    void setupSaveOverlay();
    void setupRenameOverlay();
    void preShowResize(QSize sz);
    void setInteractionEnabled(bool mode);
    // 仅刷新裁剪遮罩的几何，不重置 CropPanel 的比例选择
    void updateCropOverlayGeometry();

    // 辅助方法
    QString calculateWindowTitle(bool showStates, const QString& fileSizeStr, const QString& states);
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    void calculateInfoBarContent(QString& infoText, QString& sizeText, bool showStates, const QString& fileSizeStr, const QString& states);

private slots:
    void updateCurrentDisplay();
    void readSettings();
    void adaptToWindowState();
    void onWindowGeometryChanged();
    void onInfoUpdated();
    void showScriptSettings();

protected:
    void mouseMoveEvent(QMouseEvent *event) override;
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *e) override;
    void dropEvent(QDropEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;

signals:
    void opened(QString);
    void fullscreenStateChanged(bool);
    void copyRequested(QString);
    void moveRequested(QString);
    void copyUrlsRequested(QList<QString>, QString);
    void moveUrlsRequested(QList<QString>, QString);
    void resizeRequested(QSize);
    void renameRequested(QString);
    void cropRequested(QRect);
    void cropAndSaveRequested(QRect);
    void discardEditsRequested();
    void saveAsClicked();
    void saveRequested();
    void saveAsRequested(QString);
    void sortingSelected(SortingMode);
    // viewerWidget
    void scalingRequested(QSize, quint64);
    void zoomIn();
    void zoomOut();
    void zoomInCursor();
    void zoomOutCursor();
    void scrollUp();
    void scrollDown();
    void scrollLeft();
    void scrollRight();
    void pauseVideo();
    void stopPlayback();
    void seekVideoForward();
    void seekVideoBackward();
    void frameStep();
    void frameStepBack();
    void toggleMute();
    void volumeUp();
    void volumeDown();
    void toggleTransparencyGrid();
    void droppedIn(const QMimeData*, QObject*);
    void draggedOut();
    void setLoopPlayback(bool);
    void playbackFinished();
    void playbackError(QString message);

public slots:
    void setupFullUi();
    void showDefault();
    void showCropPanel();
    void hideCropPanel();
    void enableDocumentView();
    void showOpenDialog(const QString & path);
    void showSaveDialog(const QString & filePath);
    QString getSaveFileName(const QString & fileName);
    void showResizeDialog(QSize initialSize);
    void showSettings();
    void triggerFullScreen();
    void showMessageDirectory(const QString & dirName);
    void showMessageDirectoryEnd();
    void showMessageDirectoryStart();
    void showMessageFitWindow();
    void showMessageFitWidth();
    void showMessageFitOriginal();
    void showFullScreen();
    void showWindowed();
    void triggerCopyOverlay();
    void showMessage(const QString & text);
    void showMessage(const QString & text, int duration);
    void showMessageSuccess(const QString & text);
    void showWarning(const QString & text);
    void showError(const QString & text);
    void triggerMoveOverlay();
    void closeFullScreenOrExit();
    void close();
    void triggerCropPanel();
    void updateCropPanelData();
    void showSaveOverlay();
    void hideSaveOverlay(); 
    void showChangelogWindow();
    void showChangelogWindow(const QString &text);
    void fitWindow();
    void fitWidth();
    void fitOriginal();
    void fitWindowStretch();
    void switchFitMode();
    void closeImage();
    void showContextMenu();
    void onSortingChanged(SortingMode);
    void toggleImageInfoOverlay();
    void toggleRenameOverlay(const QString & currentName);
    void setDirectoryPath(const QString & path);
    void toggleLockZoom();
    void toggleLockView();
    void toggleFullscreenInfoBar();
    void minimize();
};
