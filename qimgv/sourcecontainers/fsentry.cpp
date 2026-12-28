#include "fsentry.h"
#include <QFileInfo>
#include <QDateTime>
#include <algorithm>
#include <chrono>
#include <utility>

FSEntry::FSEntry() noexcept = default;

QString FSEntry::extractFileName(const QString& path) {
    qsizetype pos = path.lastIndexOf('/');
#ifdef _WIN32
    pos = std::max(pos, path.lastIndexOf('\\'));
#endif

    if (pos < 0)
        return path;

    return path.mid(pos + 1);
}

namespace {
// QDateTime(ms) -> file_time_type：仅用于排序与变更比较，毫秒精度足够
std::filesystem::file_time_type toFileTime(const QDateTime &dt) {
    using namespace std::chrono;
    // 无效时间 toMSecsSinceEpoch() 返回极小值, duration 转换溢出为 UB
    if (!dt.isValid())
        return std::filesystem::file_time_type::min();
    // from_sys 内部做 epoch 偏移减法: libstdc++ file_clock epoch 为
    // 2174 年 (偏移约 6.44e12 ms), 负向 -9e12 ms 会 signed overflow。
    // 钳到各标准库都可表示的范围 (约 1890..2223 年), 排序精度足够
    const qint64 ms = qBound(-2'500'000'000'000LL, dt.toMSecsSinceEpoch(),
                             8'000'000'000'000LL);
    return file_clock::from_sys(system_clock::time_point(milliseconds(ms)));
}

std::uintmax_t fileSizeClamped(const QFileInfo &fi) {
    // size() 失败返回 -1 (exists 与 size 之间文件被删等竞态), 不能 cast 成巨值
    const qint64 size = fi.size();
    return size > 0 ? static_cast<std::uintmax_t>(size) : 0;
}

// 唯一 stat 实现：QFileInfo 首次访问触发一次 stat 并缓存全部元数据，
// 取代 directory_entry 构造 + file_size + last_write_time 的 3 次 stat
// name == nullptr 表示无名重载，exists() 成功后才解析文件名，避免失败路径无效计算
std::optional<FSEntry> fromPathImpl(const QString &filePath, const QString *name) {
    QFileInfo fi(filePath);
    if (!fi.exists())
        return std::nullopt;

    FSEntry result;
    result.path = filePath;
    result.name = name ? *name : FSEntry::extractFileName(filePath);
    result.isDirectory = fi.isDir();

    if (!result.isDirectory) {
        result.size = fileSizeClamped(fi);
        result.modifyTime = toFileTime(fi.lastModified());
    }

    return result;
}
} // namespace

std::optional<FSEntry> FSEntry::fromPath(const QString &filePath) {
    // 无名重载传空指针，文件名延迟到 exists() 成功后解析
    return fromPathImpl(filePath, nullptr);
}

std::optional<FSEntry> FSEntry::fromPath(const QString &filePath, const QString &name) {
    // 调用方已给出文件名时直接复用，避免二次解析路径
    return fromPathImpl(filePath, &name);
}

bool FSEntry::refresh(const QFileInfo &fi) {
    // ⭐ 复用外部 QFileInfo：mtime 或 size 任一变化都算元数据变化。
    // 原子替换在粗粒度时间戳文件系统上可能 mtime 不变但 size 变了。
    if(fi.isDir() != isDirectory)
        return false;
    if(isDirectory)
        return false;
    const auto newTime = toFileTime(fi.lastModified());
    const auto newSize = fileSizeClamped(fi);
    bool changed = false;
    if(newTime != modifyTime) {
        modifyTime = newTime;
        changed = true;
    }
    if(newSize != size) {
        size = newSize;
        changed = true;
    }
    return changed;
}

FSEntry::FSEntry(const QString &filePath) {
    // 与 fromPath 共用同一套单次 stat 逻辑，避免两处实现漂移
    if (auto entry = fromPath(filePath))
        *this = std::move(*entry);
}

FSEntry::FSEntry(FilePath _path, FileName _name, std::uintmax_t _size,
                 std::filesystem::file_time_type _modifyTime, bool _isDirectory) noexcept
    : path(std::move(_path.value)),
      name(std::move(_name.value)),
      size(_size),
      modifyTime(_modifyTime),
      isDirectory(_isDirectory)
{}

FSEntry::FSEntry(FilePath _path, FileName _name, std::uintmax_t _size, bool _isDirectory) noexcept
    : path(std::move(_path.value)),
      name(std::move(_name.value)),
      size(_size),
      isDirectory(_isDirectory)
{}

FSEntry::FSEntry(FilePath _path, FileName _name, bool _isDirectory) noexcept
    : path(std::move(_path.value)),
      name(std::move(_name.value)),
      isDirectory(_isDirectory)
{}

bool FSEntry::operator==(const QString &anotherPath) const noexcept {
    return path == anotherPath;
}