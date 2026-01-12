/**
 * ISectionMarkProvider.h - Section 标记数据提供者接口
 * 
 * 抽象接口，允许不同来源提供标记数据：
 * - SharedMemoryMarkProvider: 从共享内存 SharedDirtyTracker 读取
 * - IpcMarkProvider: 通过 IPC 查询
 * - DebugMarkProvider: 测试/调试用
 */

#ifndef CRUST_GUI_ISECTION_MARK_PROVIDER_H
#define CRUST_GUI_ISECTION_MARK_PROVIDER_H

#include <imgui.h>
#include <string>
#include <vector>
#include <cstdint>

namespace crust {
namespace gui {

/**
 * 标记类型定义
 */
struct MarkTypeDefinition {
    int id;                 // 唯一 ID
    std::string name;       // 类型名称 (如 "Unsaved")
    std::string symbol;     // 显示符号 (如 "*", "●", "▲")
    ImVec4 color;           // RGBA 颜色
    bool enabled;           // 是否默认启用
    
    MarkTypeDefinition(int id_, const char* name_, const char* symbol_, 
                       ImVec4 color_, bool enabled_ = true)
        : id(id_), name(name_), symbol(symbol_), color(color_), enabled(enabled_) {}
};

/**
 * ISectionMarkProvider - Section 标记数据提供者接口
 */
class ISectionMarkProvider {
public:
    virtual ~ISectionMarkProvider() = default;
    
    /**
     * 获取所有标记类型定义
     * @return 标记类型列表 (按 id 排序)
     */
    virtual const std::vector<MarkTypeDefinition>& getMarkTypes() const = 0;
    
    /**
     * 获取 Section 的标记掩码
     * @param sx Section X (与 Chunk X 相同)
     * @param sy Section Y (-8 到 23)
     * @param sz Section Z (与 Chunk Z 相同)
     * @return 位掩码，bit i 对应 markTypes[i]
     */
    virtual uint64_t getSectionMarks(int sx, int sy, int sz) const = 0;
    
    /**
     * 批量查询多个 Section (可选优化)
     * @param coords 坐标数组 [sx0, sy0, sz0, sx1, sy1, sz1, ...]
     * @param outMarks 输出标记掩码数组
     * @param count Section 数量
     */
    virtual void getSectionMarksBulk(const int32_t* coords, 
                                      uint64_t* outMarks, 
                                      int count) const {
        for (int i = 0; i < count; ++i) {
            outMarks[i] = getSectionMarks(coords[i*3], coords[i*3+1], coords[i*3+2]);
        }
    }
    
    /**
     * 检查提供者是否可用
     */
    virtual bool isAvailable() const { return true; }
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_ISECTION_MARK_PROVIDER_H
