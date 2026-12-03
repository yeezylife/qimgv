#include "imagestatic.h"
#include "settings.h"
#include "utils/pathutils.h"
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QDebug>
#include <QImageReader>
#include <QImageWriter>

ImageStatic::ImageStatic(std::unique_ptr<DocumentInfo> info, int allocationLimitMB)
    : Image(std::move(info))
{
    loadWith(allocationLimitMB);
}

void ImageStatic::loadWith(int allocationLimitMB) {
    if(isLoaded()) {
        return;
    }

    const auto mimeType = mDocInfo->mimeType().name();
    if(mimeType == "image/vnd.microsoft.icon") {
        loadICO();
    } else {
        loadGeneric(allocationLimitMB);
    }
}

// 将 QImageIOHandler 的变换标志转换为 EXIF orientation 数字。
// 映射与 Qt 的 exif2Qt() 保持一一对应，避免 EXIF 5/7 被漏判或互换。
static int transformationToExifOrientation(QImageIOHandler::Transformations t) {
    if (t == QImageIOHandler::TransformationNone) return 1;
    if (t == QImageIOHandler::TransformationMirror) return 2;
    if (t == QImageIOHandler::TransformationRotate180) return 3;
    if (t == QImageIOHandler::TransformationFlip) return 4;
    if (t == QImageIOHandler::TransformationFlipAndRotate90) return 5;
    if (t == QImageIOHandler::TransformationRotate90) return 6;
    if (t == QImageIOHandler::TransformationMirrorAndRotate90) return 7;
    if (t == QImageIOHandler::TransformationRotate270) return 8;
    return 1;
}

void ImageStatic::loadGeneric(int allocationLimitMB) {
    QImageReader reader(mPath);

    reader.setAllocationLimit(allocationLimitMB);

    // 禁用 Qt 自动方向处理，统一由我们自己控制
    reader.setAutoTransform(false);

    QImage imageData;
    if(!reader.read(&imageData)) {
        // reader 失败但 imageData 可能仍然有效（Qt 的特性）
        if(imageData.isNull()) {
            return;
        }
    }

    // 缓存文本元数据（EXIF），保存时避免再次打开原文件
    for(const QString &key : reader.textKeys()) {
        const QString value = reader.text(key);
        if(!value.isEmpty()) {
            mTextMetadata.insert(key, value);
        }
    }

    QImage image = std::move(imageData);

    // ✅ 修复：只在合法 EXIF 范围内处理
    // 复用同一个 reader 读取方向，避免再次打开文件
    const int orientation = transformationToExifOrientation(reader.transformation());
    if (orientation >= 2 && orientation <= 8) {
        image = ImageLib::exifRotated(std::move(image), orientation);
        if (image.isNull()) {
            return;
        }
    }

    // Format_Mono 转换
    if (image.format() == QImage::Format_Mono) {
        image = std::move(image).convertToFormat(QImage::Format_Grayscale8);
    }

    if (image.isNull()) {
        return;
    }

    this->image = std::make_shared<const QImage>(std::move(image));
    mLoaded = true;
    // ⭐ 同步喂给 DocumentInfo（含最终显示尺寸），面板 getExifTags 直接复用，不再二次 QImageReader
    if(mDocInfo)
        mDocInfo->setCachedTextMetadata(mTextMetadata, this->image->size());
}

void ImageStatic::loadICO() {
    // ICO 加载逻辑：只解码面积最大的一帧，避免 QIcon 把所有尺寸都解出来
    QImageReader reader(mPath);
    const int count = reader.imageCount();
    if(count <= 0) {
        qWarning() << "ImageStatic::loadICO() - No images available in ICO file:" << mPath;
        return;
    }

    // 只读尺寸不解码，按面积选最大帧
    int bestIndex = 0;
    int bestArea = 0;
    for(int i = 0; i < count; ++i) {
        if(!reader.jumpToImage(i)) {
            continue;
        }
        const QSize s = reader.size();
        const int area = s.width() * s.height();
        if(area > bestArea) {
            bestArea = area;
            bestIndex = i;
        }
    }
    if(bestArea <= 0) {
        qWarning() << "ImageStatic::loadICO() - No valid frames in ICO file:" << mPath;
        return;
    }

    if(!reader.jumpToImage(bestIndex)) {
        qWarning() << "ImageStatic::loadICO() - Failed to select frame:" << mPath;
        return;
    }

    QImage img;
    if(!reader.read(&img) || img.isNull()) {
        qWarning() << "ImageStatic::loadICO() - Failed to decode frame:" << mPath;
        return;
    }

    image = std::make_shared<const QImage>(std::move(img));
    mLoaded = true;
    // ⭐ 与 loadGeneric 一致：解码期喂给 DocumentInfo，面板 getExifTags 不再在
    //    GUI 线程兜底打开文件。ICO 无文本元数据，只需带上实际解码帧的尺寸供 "Dimensions"
    if(mDocInfo)
        mDocInfo->setCachedTextMetadata({}, image->size());
}

int ImageStatic::getSaveQuality(QStringView ext) noexcept {
    // Qt 6: 使用 QStringView 避免字符串复制
    if (ext.compare(u"png", Qt::CaseInsensitive) == 0) {
        return 70;  // PNG 压缩级别 3-6 通常与 9 性能相当
    }
    if (ext.compare(u"webp", Qt::CaseInsensitive) == 0) {
        return 100;  // WebP 永远最高质量
    }
    if (ext.compare(u"jpg", Qt::CaseInsensitive) == 0 ||
        ext.compare(u"jpeg", Qt::CaseInsensitive) == 0) {
        return settings->ImageSaveQuality();
    }
    return settings->ImageSaveQuality();  // 默认使用全局图片质量设置
}

bool ImageStatic::save(QString destPath) {
    // QSaveFile 会沿 symlink 写最终目标（悬空链接也写到目标路径）；
    // 扩展名/编码格式应以实际写入路径为准。
    const QString formatPath = resolvedSaveTargetPath(destPath);
    const bool targetExists = QFileInfo(formatPath).exists();
    QString ext = QFileInfo(formatPath).suffix();
    if(ext.isEmpty())
        ext = QFileInfo(destPath).suffix();

    // 目标后缀可能是 raw 等 QImageWriter 不支持的格式；回退到链接名后缀
    // （若该后缀受支持）。否则保留原后缀，让 writer 给出明确错误。
    const QList<QByteArray> supportedFormats = QImageWriter::supportedImageFormats();
    const auto normalizedFormat = [](const QString &suffix) {
        QByteArray format = suffix.toLower().toUtf8();
        // Qt 的 JPEG handler 使用 "jpeg" 键；保存后缀仍保留用户选择的 "jpg"。
        if(format == "jpg")
            format = "jpeg";
        return format;
    };
    const auto isSupported = [&supportedFormats, &normalizedFormat](const QString &suffix) {
        return !suffix.isEmpty()
               && supportedFormats.contains(normalizedFormat(suffix));
    };
    if(!isSupported(ext)) {
        // 已存在的目标后缀不受支持时保持原后缀，让 writer 明确失败；
        // 只有目标尚未创建或后缀为空时才回退到链接名后缀。
        const QString fallbackExt = QFileInfo(destPath).suffix();
        if((!targetExists || ext.isEmpty()) && isSupported(fallbackExt))
            ext = fallbackExt;
    }

    const int quality = getSaveQuality(ext);
    // mPath 保留加载时的大小写/8.3 拼写，destPath 可能来自目录枚举；
    // 必须用 sameSaveTarget（按 QSaveFile 语义解析链接并比较最终目标），
    // 而不是 QString 精确比较，否则短名/符号链接会让保存后的视图回退到未编辑像素。
    const bool replacingSource = sameSaveTarget(destPath, mPath);

    // 获取要保存的图像
    const QImage *imgToSave = isEdited() ? imageEdited.get() : image.get();
    if(!imgToSave || imgToSave->isNull()) {
        qWarning() << "ImageStatic::save() - No valid image to save";
        return false;
    }

    // QSaveFile 先写临时文件、commit 时原子替换目标：
    // 失败/取消时原文件保持不变，无需再手工复制一份 backup。
    QSaveFile saveFile(destPath);
    if(!saveFile.open(QIODevice::WriteOnly)) {
        qWarning() << "ImageStatic::save() - Cannot open file for writing:" << destPath;
        return false;
    }

    // 以 UTF-8 编码解析格式，而不是 Latin1，以兼容 Windows 上的中文路径和元数据
    QImageWriter writer(&saveFile, ext.toUtf8());
    writer.setQuality(quality);

    // 保留原始图片的元数据（特别是 EXIF 中的文本字段）
    // 这修复了编辑后保存图片时中文标题变乱码的问题
    if(replacingSource || isEdited()) {
        for(auto it = mTextMetadata.constBegin(); it != mTextMetadata.constEnd(); ++it) {
            writer.setText(it.key(), it.value());
        }
    }

    if(!writer.write(*imgToSave)) {
        saveFile.cancelWriting();
        qWarning() << "ImageStatic::save() - Write failed:" << writer.errorString();
        return false;
    }

    if(!saveFile.commit()) {
        qWarning() << "ImageStatic::save() - Failed to commit file:" << destPath;
        return false;
    }

    // 保存成功：只有覆盖原路径时，编辑缓冲区才成为新的源图。
    // 另存为不能动 mPath 对应的 Image（缓存里它仍代表原文件）；否则
    // 原路径缓存会变成“B 的像素 + A 的路径”，返回 A 时显示错误内容。
    if(isEdited() && replacingSource) {
        image.swap(imageEdited);
        discardEditedImage();
    }

    // 刷新文档信息
    if(replacingSource) {
        mDocInfo->refresh();
    }

    return true;
}

bool ImageStatic::save() {
    return save(mPath);
}

const QImage& ImageStatic::currentImage() const noexcept {
    static const QImage nullImage;
    if(imageEdited) {
        return *imageEdited;
    }
    if(image) {
        return *image;
    }
    return nullImage;
}

std::shared_ptr<const QImage> ImageStatic::getSourceImage() const noexcept {
    return image;
}

std::shared_ptr<const QImage> ImageStatic::getImage() const noexcept {
    return isEdited() ? imageEdited : image;
}

int ImageStatic::height() const noexcept {
    const QImage &img = currentImage();
    return img.isNull() ? 0 : img.height();
}

int ImageStatic::width() const noexcept {
    const QImage &img = currentImage();
    return img.isNull() ? 0 : img.width();
}

QSize ImageStatic::size() const noexcept {
    const QImage &img = currentImage();
    return img.isNull() ? QSize() : img.size();
}

qsizetype ImageStatic::memoryBytes() const noexcept {
    // 原图和编辑副本都可能同时驻留（保存前需要保留原图以支持“丢弃编辑”），
    // 必须两者都计入缓存预算，否则编辑一张大图会出现预算之外的翻倍占用。
    qsizetype total = 0;
    if(image)
        total += image->sizeInBytes();
    if(imageEdited)
        total += imageEdited->sizeInBytes();
    return total;
}

bool ImageStatic::setEditedImage(std::unique_ptr<const QImage> imageEditedNew) {
    if(!imageEditedNew || imageEditedNew->width() <= 0 || imageEditedNew->height() <= 0) {
        return false;
    }
    
    discardEditedImage();
    imageEdited = std::shared_ptr<const QImage>(imageEditedNew.release());
    mEdited = true;
    return true;
}

bool ImageStatic::discardEditedImage() noexcept {
    if(imageEdited) {
        imageEdited.reset();
        mEdited = false;
        return true;
    }
    return false;
}

void ImageStatic::crop(QRect newRect) {
    const QImage &src = currentImage();

    if (src.isNull() || !newRect.isValid()) {
        return;
    }

    newRect = newRect.intersected(src.rect());
    if (newRect.isEmpty()) {
        return;
    }

    auto croppedImage = std::make_unique<QImage>(src.copy(newRect));

    if (!croppedImage || croppedImage->isNull()) {
        return;
    }

    setEditedImage(std::move(croppedImage));
}
