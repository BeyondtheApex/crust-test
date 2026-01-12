/**
 * BlockStateRegistry 实现 (共享内存版)
 */

#include "BlockStateRegistry.h"
#include <cstring>
#include <chrono>
#include <cstdio>

namespace crust {

// ============================================================================
// 辅助函数：生成带 PID 的共享内存名称
// ============================================================================
static std::string makeBlockRegistryName() {
#ifdef _WIN32
    DWORD pid = GetCurrentProcessId();
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "Local\\crust_block_registry_%u", 
             static_cast<unsigned>(pid));
#else
    pid_t pid = getpid();
    char buffer[128];
    snprintf(buffer, sizeof(buffer), "/crust_block_registry_%d", 
             static_cast<int>(pid));
#endif
    return std::string(buffer);
}

// Minecraft MapColor 调色盘 (64 种颜色, RGBA 格式)
// 来源: net.minecraft.world.level.material.MapColor
static const uint32_t DEFAULT_MAP_COLORS[MAP_COLOR_PALETTE_SIZE] = {
    0x00000000,  //  0: NONE (透明)
    0xFF7FB238,  //  1: GRASS (草地绿)
    0xFFF7E9A3,  //  2: SAND (沙子黄)
    0xFFC7C7C7,  //  3: WOOL (羊毛白/灰)
    0xFFFF0000,  //  4: FIRE (火焰红)
    0xFFA0A0FF,  //  5: ICE (冰蓝)
    0xFFA7A7A7,  //  6: METAL (金属灰)
    0xFF007C00,  //  7: PLANT (植物深绿)
    0xFFFFFFFF,  //  8: SNOW (雪白)
    0xFFA4A8B8,  //  9: CLAY (粘土灰)
    0xFF976D4D,  // 10: DIRT (泥土棕)
    0xFF707070,  // 11: STONE (石头灰)
    0xFF4040FF,  // 12: WATER (水蓝)
    0xFF8F7748,  // 13: WOOD (木头棕)
    0xFFFFFCF5,  // 14: QUARTZ (石英白)
    0xFFD87F33,  // 15: COLOR_ORANGE (橙)
    0xFFB24CD8,  // 16: COLOR_MAGENTA (品红)
    0xFF6699D8,  // 17: COLOR_LIGHT_BLUE (淡蓝)
    0xFFE5E533,  // 18: COLOR_YELLOW (黄)
    0xFF7FCC19,  // 19: COLOR_LIGHT_GREEN (淡绿)
    0xFFF27FA5,  // 20: COLOR_PINK (粉)
    0xFF4C4C4C,  // 21: COLOR_GRAY (灰)
    0xFF999999,  // 22: COLOR_LIGHT_GRAY (淡灰)
    0xFF4C7F99,  // 23: COLOR_CYAN (青)
    0xFF7F3FB2,  // 24: COLOR_PURPLE (紫)
    0xFF334CB2,  // 25: COLOR_BLUE (蓝)
    0xFF664C33,  // 26: COLOR_BROWN (棕)
    0xFF667F33,  // 27: COLOR_GREEN (绿)
    0xFF993333,  // 28: COLOR_RED (红)
    0xFF191919,  // 29: COLOR_BLACK (黑)
    0xFFFAEE4D,  // 30: GOLD (金)
    0xFF5CDBD5,  // 31: DIAMOND (钻石蓝)
    0xFF4A80FF,  // 32: LAPIS (青金石蓝)
    0xFF00D93A,  // 33: EMERALD (绿宝石绿)
    0xFF815631,  // 34: PODZOL (灰化土)
    0xFFD1B1A1,  // 35: NETHER (下界粉)
    0xFF9F5224,  // 36: TERRACOTTA_WHITE (陶瓦白)
    0xFF95576C,  // 37: TERRACOTTA_ORANGE
    0xFF706C8A,  // 38: TERRACOTTA_MAGENTA
    0xFF565B6E,  // 39: TERRACOTTA_LIGHT_BLUE
    0xFFB79500,  // 40: TERRACOTTA_YELLOW
    0xFF677535,  // 41: TERRACOTTA_LIGHT_GREEN
    0xFFA04D4E,  // 42: TERRACOTTA_PINK
    0xFF392923,  // 43: TERRACOTTA_GRAY
    0xFF876B62,  // 44: TERRACOTTA_LIGHT_GRAY
    0xFF575C5C,  // 45: TERRACOTTA_CYAN
    0xFF7A4958,  // 46: TERRACOTTA_PURPLE
    0xFF4C3E5C,  // 47: TERRACOTTA_BLUE
    0xFF4C3223,  // 48: TERRACOTTA_BROWN
    0xFF4C522A,  // 49: TERRACOTTA_GREEN
    0xFF8E3C2E,  // 50: TERRACOTTA_RED
    0xFF251610,  // 51: TERRACOTTA_BLACK
    0xFFBD3031,  // 52: CRIMSON_NYLIUM (绯红菌岩)
    0xFF943F61,  // 53: CRIMSON_STEM
    0xFF5C191D,  // 54: CRIMSON_HYPHAE
    0xFF167E86,  // 55: WARPED_NYLIUM (诡异菌岩)
    0xFF3A8E8C,  // 56: WARPED_STEM
    0xFF562C3E,  // 57: WARPED_HYPHAE
    0xFF14B485,  // 58: WARPED_WART_BLOCK
    0xFF646464,  // 59: DEEPSLATE (深板岩)
    0xFFD8AF93,  // 60: RAW_IRON (粗铁)
    0xFF7FA796,  // 61: GLOW_LICHEN (发光地衣)
    0x00000000,  // 62: (reserved)
    0x00000000,  // 63: (reserved)
};

BlockStateRegistry::BlockStateRegistry() {
    // 延迟初始化 - 在 initialize() 中创建共享内存
}

BlockStateRegistry::~BlockStateRegistry() {
    shutdown();
}

BlockStateRegistry& BlockStateRegistry::instance() {
    static BlockStateRegistry inst;
    return inst;
}

void BlockStateRegistry::initialize(int maxStateId) {
    if (data_) return;  // 已初始化
    
    // 生成带 PID 的共享内存名称
    shmName_ = makeBlockRegistryName();
    
    const size_t shmSize = sizeof(SharedBlockRegistry);
    
#ifdef _WIN32
    // Windows: CreateFileMapping
    hMapFile_ = CreateFileMappingA(
        INVALID_HANDLE_VALUE,
        nullptr,
        PAGE_READWRITE,
        0,
        static_cast<DWORD>(shmSize),
        shmName_.c_str()
    );
    
    if (!hMapFile_) return;
    
    data_ = static_cast<SharedBlockRegistry*>(
        MapViewOfFile(hMapFile_, FILE_MAP_ALL_ACCESS, 0, 0, shmSize)
    );
#else
    // Unix: shm_open
    shmFd_ = shm_open(shmName_.c_str(), O_CREAT | O_RDWR, 0666);
    if (shmFd_ < 0) return;
    
    if (ftruncate(shmFd_, shmSize) < 0) {
        close(shmFd_);
        shmFd_ = -1;
        return;
    }
    
    data_ = static_cast<SharedBlockRegistry*>(
        mmap(nullptr, shmSize, PROT_READ | PROT_WRITE, MAP_SHARED, shmFd_, 0)
    );
    if (data_ == MAP_FAILED) {
        data_ = nullptr;
        close(shmFd_);
        shmFd_ = -1;
        return;
    }
#endif

    if (!data_) return;
    
    // 初始化头部
    std::memset(data_, 0, shmSize);
    data_->header.magic = BLOCK_REGISTRY_MAGIC;
    data_->header.version = BLOCK_REGISTRY_VERSION;
    data_->header.maxStateId = static_cast<uint32_t>(maxStateId);
    data_->header.paletteVersion = 1;
    data_->header.timestamp = static_cast<uint64_t>(
        std::chrono::system_clock::now().time_since_epoch().count()
    );
    
    // 初始化所有状态为默认值 (不发光、完全不透明)
    for (size_t i = 0; i < MAX_BLOCK_STATES; i++) {
        data_->states[i].flags = 0;
        data_->states[i].lightInfo = 0x0F;  // emission=0, opacity=15
        data_->states[i].faceOcclusion = FACE_ALL;
        data_->states[i].mapColorId = 0;
    }
    
    // 空气 (ID=0) 特殊处理
    data_->states[0].flags = static_cast<uint8_t>(BlockFlags::IsEmpty);
    data_->states[0].lightInfo = 0x00;  // emission=0, opacity=0
    data_->states[0].faceOcclusion = FACE_NONE;
    
    // 初始化调色盘
    std::memcpy(data_->colorPalette, DEFAULT_MAP_COLORS, sizeof(DEFAULT_MAP_COLORS));
}

void BlockStateRegistry::shutdown() {
    if (!data_) return;
    
#ifdef _WIN32
    UnmapViewOfFile(data_);
    CloseHandle(hMapFile_);
    hMapFile_ = nullptr;
#else
    munmap(data_, sizeof(SharedBlockRegistry));
    close(shmFd_);
    if (!shmName_.empty()) {
        shm_unlink(shmName_.c_str());
    }
    shmFd_ = -1;
#endif
    
    data_ = nullptr;
    shmName_.clear();
}

} // namespace crust
