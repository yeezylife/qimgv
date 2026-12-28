#pragma once

#include <QTimer>
#include <QLabel>
#include "gui/customwidgets/overlaywidget.h"

namespace Ui {
class FloatingMessage;
}

enum FloatingMessageIcon {
    NO_ICON,
    ICON_DIRECTORY,
    ICON_LEFT_EDGE,
    ICON_RIGHT_EDGE,
    ICON_SUCCESS,
    ICON_WARNING,
    ICON_ERROR
};

class FloatingMessage : public OverlayWidget {
    Q_OBJECT 
public:
    FloatingMessage(FloatingWidgetContainer *parent);
    ~FloatingMessage();
    void showMessage(const QString &text, FloatingMessageIcon icon, int fadeDuration);
    void showMessage(const QString &text, FloatingWidgetPosition msgPosition, FloatingMessageIcon icon, int duration);

public slots:
    void show() override;
    void setText(const QString &text);

private:
    QTimer visibilityTimer;
    int hideDelay;
    FloatingWidgetPosition preferredPosition;
    Ui::FloatingMessage *ui;
    void doShowMessage(const QString &text, FloatingMessageIcon icon, int duration);
    void setIcon(FloatingMessageIcon icon);

    QString currentText;
    FloatingMessageIcon currentIcon;

protected:
    void mousePressEvent(QMouseEvent *event) override;
};
