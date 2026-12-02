#ifndef SCALERREQUEST_H
#define SCALERREQUEST_H

#include <QImage>
#include <QSize>
#include <QString>
#include <QMetaType>
#include <memory>
#include <utility>

// 一次 CPU 缩放请求的全部身份信息。
// ⭐ 不持有 Image：worker 只读一份在 GUI 线程取好的 QImage 快照。
// 这样编辑/丢弃编辑交换 ImageStatic 内部 shared_ptr 时，缩放线程不会与 GUI
// 线程并发读写同一个 shared_ptr（原实现的数据竞争）。
class ScalerRequest {
public:
    ScalerRequest() noexcept = default;

    ScalerRequest(std::shared_ptr<const QImage> image,
                  QString path,
                  QSize size,
                  quint64 viewerToken = 0) noexcept
        : m_image(std::move(image))
        , m_path(std::move(path))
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
    [[nodiscard]] const std::shared_ptr<const QImage>& imageRef() const noexcept {
        return m_image;
    }

    [[nodiscard]] const QString& path() const noexcept { return m_path; }

    [[nodiscard]] const QSize& sizeRef() const noexcept {
        return m_size;
    }

    // 视图侧请求令牌：原样带回，用于丢弃快速切图/连续变焦后的过期结果
    [[nodiscard]] quint64 viewerToken() const noexcept { return m_viewerToken; }

private:
    std::shared_ptr<const QImage> m_image;
    QString m_path;
    QSize m_size;
    quint64 m_viewerToken = 0;
    quint64 m_generation = 0;
};

// 任务级结构（非每像素热路径）：QImage 快照 + 路径快照用于 worker 隔离与
// 结果归属校验。保留少量 ABI 余量；新增成员前先评估必要性。
static_assert(sizeof(ScalerRequest) <= 80, "ScalerRequest 体积膨胀：检查新增成员是否必要");

// Qt 元类型（仍然安全）
Q_DECLARE_METATYPE(ScalerRequest)

#endif // SCALERREQUEST_H
