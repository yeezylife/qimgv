#pragma once

#include <QString>
#include <QDebug>
#include <memory>
#include "utils/imagelib.h"
#include "utils/stuff.h"
#include "sourcecontainers/documentinfo.h"

class Image {
public:
    explicit Image(std::unique_ptr<DocumentInfo> info);

    Image(const Image &) = delete;
    Image &operator=(const Image &) = delete;
    Image(Image &&) = delete;
    Image &operator=(Image &&) = delete;

    // 【修改1】析构函数简化：使用 default，不再需要纯虚声明和类外定义
    // 既然类中已有其他纯虚函数，类本身就是抽象的，无需通过析构函数强制抽象
    virtual ~Image() = default;

    // --- 内联简单 getter 函数 ---
    // 返回常量引用：mPath 在构造期确定且生命周期随对象，避免每次调用复制 QString
    const QString& filePath() const { return mPath; }
    bool isLoaded() const { return mLoaded; }
    bool isEdited() const { return mEdited; }
    
    DocumentType type() const { 
        return mDocInfo ? mDocInfo->type() : DocumentType::NONE; 
    }
    
    QString fileName() const { 
        return mDocInfo ? mDocInfo->fileName() : QString(); 
    }
    
    QString baseName() const { 
        return mDocInfo ? mDocInfo->baseName() : QString(); 
    }
    
    qint64 fileSize() const { 
        return mDocInfo ? mDocInfo->fileSize() : 0; 
    }
    
    QDateTime lastModified() const { 
        return mDocInfo ? mDocInfo->lastModified() : QDateTime(); 
    }
    
   const QHash<QString, QString>& getExifTags() const { 
         static const QHash<QString, QString> empty;
         return mDocInfo ? mDocInfo->getExifTags() : empty; 
     }

    // --- 纯虚函数接口 ---
    // 当前可显示的静帧快照：
    //   ImageStatic : 原图或编辑后的整帧；
    //   ImageAnimated: 当前缓存帧，帧尚未解码时可能为空；
    //   Video       : 空图（视频由播放器渲染）。
    // 返回的 shared_ptr 在调用方持有期间保证像素存活；调用方不得假设
    // 它一定是整图或一定非空。
    virtual std::shared_ptr<const QImage> getImage() const = 0;
    virtual int height() const = 0;
    virtual int width() const = 0;
    virtual QSize size() const = 0;
    virtual bool save() = 0;
    virtual bool save(QString destPath) = 0;
    // 实际驻留内存估算，供 Cache/内存预算统一统计。
    // 默认 0 表示未知，由调用方回退到文件大小。
    virtual qsizetype memoryBytes() const { return 0; }

protected:
    // 成员变量
    std::unique_ptr<DocumentInfo> mDocInfo;
    QString mPath;
    QSize resolution;

    // 【修改2】成员变量默认初始化
    bool mLoaded = false;
    bool mEdited = false;
};
