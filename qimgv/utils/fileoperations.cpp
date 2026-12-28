#include "fileoperations.h"
#include "utils/pathutils.h"
#include <QFile>
#include <QCryptographicHash>
#if defined(Q_OS_WIN)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace {

// ✅ 合并 stat，避免重复 QFileInfo 构造
inline bool getFileInfo(const QString& path, QFileInfo& out) noexcept {
    out.setFile(path);
    return out.exists();
}

// ✅ 避免不必要 open（Qt6 已支持直接 setFileTime 静态调用）
inline void restoreFileTimestamps(const QString& path,
                                  const QDateTime& modTime,
                                  const QDateTime& readTime) noexcept
{
    QFile f(path);

    // 🚀 关键：只 open 一次
    if (!f.open(QIODevice::ReadWrite))
        return;

    f.setFileTime(modTime, QFileDevice::FileModificationTime);
    f.setFileTime(readTime, QFileDevice::FileAccessTime);
}

} // namespace

QString FileOperations::generateHash(const QString &str) {
    return QString(QCryptographicHash::hash(str.toUtf8(),
                                            QCryptographicHash::Md5).toHex());
}

namespace {
// dest 与 src 是否为同一目录条目 (父目录 canonical 相同 + 文件名相同)。
// 源本身是符号链接、目标目录是其所在目录 (含别名) 时 dest 就是源链接
// 本身, 不能走覆盖删除; 目标是另一个名字指向源的链接则不算同一条目。
bool sameDirEntry(const QString &destPath, const QString &srcPath) {
    const QFileInfo dest(destPath), src(srcPath);
    const QString destParent = QFileInfo(dest.absolutePath()).canonicalFilePath();
    const QString srcParent = QFileInfo(src.absolutePath()).canonicalFilePath();
    if (destParent.isEmpty() || srcParent.isEmpty())
        return samePath(destPath, srcPath);
#if defined(Q_OS_WIN)
    return samePath(destParent, srcParent)
           && dest.fileName().compare(src.fileName(), Qt::CaseInsensitive) == 0;
#else
    return destParent == srcParent && dest.fileName() == src.fileName();
#endif
}
// 文件身份判定 (inode / Windows 文件索引): 字符串比较在大小写不敏感卷
// (APFS/NTFS)、映射盘符 vs UNC、bind mount 等别名下会漏判同一文件,
// prepareDest 删目标即删源。身份相同则短路。
bool sameIdentity(const QString &a, const QString &b) {
#if defined(Q_OS_WIN)
    auto fileId = [](const QString &path, BY_HANDLE_FILE_INFORMATION &info) {
        // 长路径前缀: 超 MAX_PATH 时 CreateFileW 否则失败、身份判定退化
        QString winPath = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
        if (winPath.startsWith(QStringLiteral("\\\\?\\"))
            || winPath.startsWith(QStringLiteral("\\\\.\\"))) {
            // 已是长路径/设备路径前缀, 原样使用
        } else if (winPath.startsWith(QStringLiteral("\\\\"))) {
            winPath = QStringLiteral("\\\\?\\UNC\\") + winPath.mid(2);
        } else {
            winPath = QStringLiteral("\\\\?\\") + winPath;
        }
        HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(winPath.utf16()),
                               FILE_READ_ATTRIBUTES,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return false;
        const bool ok = GetFileInformationByHandle(h, &info) != 0;
        CloseHandle(h);
        return ok;
    };
    BY_HANDLE_FILE_INFORMATION ia{}, ib{};
    return fileId(a, ia) && fileId(b, ib)
           && ia.dwVolumeSerialNumber == ib.dwVolumeSerialNumber
           && ia.nFileIndexHigh == ib.nFileIndexHigh
           && ia.nFileIndexLow == ib.nFileIndexLow;
#else
    struct stat sa {}, sb {};
    return ::stat(QFile::encodeName(a).constData(), &sa) == 0
           && ::stat(QFile::encodeName(b).constData(), &sb) == 0
           && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
#endif
}
} // namespace

bool FileOperations::prepareDest(const QString &destPath, bool force, FileOpResult &result) {
    // ⭐ 返回 true 表示目标可写、调用方可继续；false 表示已设置 result 并应提前返回
    QFileInfo dest(destPath);
    // 悬空符号链接 exists()==false, 但目标位置已被占用: 跟随写入会写到
    // 链接指向处 (可能在目标目录外), 必须同样走覆盖确认
    if(!dest.exists() && !dest.isSymLink())
        return true;
#ifdef Q_OS_WIN32
    // 悬空链接 isWritable 可能为 false, 但删链接本身不需要目标可写
    if(dest.exists() && !dest.isWritable()) {
        result = DESTINATION_NOT_WRITABLE;
        return false;
    }
#endif
    // 指向目录的符号链接不是目录本身: 应走覆盖确认删链接, 而非永远拒绝
    if(dest.isDir() && !dest.isSymLink()) {
        result = DESTINATION_DIR_EXISTS;
        return false;
    }
    if(!force) {
        result = DESTINATION_FILE_EXISTS;
        return false;
    }
    if(!QFile::remove(destPath)) {
        result = OTHER_ERROR;
        return false;
    }
    return true;
}

void FileOperations::removeFile(const QString &filePath, FileOpResult &result) {
    QFileInfo fi;
    if (!getFileInfo(filePath, fi)) {
        result = SOURCE_DOES_NOT_EXIST;
        return;
    }

#ifdef Q_OS_WIN32
    if (!fi.isWritable()) {
        result = SOURCE_NOT_WRITABLE;
        return;
    }
#endif

    result = QFile::remove(filePath) ? SUCCESS : OTHER_ERROR;
}

void FileOperations::removeDir(const QString &dirPath, bool recursive, FileOpResult &result) {
    QDir dir(dirPath);

    if (!dir.exists()) {
        result = SOURCE_DOES_NOT_EXIST;
        return;
    }

    if (recursive) {
        result = dir.removeRecursively() ? SUCCESS : OTHER_ERROR;
        return;
    }

    if (dir.rmdir(dirPath)) {
        result = SUCCESS;
    } else {
        result = dir.isEmpty() ? OTHER_ERROR : DIRECTORY_NOT_EMPTY;
    }
}

QString FileOperations::decodeResult(const FileOpResult &result) {
    switch (result) {
    case SUCCESS: return QObject::tr("Operation completed succesfully.");
    case DESTINATION_FILE_EXISTS: return QObject::tr("Destination file exists.");
    case DESTINATION_DIR_EXISTS: return QObject::tr("Destination directory exists.");
    case SOURCE_NOT_WRITABLE: return QObject::tr("Source file is not writable.");
    case DESTINATION_NOT_WRITABLE: return QObject::tr("Destination is not writable.");
    case SOURCE_DOES_NOT_EXIST: return QObject::tr("Source file does not exist.");
    case DESTINATION_DOES_NOT_EXIST: return QObject::tr("Destination does not exist.");
    case DIRECTORY_NOT_EMPTY: return QObject::tr("Directory is not empty.");
    case NOTHING_TO_DO: return QObject::tr("Nothing to do.");
    default: return QObject::tr("Other error.");
    }
}

void FileOperations::copyFileTo(const QString &srcPath,
                               const QString &destDirPath,
                               bool force,
                               FileOpResult &result)
{
    QFileInfo src;
    if (!getFileInfo(srcPath, src)) {
        result = SOURCE_DOES_NOT_EXIST;
        return;
    }

    QFileInfo dirInfo(destDirPath);
    if (!dirInfo.exists() || !dirInfo.isDir() || !dirInfo.isWritable()) {
        result = DESTINATION_NOT_WRITABLE;
        return;
    }

    const QString destPath = QDir(destDirPath).filePath(src.fileName());
    // 目标目录经符号链接/尾斜杠/大小写等别名指向源目录时, destPath 就是
    // 源文件本身: 字符串比较目录名识别不出, force 覆盖会先删源文件。
    // 按文件身份判定 (canonical), 同一文件直接无操作。
    if (sameDirEntry(destPath, srcPath)
        || (!QFileInfo(destPath).isSymLink() && sameIdentity(destPath, srcPath))) {
        result = NOTHING_TO_DO;
        return;
    }
    if(!prepareDest(destPath, force, result))
        return;

    const auto modTime = src.lastModified();
    const auto readTime = src.lastRead();

    if (QFile::copy(srcPath, destPath)) {
        restoreFileTimestamps(destPath, modTime, readTime);
        result = SUCCESS;
    } else {
        result = OTHER_ERROR;
    }
}

void FileOperations::moveFileTo(const QString &srcPath,
                               const QString &destDirPath,
                               bool force,
                               FileOpResult &result)
{
    QFileInfo src;
    if (!getFileInfo(srcPath, src) || !src.isWritable()) {
        result = SOURCE_NOT_WRITABLE;
        return;
    }

    QFileInfo dirInfo(destDirPath);
    if (!dirInfo.exists() || !dirInfo.isDir() || !dirInfo.isWritable()) {
        result = DESTINATION_NOT_WRITABLE;
        return;
    }

    const QString destPath = QDir(destDirPath).filePath(src.fileName());
    // 同 copyFileTo: 别名目录下 destPath 即源文件, 不能走覆盖删除路径
    if (sameDirEntry(destPath, srcPath)
        || (!QFileInfo(destPath).isSymLink() && sameIdentity(destPath, srcPath))) {
        result = NOTHING_TO_DO;
        return;
    }

    // 🚀 1️⃣ rename 快路径（避免 copy）: 仅当目标不存在时。
    // POSIX rename(2) 会直接替换已有目标 (含悬空链接), 绕过覆盖确认。
    const QFileInfo destInfo(destPath);
    if (!destInfo.exists() && !destInfo.isSymLink()
        && QFile::rename(srcPath, destPath)) {
        result = SUCCESS;
        return;
    }

    if(!prepareDest(destPath, force, result))
        return;

    const auto modTime = src.lastModified();
    const auto readTime = src.lastRead();

    if (QFile::copy(srcPath, destPath)) {
        if (QFile::remove(srcPath)) {
            restoreFileTimestamps(destPath, modTime, readTime);
            result = SUCCESS;
            return;
        }
        QFile::remove(destPath);
    }

    result = OTHER_ERROR;
}

void FileOperations::rename(const QString &srcPath,
                            const QString &newName,
                            bool force,
                            FileOpResult &result)
{
    QFileInfo src;
    if (!getFileInfo(srcPath, src) || !src.isWritable()) {
        result = SOURCE_NOT_WRITABLE;
        return;
    }

    if (newName.isEmpty() || newName == src.fileName()) {
        result = NOTHING_TO_DO;
        return;
    }

    // newName 必须是纯文件名: 含分隔符/绝对路径会把文件移出当前目录,
    // 与 DirectoryManager 按 newName 建条目的假设冲突
    if (newName.contains('/')
        || newName == "." || newName == ".."
        || QFileInfo(newName).isAbsolute()) {
        result = OTHER_ERROR;
        return;
    }
#ifdef Q_OS_WIN32
    // 反斜杠分隔符、ADS 冒号、尾随点/空格在 Windows 上会改变目标语义;
    // POSIX 上这些是合法文件名字符, 不拒绝
    if (newName.contains('\\') || newName.contains(':')
        || newName.endsWith('.') || newName.endsWith(' ')) {
        result = OTHER_ERROR;
        return;
    }
    // Windows 保留设备名 (含带扩展名形态 CON.jpg)
    const QString stem = newName.section('.', 0, 0).toUpper();
    static const QStringList reserved = {
        "CON", "PRN", "AUX", "NUL",
        "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
        "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
    if (reserved.contains(stem)) {
        result = OTHER_ERROR;
        return;
    }
#endif

    const QString destPath = QDir(src.absolutePath()).filePath(newName);
    // 大小写不敏感文件系统上仅改大小写时 destPath 与源是同一文件:
    // 不能走 prepareDest 的删除路径, 直接 rename
    if (!sameDirEntry(destPath, srcPath)
        && (QFileInfo(destPath).isSymLink() || !sameIdentity(destPath, srcPath))
        && !prepareDest(destPath, force, result))
        return;

    result = QFile::rename(srcPath, destPath) ? SUCCESS : OTHER_ERROR;
}

void FileOperations::moveToTrash(const QString &filePath, FileOpResult &result) {
    QFileInfo fi;
    if (!getFileInfo(filePath, fi) || !fi.isWritable()) {
        result = SOURCE_NOT_WRITABLE;
        return;
    }

    result = QFile::moveToTrash(filePath) ? SUCCESS : OTHER_ERROR;
}