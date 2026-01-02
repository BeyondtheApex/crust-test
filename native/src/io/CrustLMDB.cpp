/**
 * CrustLMDB.cpp - LMDB 数据库封装实现
 */

#include "io/CrustLMDB.h"
#include <lmdb.h>
#include <cstring>
#include <filesystem>

#ifdef _WIN32
#include <windows.h>
#endif

namespace crust {
namespace io {

// ============================================================================
// Windows UTF-8 路径辅助函数
// ============================================================================

#ifdef _WIN32
/**
 * 将 UTF-8 字符串转换为 std::filesystem::path
 * Windows 需要特殊处理 UTF-8 路径
 */
static std::filesystem::path utf8ToPath(const std::string& utf8Path) {
    if (utf8Path.empty()) return {};
    
    // UTF-8 -> UTF-16
    int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, nullptr, 0);
    if (wideLen <= 0) return std::filesystem::path(utf8Path);
    
    std::wstring widePath(wideLen - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, widePath.data(), wideLen);
    
    return std::filesystem::path(widePath);
}

/**
 * 将 UTF-8 路径转换为 ANSI 路径字符串 (用于 LMDB)
 * 使用 Windows 短路径 (8.3 格式) 来避免 Unicode 问题
 */
static std::string utf8ToAnsiPath(const std::string& utf8Path) {
    if (utf8Path.empty()) return utf8Path;
    
    // 步骤1: UTF-8 -> UTF-16
    int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, nullptr, 0);
    if (wideLen <= 0) return utf8Path;
    
    std::wstring widePath(wideLen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, widePath.data(), wideLen);
    
    // 步骤2: 获取短路径 (8.3 格式)
    DWORD shortLen = GetShortPathNameW(widePath.c_str(), nullptr, 0);
    if (shortLen == 0) {
        // 如果获取短路径失败，尝试直接转换为 ANSI
        int ansiLen = WideCharToMultiByte(CP_ACP, 0, widePath.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (ansiLen <= 0) return utf8Path;
        
        std::string ansiPath(ansiLen - 1, '\0');
        WideCharToMultiByte(CP_ACP, 0, widePath.c_str(), -1, ansiPath.data(), ansiLen, nullptr, nullptr);
        return ansiPath;
    }
    
    std::wstring shortPath(shortLen, L'\0');
    GetShortPathNameW(widePath.c_str(), shortPath.data(), shortLen);
    
    // 步骤3: UTF-16 短路径 -> ANSI
    int ansiLen = WideCharToMultiByte(CP_ACP, 0, shortPath.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (ansiLen <= 0) return utf8Path;
    
    std::string ansiPath(ansiLen - 1, '\0');
    WideCharToMultiByte(CP_ACP, 0, shortPath.c_str(), -1, ansiPath.data(), ansiLen, nullptr, nullptr);
    
    return ansiPath;
}
#else
static std::filesystem::path utf8ToPath(const std::string& utf8Path) {
    return std::filesystem::path(utf8Path);
}

static std::string utf8ToAnsiPath(const std::string& utf8Path) {
    return utf8Path;  // 非 Windows 平台直接返回
}
#endif

// ============================================================================
// 构造/析构
// ============================================================================

CrustDatabase::CrustDatabase() = default;

CrustDatabase::~CrustDatabase() {
    close();
}

CrustDatabase::CrustDatabase(CrustDatabase&& other) noexcept
    : env_(other.env_)
    , dbi_(other.dbi_)
    , currentTxn_(other.currentTxn_)
    , txnIsReadOnly_(other.txnIsReadOnly_)
    , reserveTxn_(other.reserveTxn_) {
    other.env_ = nullptr;
    other.dbi_ = 0;
    other.currentTxn_ = nullptr;
    other.reserveTxn_ = nullptr;
}

CrustDatabase& CrustDatabase::operator=(CrustDatabase&& other) noexcept {
    if (this != &other) {
        close();
        env_ = other.env_;
        dbi_ = other.dbi_;
        currentTxn_ = other.currentTxn_;
        txnIsReadOnly_ = other.txnIsReadOnly_;
        reserveTxn_ = other.reserveTxn_;
        other.env_ = nullptr;
        other.dbi_ = 0;
        other.currentTxn_ = nullptr;
        other.reserveTxn_ = nullptr;
    }
    return *this;
}

// ============================================================================
// 打开/关闭
// ============================================================================

bool CrustDatabase::open(const std::string& path, const LMDBOptions& options) {
    if (env_) return false;  // 已打开
    
    // 创建目录 (使用 UTF-8 路径转换)
    auto fsPath = utf8ToPath(path);
    std::filesystem::create_directories(fsPath);
    
    // 创建环境
    int rc = mdb_env_create(&env_);
    if (rc != 0) return false;
    
    // 设置最大数据库数量
    mdb_env_set_maxdbs(env_, options.maxDbs);
    
    // 设置 map 大小
    mdb_env_set_mapsize(env_, options.mapSize);
    
    // 构建标志
    unsigned int flags = 0;
    if (options.readOnly) flags |= MDB_RDONLY;
    if (options.noSync) flags |= MDB_NOSYNC;
    if (options.noMetaSync) flags |= MDB_NOMETASYNC;
#ifndef _WIN32
    if (options.writeMap) flags |= MDB_WRITEMAP;
    if (options.mapAsync) flags |= MDB_MAPASYNC;
#endif
    
    // 打开环境 (Windows 需要使用 ANSI 路径)
    std::string openPath = utf8ToAnsiPath(path);
    rc = mdb_env_open(env_, openPath.c_str(), flags, 0664);
    if (rc != 0) {
        mdb_env_close(env_);
        env_ = nullptr;
        return false;
    }
    
    // 打开默认数据库
    MDB_txn* txn;
    rc = mdb_txn_begin(env_, nullptr, 0, &txn);
    if (rc != 0) {
        mdb_env_close(env_);
        env_ = nullptr;
        return false;
    }
    
    rc = openDbi(txn);
    if (rc != 0) {
        mdb_txn_abort(txn);
        mdb_env_close(env_);
        env_ = nullptr;
        return false;
    }
    
    mdb_txn_commit(txn);
    return true;
}

void CrustDatabase::close() {
    if (reserveTxn_) {
        mdb_txn_abort(reserveTxn_);
        reserveTxn_ = nullptr;
    }
    if (currentTxn_) {
        mdb_txn_abort(currentTxn_);
        currentTxn_ = nullptr;
    }
    if (env_) {
        mdb_dbi_close(env_, dbi_);
        mdb_env_close(env_);
        env_ = nullptr;
        dbi_ = 0;
    }
}

int CrustDatabase::openDbi(MDB_txn* txn) {
    return mdb_dbi_open(txn, nullptr, 0, &dbi_);
}

// ============================================================================
// 简单 API
// ============================================================================

bool CrustDatabase::put(int32_t cx, int32_t cz, const std::vector<uint8_t>& data) {
    return put(cx, cz, data.data(), data.size());
}

bool CrustDatabase::put(int32_t cx, int32_t cz, const uint8_t* data, size_t size) {
    if (!env_ || !data) return false;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, 0, &txn);
    if (rc != 0) return false;
    
    ChunkKey chunkKey(cx, cz);
    uint8_t keyBytes[ChunkKey::SIZE];
    chunkKey.toBytes(keyBytes);
    
    MDB_val key = { ChunkKey::SIZE, keyBytes };
    MDB_val value = { size, const_cast<uint8_t*>(data) };
    
    rc = mdb_put(txn, dbi_, &key, &value, 0);
    if (rc != 0) {
        mdb_txn_abort(txn);
        return false;
    }
    
    return mdb_txn_commit(txn) == 0;
}

std::vector<uint8_t> CrustDatabase::get(int32_t cx, int32_t cz) {
    if (!env_) return {};
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, MDB_RDONLY, &txn);
    if (rc != 0) return {};
    
    ChunkKey chunkKey(cx, cz);
    uint8_t keyBytes[ChunkKey::SIZE];
    chunkKey.toBytes(keyBytes);
    
    MDB_val key = { ChunkKey::SIZE, keyBytes };
    MDB_val value;
    
    rc = mdb_get(txn, dbi_, &key, &value);
    if (rc != 0) {
        mdb_txn_abort(txn);
        return {};
    }
    
    std::vector<uint8_t> result(
        static_cast<uint8_t*>(value.mv_data),
        static_cast<uint8_t*>(value.mv_data) + value.mv_size
    );
    
    mdb_txn_abort(txn);  // 只读事务用 abort 释放
    return result;
}

bool CrustDatabase::getPtr(int32_t cx, int32_t cz, const uint8_t** outData, size_t* outSize) {
    if (!env_ || !outData || !outSize) return false;
    
    *outData = nullptr;
    *outSize = 0;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, MDB_RDONLY, &txn);
    if (rc != 0) return false;
    
    ChunkKey chunkKey(cx, cz);
    uint8_t keyBytes[ChunkKey::SIZE];
    chunkKey.toBytes(keyBytes);
    
    MDB_val key = { ChunkKey::SIZE, keyBytes };
    MDB_val value;
    
    rc = mdb_get(txn, dbi_, &key, &value);
    if (rc != 0) {
        mdb_txn_abort(txn);
        return false;
    }
    
    // LMDB 的 mmap 指针在只读事务 abort 后仍然有效
    // 直到下一次写事务修改该数据
    *outData = static_cast<const uint8_t*>(value.mv_data);
    *outSize = value.mv_size;
    
    mdb_txn_abort(txn);
    return true;
}

bool CrustDatabase::del(int32_t cx, int32_t cz) {
    if (!env_) return false;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, 0, &txn);
    if (rc != 0) return false;
    
    ChunkKey chunkKey(cx, cz);
    uint8_t keyBytes[ChunkKey::SIZE];
    chunkKey.toBytes(keyBytes);
    
    MDB_val key = { ChunkKey::SIZE, keyBytes };
    
    rc = mdb_del(txn, dbi_, &key, nullptr);
    if (rc != 0 && rc != MDB_NOTFOUND) {
        mdb_txn_abort(txn);
        return false;
    }
    
    return mdb_txn_commit(txn) == 0;
}

bool CrustDatabase::exists(int32_t cx, int32_t cz) {
    if (!env_) return false;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, MDB_RDONLY, &txn);
    if (rc != 0) return false;
    
    ChunkKey chunkKey(cx, cz);
    uint8_t keyBytes[ChunkKey::SIZE];
    chunkKey.toBytes(keyBytes);
    
    MDB_val key = { ChunkKey::SIZE, keyBytes };
    MDB_val value;
    
    rc = mdb_get(txn, dbi_, &key, &value);
    mdb_txn_abort(txn);
    
    return rc == 0;
}

// ============================================================================
// Section 级别 API
// ============================================================================

bool CrustDatabase::putSection(int32_t sx, int32_t sy, int32_t sz, 
                                const uint8_t* data, size_t size) {
    if (!env_ || !data) return false;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, 0, &txn);
    if (rc != 0) return false;
    
    SectionKey sectionKey(sx, sy, sz);
    uint8_t keyBytes[SectionKey::SIZE];
    sectionKey.toBytes(keyBytes);
    
    MDB_val key = { SectionKey::SIZE, keyBytes };
    MDB_val value = { size, const_cast<uint8_t*>(data) };
    
    rc = mdb_put(txn, dbi_, &key, &value, 0);
    if (rc != 0) {
        mdb_txn_abort(txn);
        return false;
    }
    
    return mdb_txn_commit(txn) == 0;
}

bool CrustDatabase::getSectionPtr(int32_t sx, int32_t sy, int32_t sz,
                                   const uint8_t** outData, size_t* outSize) {
    if (!env_ || !outData || !outSize) return false;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, MDB_RDONLY, &txn);
    if (rc != 0) return false;
    
    SectionKey sectionKey(sx, sy, sz);
    uint8_t keyBytes[SectionKey::SIZE];
    sectionKey.toBytes(keyBytes);
    
    MDB_val key = { SectionKey::SIZE, keyBytes };
    MDB_val value;
    
    rc = mdb_get(txn, dbi_, &key, &value);
    if (rc != 0) {
        mdb_txn_abort(txn);
        return false;
    }
    
    *outData = static_cast<const uint8_t*>(value.mv_data);
    *outSize = value.mv_size;
    
    mdb_txn_abort(txn);
    return true;
}

bool CrustDatabase::delSection(int32_t sx, int32_t sy, int32_t sz) {
    if (!env_) return false;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, 0, &txn);
    if (rc != 0) return false;
    
    SectionKey sectionKey(sx, sy, sz);
    uint8_t keyBytes[SectionKey::SIZE];
    sectionKey.toBytes(keyBytes);
    
    MDB_val key = { SectionKey::SIZE, keyBytes };
    
    rc = mdb_del(txn, dbi_, &key, nullptr);
    if (rc != 0 && rc != MDB_NOTFOUND) {
        mdb_txn_abort(txn);
        return false;
    }
    
    return mdb_txn_commit(txn) == 0;
}

bool CrustDatabase::sectionExists(int32_t sx, int32_t sy, int32_t sz) {
    if (!env_) return false;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, MDB_RDONLY, &txn);
    if (rc != 0) return false;
    
    SectionKey sectionKey(sx, sy, sz);
    uint8_t keyBytes[SectionKey::SIZE];
    sectionKey.toBytes(keyBytes);
    
    MDB_val key = { SectionKey::SIZE, keyBytes };
    MDB_val value;
    
    rc = mdb_get(txn, dbi_, &key, &value);
    mdb_txn_abort(txn);
    
    return rc == 0;
}

bool CrustDatabase::putChunkMeta(int32_t cx, int32_t cz, 
                                  const uint8_t* data, size_t size) {
    if (!env_ || !data) return false;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, 0, &txn);
    if (rc != 0) return false;
    
    ChunkMetaKey metaKey(cx, cz);
    uint8_t keyBytes[ChunkMetaKey::SIZE];
    metaKey.toBytes(keyBytes);
    
    MDB_val key = { ChunkMetaKey::SIZE, keyBytes };
    MDB_val value = { size, const_cast<uint8_t*>(data) };
    
    rc = mdb_put(txn, dbi_, &key, &value, 0);
    if (rc != 0) {
        mdb_txn_abort(txn);
        return false;
    }
    
    return mdb_txn_commit(txn) == 0;
}

bool CrustDatabase::getChunkMetaPtr(int32_t cx, int32_t cz,
                                     const uint8_t** outData, size_t* outSize) {
    if (!env_ || !outData || !outSize) return false;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, MDB_RDONLY, &txn);
    if (rc != 0) return false;
    
    ChunkMetaKey metaKey(cx, cz);
    uint8_t keyBytes[ChunkMetaKey::SIZE];
    metaKey.toBytes(keyBytes);
    
    MDB_val key = { ChunkMetaKey::SIZE, keyBytes };
    MDB_val value;
    
    rc = mdb_get(txn, dbi_, &key, &value);
    if (rc != 0) {
        mdb_txn_abort(txn);
        return false;
    }
    
    *outData = static_cast<const uint8_t*>(value.mv_data);
    *outSize = value.mv_size;
    
    mdb_txn_abort(txn);
    return true;
}

bool CrustDatabase::delChunkMeta(int32_t cx, int32_t cz) {
    if (!env_) return false;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, 0, &txn);
    if (rc != 0) return false;
    
    ChunkMetaKey metaKey(cx, cz);
    uint8_t keyBytes[ChunkMetaKey::SIZE];
    metaKey.toBytes(keyBytes);
    
    MDB_val key = { ChunkMetaKey::SIZE, keyBytes };
    
    rc = mdb_del(txn, dbi_, &key, nullptr);
    if (rc != 0 && rc != MDB_NOTFOUND) {
        mdb_txn_abort(txn);
        return false;
    }
    
    return mdb_txn_commit(txn) == 0;
}

bool CrustDatabase::chunkMetaExists(int32_t cx, int32_t cz) {
    if (!env_) return false;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, MDB_RDONLY, &txn);
    if (rc != 0) return false;
    
    ChunkMetaKey metaKey(cx, cz);
    uint8_t keyBytes[ChunkMetaKey::SIZE];
    metaKey.toBytes(keyBytes);
    
    MDB_val key = { ChunkMetaKey::SIZE, keyBytes };
    MDB_val value;
    
    rc = mdb_get(txn, dbi_, &key, &value);
    mdb_txn_abort(txn);
    
    return rc == 0;
}

// ============================================================================
// Section Header API (无压缩，mmap 直接访问)
// ============================================================================

bool CrustDatabase::putSectionHeader(int32_t sx, int32_t sy, int32_t sz,
                                      const uint8_t* data, size_t size) {
    if (!env_ || !data) return false;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, 0, &txn);
    if (rc != 0) return false;
    
    SectionHeaderKey headerKey(sx, sy, sz);
    uint8_t keyBytes[SectionHeaderKey::SIZE];
    headerKey.toBytes(keyBytes);
    
    MDB_val key = { SectionHeaderKey::SIZE, keyBytes };
    MDB_val value = { size, const_cast<uint8_t*>(data) };
    
    rc = mdb_put(txn, dbi_, &key, &value, 0);
    if (rc != 0) {
        mdb_txn_abort(txn);
        return false;
    }
    
    return mdb_txn_commit(txn) == 0;
}

bool CrustDatabase::getSectionHeaderPtr(int32_t sx, int32_t sy, int32_t sz,
                                         const uint8_t** outData, size_t* outSize) {
    if (!env_ || !outData || !outSize) return false;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, MDB_RDONLY, &txn);
    if (rc != 0) return false;
    
    SectionHeaderKey headerKey(sx, sy, sz);
    uint8_t keyBytes[SectionHeaderKey::SIZE];
    headerKey.toBytes(keyBytes);
    
    MDB_val key = { SectionHeaderKey::SIZE, keyBytes };
    MDB_val value;
    
    rc = mdb_get(txn, dbi_, &key, &value);
    if (rc != 0) {
        mdb_txn_abort(txn);
        return false;
    }
    
    *outData = static_cast<const uint8_t*>(value.mv_data);
    *outSize = value.mv_size;
    
    mdb_txn_abort(txn);
    return true;
}

bool CrustDatabase::delSectionHeader(int32_t sx, int32_t sy, int32_t sz) {
    if (!env_) return false;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, 0, &txn);
    if (rc != 0) return false;
    
    SectionHeaderKey headerKey(sx, sy, sz);
    uint8_t keyBytes[SectionHeaderKey::SIZE];
    headerKey.toBytes(keyBytes);
    
    MDB_val key = { SectionHeaderKey::SIZE, keyBytes };
    
    rc = mdb_del(txn, dbi_, &key, nullptr);
    if (rc != 0 && rc != MDB_NOTFOUND) {
        mdb_txn_abort(txn);
        return false;
    }
    
    return mdb_txn_commit(txn) == 0;
}

bool CrustDatabase::sectionHeaderExists(int32_t sx, int32_t sy, int32_t sz) {
    if (!env_) return false;
    
    MDB_txn* txn;
    int rc = mdb_txn_begin(env_, nullptr, MDB_RDONLY, &txn);
    if (rc != 0) return false;
    
    SectionHeaderKey headerKey(sx, sy, sz);
    uint8_t keyBytes[SectionHeaderKey::SIZE];
    headerKey.toBytes(keyBytes);
    
    MDB_val key = { SectionHeaderKey::SIZE, keyBytes };
    MDB_val value;
    
    rc = mdb_get(txn, dbi_, &key, &value);
    mdb_txn_abort(txn);
    
    return rc == 0;
}

bool CrustDatabase::putSectionInTxn(int32_t sx, int32_t sy, int32_t sz,
                                     const uint8_t* data, size_t size) {
    if (!currentTxn_ || txnIsReadOnly_ || !data) return false;
    
    SectionKey sectionKey(sx, sy, sz);
    uint8_t keyBytes[SectionKey::SIZE];
    sectionKey.toBytes(keyBytes);
    
    MDB_val key = { SectionKey::SIZE, keyBytes };
    MDB_val value = { size, const_cast<uint8_t*>(data) };
    
    return mdb_put(currentTxn_, dbi_, &key, &value, 0) == 0;
}

const uint8_t* CrustDatabase::getSectionInTxn(int32_t sx, int32_t sy, int32_t sz,
                                               size_t* outSize) {
    if (!currentTxn_ || !outSize) return nullptr;
    
    SectionKey sectionKey(sx, sy, sz);
    uint8_t keyBytes[SectionKey::SIZE];
    sectionKey.toBytes(keyBytes);
    
    MDB_val key = { SectionKey::SIZE, keyBytes };
    MDB_val value;
    
    if (mdb_get(currentTxn_, dbi_, &key, &value) != 0) {
        return nullptr;
    }
    
    *outSize = value.mv_size;
    return static_cast<const uint8_t*>(value.mv_data);
}

// ============================================================================
// 流式写入 API (MDB_RESERVE)
// ============================================================================

uint8_t* CrustDatabase::reserve(int32_t cx, int32_t cz, size_t size) {
    if (!env_) return nullptr;
    
    // 如果已有预留事务，先中止
    if (reserveTxn_) {
        mdb_txn_abort(reserveTxn_);
        reserveTxn_ = nullptr;
    }
    
    int rc = mdb_txn_begin(env_, nullptr, 0, &reserveTxn_);
    if (rc != 0) return nullptr;
    
    ChunkKey chunkKey(cx, cz);
    uint8_t keyBytes[ChunkKey::SIZE];
    chunkKey.toBytes(keyBytes);
    
    MDB_val key = { ChunkKey::SIZE, keyBytes };
    MDB_val value = { size, nullptr };
    
    rc = mdb_put(reserveTxn_, dbi_, &key, &value, MDB_RESERVE);
    if (rc != 0) {
        mdb_txn_abort(reserveTxn_);
        reserveTxn_ = nullptr;
        return nullptr;
    }
    
    return static_cast<uint8_t*>(value.mv_data);
}

bool CrustDatabase::commitReserve() {
    if (!reserveTxn_) return false;
    
    int rc = mdb_txn_commit(reserveTxn_);
    reserveTxn_ = nullptr;
    return rc == 0;
}

void CrustDatabase::abortReserve() {
    if (reserveTxn_) {
        mdb_txn_abort(reserveTxn_);
        reserveTxn_ = nullptr;
    }
}

// ============================================================================
// 批量操作 API
// ============================================================================

bool CrustDatabase::beginTxn(TxnType type) {
    if (!env_ || currentTxn_) return false;
    
    unsigned int flags = (type == TxnType::ReadOnly) ? MDB_RDONLY : 0;
    txnIsReadOnly_ = (type == TxnType::ReadOnly);
    
    return mdb_txn_begin(env_, nullptr, flags, &currentTxn_) == 0;
}

bool CrustDatabase::commitTxn() {
    if (!currentTxn_) return false;
    
    int rc = mdb_txn_commit(currentTxn_);
    currentTxn_ = nullptr;
    return rc == 0;
}

void CrustDatabase::abortTxn() {
    if (currentTxn_) {
        mdb_txn_abort(currentTxn_);
        currentTxn_ = nullptr;
    }
}

bool CrustDatabase::putInTxn(int32_t cx, int32_t cz, const std::vector<uint8_t>& data) {
    if (!currentTxn_ || txnIsReadOnly_) return false;
    
    ChunkKey chunkKey(cx, cz);
    uint8_t keyBytes[ChunkKey::SIZE];
    chunkKey.toBytes(keyBytes);
    
    MDB_val key = { ChunkKey::SIZE, keyBytes };
    MDB_val value = { data.size(), const_cast<uint8_t*>(data.data()) };
    
    return mdb_put(currentTxn_, dbi_, &key, &value, 0) == 0;
}

uint8_t* CrustDatabase::reserveInTxn(int32_t cx, int32_t cz, size_t size) {
    if (!currentTxn_ || txnIsReadOnly_) return nullptr;
    
    ChunkKey chunkKey(cx, cz);
    uint8_t keyBytes[ChunkKey::SIZE];
    chunkKey.toBytes(keyBytes);
    
    MDB_val key = { ChunkKey::SIZE, keyBytes };
    MDB_val value = { size, nullptr };
    
    if (mdb_put(currentTxn_, dbi_, &key, &value, MDB_RESERVE) != 0) {
        return nullptr;
    }
    
    return static_cast<uint8_t*>(value.mv_data);
}

const uint8_t* CrustDatabase::getInTxn(int32_t cx, int32_t cz, size_t* outSize) {
    if (!currentTxn_) return nullptr;
    
    ChunkKey chunkKey(cx, cz);
    uint8_t keyBytes[ChunkKey::SIZE];
    chunkKey.toBytes(keyBytes);
    
    MDB_val key = { ChunkKey::SIZE, keyBytes };
    MDB_val value;
    
    if (mdb_get(currentTxn_, dbi_, &key, &value) != 0) {
        return nullptr;
    }
    
    if (outSize) *outSize = value.mv_size;
    return static_cast<const uint8_t*>(value.mv_data);
}

void CrustDatabase::forEach(std::function<bool(int32_t, int32_t, 
                                                const uint8_t*, size_t)> callback) {
    if (!env_) return;
    
    MDB_txn* txn;
    if (mdb_txn_begin(env_, nullptr, MDB_RDONLY, &txn) != 0) return;
    
    MDB_cursor* cursor;
    if (mdb_cursor_open(txn, dbi_, &cursor) != 0) {
        mdb_txn_abort(txn);
        return;
    }
    
    MDB_val key, value;
    int rc = mdb_cursor_get(cursor, &key, &value, MDB_FIRST);
    
    while (rc == 0) {
        if (key.mv_size == ChunkKey::SIZE) {
            ChunkKey chunkKey = ChunkKey::fromBytes(
                static_cast<const uint8_t*>(key.mv_data));
            
            bool continueIter = callback(
                chunkKey.x, chunkKey.z,
                static_cast<const uint8_t*>(value.mv_data),
                value.mv_size
            );
            
            if (!continueIter) break;
        }
        
        rc = mdb_cursor_get(cursor, &key, &value, MDB_NEXT);
    }
    
    mdb_cursor_close(cursor);
    mdb_txn_abort(txn);
}

void CrustDatabase::forEachChunkMeta(std::function<bool(int32_t, int32_t)> callback) {
    if (!env_) return;
    
    MDB_txn* txn;
    if (mdb_txn_begin(env_, nullptr, MDB_RDONLY, &txn) != 0) return;
    
    MDB_cursor* cursor;
    if (mdb_cursor_open(txn, dbi_, &cursor) != 0) {
        mdb_txn_abort(txn);
        return;
    }
    
    MDB_val key, value;
    int rc = mdb_cursor_get(cursor, &key, &value, MDB_FIRST);
    
    while (rc == 0) {
        // ChunkMetaKey 是 9 字节，前缀是 'M'
        if (key.mv_size == ChunkMetaKey::SIZE) {
            ChunkMetaKey metaKey = ChunkMetaKey::fromBytes(
                static_cast<const uint8_t*>(key.mv_data));
            
            bool continueIter = callback(metaKey.x, metaKey.z);
            
            if (!continueIter) break;
        }
        
        rc = mdb_cursor_get(cursor, &key, &value, MDB_NEXT);
    }
    
    mdb_cursor_close(cursor);
    mdb_txn_abort(txn);
}

// ============================================================================
// 统计信息
// ============================================================================

CrustDatabase::Stats CrustDatabase::getStats() {
    Stats stats = {};
    if (!env_) return stats;
    
    MDB_txn* txn;
    if (mdb_txn_begin(env_, nullptr, MDB_RDONLY, &txn) != 0) return stats;
    
    MDB_stat mdbStats;
    if (mdb_stat(txn, dbi_, &mdbStats) == 0) {
        stats.pageSize = mdbStats.ms_psize;
        stats.entries = mdbStats.ms_entries;
        stats.branchPages = mdbStats.ms_branch_pages;
        stats.leafPages = mdbStats.ms_leaf_pages;
        stats.overflowPages = mdbStats.ms_overflow_pages;
    }
    
    mdb_txn_abort(txn);
    return stats;
}

bool CrustDatabase::sync(bool force) {
    if (!env_) return false;
    return mdb_env_sync(env_, force ? 1 : 0) == 0;
}

} // namespace io
} // namespace crust
