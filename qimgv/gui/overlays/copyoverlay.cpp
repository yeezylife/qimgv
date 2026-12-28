#include "copyoverlay.h"
#include "ui_copyoverlay.h"
#include <QSet>

CopyOverlay::CopyOverlay(FloatingWidgetContainer *parent) :
    OverlayWidget(parent),
    ui(new Ui::CopyOverlay)
{
    ui->setupUi(this);
    OverlayWidget::hide();
    setFadeEnabled(true);

    ui->closeButton->setIconPath(":/res/icons/common/overlay/close-dim16.png");
    ui->headerIcon->setIconPath(":/res/icons/common/overlay/copy16.png");
    ui->headerLabel->setText(tr("Copy to..."));
    mode = OVERLAY_COPY;

    createShortcuts();

    paths = settings->savedPaths();
    if(paths.count() < maxPathCount)
        createDefaultPaths();
    createPathWidgets();

    setAcceptKeyboardFocus(true);

    if(parent)
        setContainerSize(parent->size());

    readSettings();
    connect(settings, &Settings::settingsChanged, this, &CopyOverlay::readSettings);
}

CopyOverlay::~CopyOverlay() {
    delete ui;
}

void CopyOverlay::show() {
    OverlayWidget::show();
    setFocus();
}

void CopyOverlay::hide() {
    OverlayWidget::hide();
}

void CopyOverlay::setDialogMode(CopyOverlayMode _mode) {
    mode = _mode;
    if(mode == OVERLAY_COPY) {
        ui->headerIcon->setIconPath(":/res/icons/common/overlay/copy16.png");
        ui->headerLabel->setText(tr("Copy to..."));
    } else {
        ui->headerIcon->setIconPath(":/res/icons/common/overlay/move16.png");
        ui->headerLabel->setText(tr("Move to..."));
    }
}

CopyOverlayMode CopyOverlay::operationMode() {
    return mode;
}

void CopyOverlay::removePathWidgets() {
    for(int i = 0; i < pathWidgets.count(); i++) {
        QWidget *tmp = pathWidgets.at(i);
        ui->pathSelectorsLayout->removeWidget(tmp);
        delete tmp;
    }
    pathWidgets.clear();
}

void CopyOverlay::createPathWidgets() {
    removePathWidgets();

    // 修复 narrowing conversion
    int count = std::min(static_cast<int>(paths.length()), maxPathCount);

    for(int i = 0; i < count; i++) {
        PathSelectorMenuItem *item = new PathSelectorMenuItem(this);
        item->setDirectory(paths.at(i));
        item->setShortcutText(shortcuts.key(i));
        connect(item, &PathSelectorMenuItem::directorySelected, this, &CopyOverlay::requestFileOperation);
        pathWidgets.append(item);
        ui->pathSelectorsLayout->addWidget(item);
    }
}

void CopyOverlay::createShortcuts() {
    for(int i = 0; i < maxPathCount; i++)
        shortcuts.insert(QString::number(i + 1), i);
}

void CopyOverlay::requestFileOperation(const QString &path) {
    if(mode == OVERLAY_COPY)
        emit copyRequested(path);
    else
        emit moveRequested(path);
}

void CopyOverlay::readSettings() {
    // don't interfere with the main panel
    if(settings->panelEnabled() && settings->panelPosition() == PanelPosition::PANEL_BOTTOM) {
        setPosition(FloatingWidgetPosition::TOPLEFT);
    } else {
        setPosition(FloatingWidgetPosition::BOTTOMLEFT);
    }
    update();
}

// for some reason, duplicate folders may appear in the configuration
// we remove duplicate directories
void CopyOverlay::saveSettings() {
    paths.clear();
    QSet<QString> seen;
    for(int i = 0; i < pathWidgets.count(); i++) {
        QString path = pathWidgets.at(i)->path();
        if (!path.isEmpty() && !seen.contains(path)) {
            seen.insert(path);
            paths << pathWidgets.at(i)->directory();
        }
    }
    settings->setSavedPaths(paths);
}

void CopyOverlay::createDefaultPaths() {
    QString home = QDir::homePath();
    if (paths.count() < 1 || paths.at(0).isEmpty() || paths.at(0)[0] == '@') {
        paths.clear();
        paths << home;
    }
    if (paths.count() == 1 && paths.at(0) == home) {
        QDir dir(home);
        foreach(QFileInfo mfi, dir.entryInfoList()) {
            if (paths.count() >= maxPathCount) {
                break;
            }
            if(mfi.isFile()) {
                continue;
            }
            if(mfi.fileName() == "."  
            || mfi.fileName() ==  ".."
            // hide directory
            || mfi.fileName()[0] ==  '.' 
            // windows system directory
            || mfi.fileName() ==  "3D Objects"
            || mfi.fileName() ==  "Contacts"
            || mfi.fileName() ==  "Favorites"
            || mfi.fileName() ==  "Links"
            || mfi.fileName() ==  "Saved Games"
            || mfi.fileName() ==  "Searches"
            ) {
                continue;
            }
            QString qpath(home + "/" + mfi.fileName());
            // entryInfoList 返回的 QFileInfo 已包含路径信息，直接复用，避免二次 stat
            if (mfi.permission(QFile::WriteUser | QFile::ReadGroup)) {
                paths << qpath;
            }
        }
    }
}

// block native tab-switching so we can use it in shortcuts
bool CopyOverlay::focusNextPrevChild(bool next) {
    Q_UNUSED(next)
    return false;
}

void CopyOverlay::keyPressEvent(QKeyEvent *event) {
    event->accept();
    QString key = actionManager->keyForNativeScancode(event->nativeScanCode());
    if(shortcuts.contains(key)) {
        const int idx = shortcuts.value(key);
        // 路径数量可能少于快捷键数量，越界时直接忽略
        if(idx >= 0 && idx < pathWidgets.count())
            requestFileOperation(pathWidgets.at(idx)->directory());
    } else {
        actionManager->processEvent(event);
    }
}
