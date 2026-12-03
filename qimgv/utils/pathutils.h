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

// 把路径规范到文件系统实际位置：存在的路径用 canonicalFilePath()；
// 悬空目标或 canonical 解析失败时，父目录优先 canonical，文件名保留。
// 这样既处理大小写/8.3，也避免 "link/../x" 被词法折叠到错误位置。
// 契约：canonical 解析成功时返回 canonical 形式；resolvedSaveTargetPath()
// 返回的结果遵守同一契约，DirectoryModel::saveFile() 直接把它当模型/缓存键，
// 不再二次 canonical（sameSaveTarget() 的身份比较除外）。目标不存在或
// 解析失败时退回规范化的父目录 + 文件名（无目录部分或父目录不可解析时
// 退回 absoluteFilePath()）。
// 注意：这是缓存/身份用的规范化；QSaveFile 实际传给 open() 的仍是调用方
// 原始 destPath，不能拿本函数结果去覆盖保存路径。
inline QString normalizedSaveTargetPath(const QString &path)
{
    if (path.isEmpty())
        return QString();

    const QFileInfo info(path);
    QString canonical = info.canonicalFilePath();
    if (!canonical.isEmpty())
        return canonical;

    QString normalized = QDir::fromNativeSeparators(path);
    const qsizetype slash = normalized.lastIndexOf(u'/');
    if (slash > 0) {
        QString parent = normalized.left(slash);
        if (parent.size() == 2 && parent.at(1) == QLatin1Char(':'))
            parent += QLatin1Char('/');
        const QString canonicalParent = QFileInfo(parent).canonicalFilePath();
        if (!canonicalParent.isEmpty())
            return QDir(canonicalParent).filePath(info.fileName());
    }
    return info.absoluteFilePath();
}

// 与 Qt 6.12 QSaveFile::open() 同语义地解析最终写入路径：
// 沿 symLinkTarget() 走最多 128 层；目标不存在也继续把路径设为 target
// （悬空链接仍会写到目标路径）。链中间某层的 symLinkTarget() 为空时，
// 返回最后解析到的路径；只有首层为空、或解析满 128 次（此时不再探测
// 是否已到非链接目标——含 128 个链接的链即使最后一次已落到最终文件也
// 回退，Qt 同此边界）才回到原路径（返回值仍会规范化）。
// 返回值的规范化契约与 normalizedSaveTargetPath() 相同，见上。
inline QString resolvedSaveTargetPath(const QString &path)
{
    if (path.isEmpty())
        return QString();

    QFileInfo info(path);
    if (!info.isSymLink())
        return normalizedSaveTargetPath(path);

    int maxDepth = 128;
    for (QString target; maxDepth; --maxDepth) {
        target = info.symLinkTarget();
        if (target.isEmpty())
            break;
        info.setFile(target);
    }
    return maxDepth > 0 ? normalizedSaveTargetPath(info.filePath())
                        : normalizedSaveTargetPath(path);
}

// 比较两个“尚未存在”的保存目标：父目录用 canonical 形式，文件名按平台
// 规则比较。不能退回 samePath(pathA,pathB)：cleanPath() 会词法消除 ".."，
// 而父目录可能是符号链接。
inline bool sameMissingSaveTarget(const QString &lhs, const QString &rhs)
{
    const QFileInfo lhsInfo(lhs);
    const QFileInfo rhsInfo(rhs);
    const QString lhsParent = QFileInfo(lhsInfo.absolutePath()).canonicalFilePath();
    const QString rhsParent = QFileInfo(rhsInfo.absolutePath()).canonicalFilePath();
    return !lhsParent.isEmpty()
           && !rhsParent.isEmpty()
           && samePath(lhsParent, rhsParent)
           && samePath(lhsInfo.fileName(), rhsInfo.fileName());
}

// 保存目标身份：QSaveFile 沿 symLinkTarget() 解析链接，最终 rename 到链接
// 目标而不是替换链接本身；悬空链接也按目标路径处理。canonicalFilePath()
// 对“目标不存在”和“循环链接”都返回空，不能用来替代上面的解析。
inline bool sameSaveTarget(const QString &destPath, const QString &sourcePath)
{
    if (destPath.isEmpty() || sourcePath.isEmpty())
        return false;

    const QString destTarget = resolvedSaveTargetPath(destPath);
    const QString sourceTarget = resolvedSaveTargetPath(sourcePath);
    if (destTarget.isEmpty() || sourceTarget.isEmpty())
        return false;
    if (destTarget == sourceTarget)
        return true;

    const QString canonicalDest = QFileInfo(destTarget).canonicalFilePath();
    const QString canonicalSource = QFileInfo(sourceTarget).canonicalFilePath();
    if (!canonicalDest.isEmpty() && !canonicalSource.isEmpty())
        return samePath(canonicalDest, canonicalSource);

    return sameMissingSaveTarget(destTarget, sourceTarget);
}
