#ifndef SCALERREQUEST_H
#define SCALERREQUEST_H

#include <QSize>
#include <QMetaType>
#include <memory>
#include <utility>
#include "sourcecontainers/image.h"

// 一次 CPU 缩放请求的全部身份信息。
// 路径不单独存一份：Image 已持有唯一权威路径（Image::filePath()，返回常引用），
// 请求里再放一个 QString 只会让每次按值传递多付一次原子引用计数。
class ScalerRequest {
public:
    ScalerRequest() noexcept = default;

    ScalerRequest(std::shared_ptr<Image> image,
                  QSize size,
                  quint64 viewerToken = 0) noexcept
        : m_image(std::move(image))
        , m_size(size)
        , m_viewerToken(viewerToken)
    {}

    // ✅ 保持默认语义（Qt6 已优化）
    ScalerRequest(const ScalerRequest&) = default;
    ScalerRequest(ScalerRequest&&) noexcept = default;
    ScalerRequest& operator=(const ScalerRequest&) = default;
    ScalerRequest& operator=(ScalerRequest&&) noexcept = default;

    // 🚀 代数：requestScaled 时递增打戳，用于排队中任务启动前的陈旧性自检
    [[nodiscard]] quint64 generation() const noexcept { return m_generation; }
    void setGeneration(quint64 g) noexcept { m_generation = g; }

    // 🚀 高频路径：全部返回引用
    [[nodiscard]] const std::shared_ptr<Image>& imageRef() const noexcept {
        return m_image;
    }

    [[nodiscard]] const QSize& sizeRef() const noexcept {
        return m_size;
    }

    // 视图侧请求令牌：原样带回，用于丢弃快速切图/连续变焦后的过期缩放结果
    [[nodiscard]] quint64 viewerToken() const noexcept { return m_viewerToken; }

private:
    std::shared_ptr<Image> m_image;
    QSize m_size;
    quint64 m_viewerToken = 0;
    quint64 m_generation = 0;
};

// 任务级结构（非每像素热路径）：上界断言防回归，非精确尺寸（ABI 相关）
// 当前 x86-64 口径 16 + 8 + 8 + 8 = 40 字节；断言留 8 字节余量，
// 新增成员前先评估必要性，别让它膨胀成多行缓存。
static_assert(sizeof(ScalerRequest) <= 48, "ScalerRequest 体积膨胀：检查新增成员是否必要");

// Qt 元类型（仍然安全）
Q_DECLARE_METATYPE(ScalerRequest)

#endif // SCALERREQUEST_H
