#pragma once

#include <QObject>
#include <QRunnable>
#include <QImage>
#include <atomic>
#include "scalerrequest.h"

class ScalerRunnable : public QObject, public QRunnable
{
    Q_OBJECT
public:
    // 按值接收并 move：请求由任务独占，不再复制一次 shared_ptr
    explicit ScalerRunnable(ScalerRequest request, std::atomic<quint64>* generation);

    void run() override;

signals:
    // ✅ worker 线程直接产出 QImage（隐式共享），UI 线程零深拷贝。
    // Canvas Painter 的 addImage() 接受 QImage，省掉 QPixmap 往返转换。
    void finished(QImage scaled, ScalerRequest req);

private:
    // 请求是否已被更新的一代取代（阶段边界自检）
    bool outdated() const;

    ScalerRequest m_request;
    std::atomic<quint64>* m_generation;
};