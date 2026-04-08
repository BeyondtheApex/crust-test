/**
 * SharedMemoryWelcome.h - 共享内存后端欢迎面板
 */

#ifndef CRUST_GUI_SHARED_MEMORY_WELCOME_H
#define CRUST_GUI_SHARED_MEMORY_WELCOME_H

#include <crust/gui/IWelcomePanel.h>
#include "SharedMemorySetup.h"
#include <imgui.h>

namespace crust {
namespace gui {

class SharedMemoryWelcome : public IWelcomePanel {
public:
    const char* getName() const override { return "Shared Memory"; }

    std::unique_ptr<IBackendSetup> render() override {
        ImGui::TextDisabled("Game Debug");
        ImGui::Spacing();

        float w = ImGui::GetContentRegionAvail().x;
        if (ImGui::Button("Connect to Running Game", ImVec2(w, 36))) {
            return std::make_unique<SharedMemorySetup>();
        }
        ImGui::TextDisabled("  Attach to shared memory of a running Minecraft instance");

        return nullptr;
    }
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_SHARED_MEMORY_WELCOME_H
