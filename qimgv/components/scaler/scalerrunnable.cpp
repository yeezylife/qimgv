#include "scalerrunnable.h"
#include "utils/imagelib.h"
#include <utility>

ScalerRunnable::ScalerRunnable(ScalerRequest request, std::atomic<quint64>* generation)
    : m_request(std::move(request)),
      m_generation(generation)
{
}

void ScalerRunnable::run()
{
    // 🚀 陈旧性自检：排队期间若有更新的请求到来（代数已递增），直接放弃，避免白算一次缩放
    if (outdated())
    {
        emit finished(QImage(), std::move(m_request));
        return;
    }

    const auto& imageContainer = m_request.imageRef();
    if (!imageContainer)
    {
        emit finished(QImage(), std::move(m_request));
        return;
    }

    auto imgPtr = imageContainer->getImage();
    if (!imgPtr || imgPtr->isNull())
    {
        emit finished(QImage(), std::move(m_request));
        return;
    }

    // 2️⃣ 缩放（目标尺寸由视图按源图比例算好，必须精确铺满）
    const QImage& sourceImage = *imgPtr;
    const QSize& targetSize = m_request.sizeRef();

    QImage scaled = ImageLib::scaledExact(sourceImage, targetSize);

    // 🚀 缩放结束后再自检一次：单次 resize 调用内部无法中断，
    // 但后续不再需要的格式转换可以省掉
    if (outdated())
    {
        emit finished(QImage(), std::move(m_request));
        return;
    }

    // 3️⃣ 保留现有缩放/质量逻辑（ImageLib::scaledExact + SmoothTransformation），
    //    直接交付 QImage 给 Canvas Painter，不再在 worker 里构造 QPixmap。
    emit finished(std::move(scaled), std::move(m_request));
}

bool ScalerRunnable::outdated() const
{
    return m_generation
           && m_generation->load(std::memory_order_relaxed) != m_request.generation();
}
