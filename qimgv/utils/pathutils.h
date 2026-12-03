#pragma once

#include <QDir>
#include <QFileInfo>
#include <QString>

// "同一路径"判定（跨平台单一定义）。
// 两侧先做词法规范化（QDir::cleanPath：消掉重复分隔符、"."、".."），Windows 再按
// 大小写不敏感比较 —— 同一个文件会以「用户输入的大小写」「目录枚举的真实大小写」
// 「缓存/请求键」三种写法出现，必须按平台规则比较；POSIX 按规范化后的字节比较。
// 注意这是纯词法判定、不解析符号链接：POSIX 上 "link/../a.jpg" 与 "a.jpg" 会被视为
// 同一路径（若 link 指向别的目录，二者其实不同）。因此它只用于同一目录枚举管线内的
// 路径衔接（缓存键、watcher 事件归属、异步回调归属），不能替代 canonicalFilePath()。
// 两侧字符串相同时直接命中、零分配 —— 加载/缩放/列表回调几乎都走这条快路径。
inline bool samePath(const QString &lhs, const QString &rhs)
{
    if (lhs == rhs)
        return true;
#if defined(Q_OS_WIN)
    return QDir::cleanPath(lhs).compare(QDir::cleanPath(rhs), Qt::CaseInsensitive) == 0;
#else
    return QDir::cleanPath(lhs) == QDir::cleanPath(rhs);
#endif
}

// 文件身份判定：只有字符串完全相同才走零开销快路径，其余情况一律
// canonicalFilePath() 解析后再比较。
// 不能先 samePath()：cleanPath() 会词法消除 ".."，而 "link/../x" 在
// link 是符号链接时可能指向与 "x" 完全不同的文件。
// 用于保存/扫描重锚这种低频、必须确认文件身份的路径；canonicalFilePath()
// 是文件系统调用，不要放进缩略图/翻页热路径。
inline bool sameFile(const QString &lhs, const QString &rhs)
{
    if (lhs == rhs)
        return true;
    if (lhs.isEmpty() || rhs.isEmpty())
        return false;

    const QString canonicalLhs = QFileInfo(lhs).canonicalFilePath();
    const QString canonicalRhs = QFileInfo(rhs).canonicalFilePath();
    return !canonicalLhs.isEmpty()
           && !canonicalRhs.isEmpty()
           && samePath(canonicalLhs, canonicalRhs);
}

// 与 Qt 6.12 QSaveFile::open() 同语义地解析最终写入路径：
// 沿 symLinkTarget() 走最多 128 层；目标不存在也继续把路径设为 target
// （悬空链接仍会写到目标路径），只有循环/空 target 才退回原路径。
inline QString resolvedSaveTargetPath(const QString &path)
{
    QFileInfo info(path);
    const QString original = info.absoluteFilePath();
    if (!info.isSymLink())
        return original;

    int maxDepth = 128;
    for (QString target; maxDepth; --maxDepth) {
        target = info.symLinkTarget();
        if (target.isEmpty())
            break;
        info.setFile(target);
    }
    return maxDepth > 0 ? info.absoluteFilePath() : original;
}

// 保存目标身份：QSaveFile 沿 symLinkTarget() 解析链接，最终 rename 到链接
// 目标而不是替换链接本身；悬空链接也按目标路径处理。canonicalFilePath()
// 对“目标不存在”和“循环链接”都返回空，不能用来替代上面的解析。
inline bool sameSaveTarget(const QString &destPath, const QString &sourcePath)
{
    const QString destTarget = resolvedSaveTargetPath(destPath);
    const QString sourceTarget = resolvedSaveTargetPath(sourcePath);
    if(destTarget.isEmpty() || sourceTarget.isEmpty())
        return false;
    if(samePath(destTarget, sourceTarget))
        return true;
    return sameFile(destTarget, sourceTarget);
}
