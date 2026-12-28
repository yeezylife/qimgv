#include "cache.h"
#include <algorithm>
#include <utility>

Cache::Cache(size_t maxSize, size_t maxBytes)
    : mMaxCacheSize(static_cast<qsizetype>(maxSize))
    , mMaxBytes(maxBytes)
{
}

size_t Cache::estimateBytes(const std::shared_ptr<Image> &img) noexcept {
    // ⭐ 优先用 Image 自己的完整驻留估算：静态图会把原图+编辑副本都算上，
    // 动画会把帧窗口算上，避免 Cache 只看到 getImage() 的一份像素。
    if(img) {
        const qsizetype bytes = img->memoryBytes();
        if(bytes > 0)
            return static_cast<size_t>(bytes);
        if(auto qimg = img->getImage()) {
            const qsizetype imageBytes = qimg->sizeInBytes();
            if(imageBytes > 0)
                return static_cast<size_t>(imageBytes);
        }
        // 动图/未就绪兜底：至少按文件大小计，避免 0 字节条目永不淘汰
        const qint64 fileBytes = img->fileSize();
        if(fileBytes > 0)
            return static_cast<size_t>(fileBytes);
    }
    return 1024ULL * 1024ULL;
}

bool Cache::contains(const QString &path) const {
    return items.contains(path);
}

std::shared_ptr<Image> Cache::get(const QString &path) {
    auto it = items.find(path);
    if (it == items.end())
        return nullptr;

    // 命中即提升到 MRU 头，保证淘汰时 LRU 顺序始终新鲜
    moveToFront(it.value());
    return it.value()->item;
}

std::shared_ptr<Image> Cache::take(const QString &path) {
    auto it = items.find(path);
    if(it == items.end())
        return nullptr;
    // move 而非拷贝：零引用计数操作；返回对象在调用处析构，避免在这里释放
    // 大块像素。调用者若只判空，移动本身无额外成本。
    auto img = std::move(it.value()->item);
    mCurrentBytes -= it.value()->bytes;
    lruList.erase(it.value());
    items.erase(it);
    return img;
}

bool Cache::rekey(const QString &oldPath, const QString &newPath,
                  const std::shared_ptr<Image> &authoritative) {
    if(newPath.isEmpty())
        return false;
    if(oldPath == newPath)
        return true;

    // 兜底对象的字节数估算只读已解码尺寸/文件大小，不解码
    const size_t authBytes = authoritative ? estimateBytes(authoritative) : 0;
    // 被覆盖的对象在临界区外析构：Image 释放可能回收大块像素/停止解码器
    [[maybe_unused]] std::shared_ptr<Image> displaced;

    {
        auto it = items.find(oldPath);
        if(it != items.end()) {
            // 链表节点就地改键（迭代器在 erase/insert 之间保持有效），LRU 位置不变
            ListIt node = it.value();
            const size_t bytes = node->bytes;

            auto existing = items.find(newPath);
            if(existing == items.end()) {
                items.erase(it);
                node->key = newPath;
                items.insert(newPath, node);
                return true;
            }

            // 新键已被占用。若只是同一对象的另一种拼写（别名），直接丢旧键；
            // 若是另一对象，以被改键的对象为准覆盖 —— 调用方要锚定的正是它，
            // 保留目标对象会让 cachedImage(newPath) 返回另一份像素。
            ListIt target = existing.value();
            if(target->item != node->item) {
                const size_t targetBytes = target->bytes;
                displaced = std::move(target->item);
                target->item = std::move(node->item);
                target->bytes = bytes;
                mCurrentBytes -= targetBytes;
                mCurrentBytes += bytes;
                moveToFront(target);
            }
            // 旧键无论别名还是被覆盖的冲突条目都要删除，且只扣一次字节
            mCurrentBytes -= bytes;
            lruList.erase(node);
            items.erase(it);
            return true;
        }

        // 旧键不在缓存：加载仍在途（不凭空造对象），或条目已被淘汰/缓存禁用而对象
        // 仍被调用方持有。后者用 authoritative 回填规范键，不重新解码。
        if(!authoritative)
            return false;

        auto existing = items.find(newPath);
        if(existing == items.end()) {
            lruList.push_front({newPath, authoritative, authBytes});
            items.insert(newPath, lruList.begin());
            mCurrentBytes += authBytes;
        } else {
            ListIt target = existing.value();
            if(target->item != authoritative) {
                const size_t targetBytes = target->bytes;
                displaced = std::move(target->item);
                target->item = authoritative;
                target->bytes = authBytes;
                mCurrentBytes -= targetBytes;
                mCurrentBytes += authBytes;
            }
            // 当前图应待在 MRU 头（回填后马上会被 get/缩放命中）
            moveToFront(target);
        }
        if(mCurrentBytes > mMaxBytes || items.size() > mMaxCacheSize)
            evictLRUItems();
        return true;
    }
}

bool Cache::insert(const QString &key, const std::shared_ptr<Image> &img) {
    if (!img || key.isEmpty()) return false;

    // 先刷新已有条目的动态驻留字节（动画帧窗口/编辑副本可能已变化），
    // 再估算新条目，最后按准确总量淘汰。
    refreshBytes();

    // 估算只读已解码尺寸/完整驻留字节，不触发解码/IO
    const size_t bytes = estimateBytes(img);

    auto it = items.find(key);
    if (it != items.end()) {
        // 原地更新，保持原有返回语义（false = 已存在，非新增）
        mCurrentBytes -= it.value()->bytes;
        it.value()->item = img;
        it.value()->bytes = bytes;
        mCurrentBytes += bytes;
        moveToFront(it.value());
        if (mCurrentBytes > mMaxBytes || items.size() > mMaxCacheSize)
            evictLRUItems();
        return false;
    }

    lruList.push_front({key, img, bytes});
    items.insert(key, lruList.begin());
    mCurrentBytes += bytes;

    if (mCurrentBytes > mMaxBytes || items.size() > mMaxCacheSize) {
        evictLRUItems();
    }

    return true;
}

void Cache::remove(const QString &path) {
    auto it = items.find(path);
    if (it == items.end()) return;

    mCurrentBytes -= it.value()->bytes;
    lruList.erase(it.value());
    items.erase(it);
}

void Cache::clear() {
    lruList.clear();
    items.clear();
    mCurrentBytes = 0;
}

void Cache::moveToFront(ListIt it) {
    if (it == lruList.begin()) return;
    lruList.splice(lruList.begin(), lruList, it);
}

void Cache::refreshBytes() {
    // 条目数上限很小（默认 20），每次插入/淘汰全量重采样仍是廉价操作；
    // 换来的是动画帧窗口增长后不会被永久低估。
    mCurrentBytes = 0;
    for(auto &node : lruList) {
        node.bytes = estimateBytes(node.item);
        mCurrentBytes += node.bytes;
    }
}

void Cache::evictLRUItems() {
    // ⭐ 超大单图允许独占一项，避免大于上限的图片永远 miss 而反复解码；
    // mMaxCacheSize == 0 视为禁用，此时清空
    if(mMaxCacheSize == 0) {
        lruList.clear();
        items.clear();
        mCurrentBytes = 0;
        return;
    }
    refreshBytes();
    while (lruList.size() > 1 &&
           (items.size() > mMaxCacheSize || mCurrentBytes > mMaxBytes)) {
        auto lastIt = std::prev(lruList.end());

        mCurrentBytes -= lastIt->bytes;
        items.remove(lastIt->key);
        lruList.pop_back(); // O(1)
    }
}
