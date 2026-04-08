/**
 * MapSelection.h - 地图选择和右键菜单接口
 *
 * 定义选择状态 + 右键菜单项 + 处理器接口
 */

#ifndef CRUST_GUI_MAP_SELECTION_H
#define CRUST_GUI_MAP_SELECTION_H

#include <cstdint>
#include <string>
#include <vector>
#include <functional>

namespace crust {
namespace gui {

/**
 * 区块选择范围
 */
struct ChunkSelection {
    int32_t minCx = 0, minCz = 0;
    int32_t maxCx = 0, maxCz = 0;
    bool active = false;

    int32_t width() const { return maxCx - minCx + 1; }
    int32_t height() const { return maxCz - minCz + 1; }
    int32_t count() const { return width() * height(); }
};

/**
 * 右键菜单项
 */
struct ContextMenuItem {
    enum Type { Button, Info, Separator };

    Type type = Info;
    std::string label;
    std::function<void()> action;  // 仅 Button 类型使用

    static ContextMenuItem makeButton(const std::string& label,
                                       std::function<void()> action) {
        return { Button, label, std::move(action) };
    }

    static ContextMenuItem makeInfo(const std::string& label) {
        return { Info, label, nullptr };
    }

    static ContextMenuItem makeSeparator() {
        return { Separator, "", nullptr };
    }
};

/**
 * IMapSelectionHandler - 地图选择事件处理器
 *
 * 由后端 Setup 实现，MapPlugin 调用
 */
class IMapSelectionHandler {
public:
    virtual ~IMapSelectionHandler() = default;

    /** 选择范围变化时调用 */
    virtual void onSelectionChanged(const ChunkSelection& sel) { (void)sel; }

    /** 获取右键菜单项 (基于当前选择) */
    virtual std::vector<ContextMenuItem> getContextMenuItems(
        const ChunkSelection& sel) = 0;
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_MAP_SELECTION_H
