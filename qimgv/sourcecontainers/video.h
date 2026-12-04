#pragma once

#include <QImage>
#include <QProcess>
#include <QFile>
#include "image.h"

class Video : public Image {
public:
    Video(std::unique_ptr<DocumentInfo> _info);

    // 视频帧由播放器渲染，这里始终返回空图。
    std::shared_ptr<const QImage> getImage() const override;
    int height() const override;
    int width() const override;
    QSize size() const override;

public:
    bool save() override;
    bool save(QString destPath) override;


private:
    void loadInternal();

    uint srcWidth = 0;
    uint srcHeight = 0;
};
