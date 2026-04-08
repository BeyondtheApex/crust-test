/**
 * IWelcomePanel.h - 欢迎页面面板接口
 *
 * 每个后端提供自己的欢迎面板，在启动时渲染
 * 返回 IBackendSetup 表示用户选择了该后端
 */

#ifndef CRUST_GUI_IWELCOME_PANEL_H
#define CRUST_GUI_IWELCOME_PANEL_H

#include <crust/gui/IBackendSetup.h>
#include <memory>

namespace crust {
namespace gui {

class IWelcomePanel {
public:
    virtual ~IWelcomePanel() = default;

    /// 面板名称 (用于 UI 标题)
    virtual const char* getName() const = 0;

    /// 渲染面板内容
    /// @return 如果用户选择了该后端，返回新创建的 IBackendSetup; 否则 nullptr
    virtual std::unique_ptr<IBackendSetup> render() = 0;
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_IWELCOME_PANEL_H
