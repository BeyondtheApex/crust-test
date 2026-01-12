/**
 * Crust GUI - 主入口 (Modernized)
 */

#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include <imgui_internal.h> // 需要引用 internal 来使用部分高级布局功能

#include "core/PluginManager.h"
#include "backends/shared_memory/SharedMemoryBackend.h"
#include "plugins/shared_memory/AsyncIpcService.h"
#include "plugins/shared_memory/MemoryStatsPlugin.h"
#include "plugins/shared_memory/InstanceListPlugin.h"
#include "plugins/shared_memory/IpcDiagnosticsPlugin.h"
#include "plugins/common/MapPlugin.h"
#include <crust/gui/map/SharedMemoryMarkProvider.h>
#include "embedded_font.h"  // 嵌入的 Cubic_11 字体

#include <iostream>
#include <chrono>
#include <cstring>  // for memcpy

using namespace crust::gui;

// 全局状态
static PluginManager* g_pluginManager = nullptr;
static std::unique_ptr<SharedMemoryBackend> g_backend;
static std::unique_ptr<AsyncIpcService> g_asyncIpcService;
static std::unique_ptr<SharedMemoryMarkProvider> g_markProvider;

// GLFW 错误回调
static void glfwErrorCallback(int error, const char* description) {
    std::cerr << "GLFW Error " << error << ": " << description << std::endl;
}

// 初始化 ImGui 样式 (现代化扁平风)
static void setupImGuiStyle() {
    ImGuiStyle& style = ImGui::GetStyle();
    
    // 基础颜色 - 深色扁平
    ImVec4* colors = style.Colors;
    colors[ImGuiCol_Text]                   = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    colors[ImGuiCol_WindowBg]               = ImVec4(0.10f, 0.10f, 0.10f, 1.00f); // 纯黑灰背景
    colors[ImGuiCol_ChildBg]                = ImVec4(0.10f, 0.10f, 0.10f, 1.00f);
    colors[ImGuiCol_PopupBg]                = ImVec4(0.15f, 0.15f, 0.15f, 0.98f);
    colors[ImGuiCol_Border]                 = ImVec4(0.00f, 0.00f, 0.00f, 0.00f); // 去掉边框
    colors[ImGuiCol_FrameBg]                = ImVec4(0.20f, 0.20f, 0.22f, 1.00f);
    colors[ImGuiCol_FrameBgHovered]         = ImVec4(0.25f, 0.25f, 0.27f, 1.00f);
    colors[ImGuiCol_FrameBgActive]          = ImVec4(0.30f, 0.30f, 0.32f, 1.00f);
    colors[ImGuiCol_TitleBg]                = ImVec4(0.10f, 0.10f, 0.10f, 1.00f); // 标题栏与背景同色
    colors[ImGuiCol_TitleBgActive]          = ImVec4(0.10f, 0.10f, 0.10f, 1.00f);
    colors[ImGuiCol_MenuBarBg]              = ImVec4(0.10f, 0.10f, 0.10f, 1.00f); // 菜单栏与背景同色
    colors[ImGuiCol_Header]                 = ImVec4(0.26f, 0.59f, 0.98f, 0.31f); // 强调色
    colors[ImGuiCol_HeaderHovered]          = ImVec4(0.26f, 0.59f, 0.98f, 0.80f);
    colors[ImGuiCol_HeaderActive]           = ImVec4(0.26f, 0.59f, 0.98f, 1.00f);
    colors[ImGuiCol_Tab]                    = ImVec4(0.10f, 0.10f, 0.10f, 1.00f);
    colors[ImGuiCol_TabHovered]             = ImVec4(0.26f, 0.59f, 0.98f, 0.80f);
    colors[ImGuiCol_TabActive]              = ImVec4(0.20f, 0.20f, 0.22f, 1.00f);
    colors[ImGuiCol_TabUnfocused]           = ImVec4(0.10f, 0.10f, 0.10f, 1.00f);
    colors[ImGuiCol_TabUnfocusedActive]     = ImVec4(0.15f, 0.15f, 0.15f, 1.00f);
    colors[ImGuiCol_Button]                 = ImVec4(0.20f, 0.20f, 0.22f, 1.00f);
    colors[ImGuiCol_ButtonHovered]          = ImVec4(0.25f, 0.25f, 0.27f, 1.00f);
    colors[ImGuiCol_ButtonActive]           = ImVec4(0.30f, 0.30f, 0.32f, 1.00f);

    // 几何属性
    style.WindowRounding    = 6.0f;
    style.ChildRounding     = 6.0f;
    style.FrameRounding     = 4.0f;
    style.PopupRounding     = 4.0f;
    style.GrabRounding      = 4.0f;
    style.TabRounding       = 6.0f;
    
    style.WindowBorderSize  = 0.0f; // 关键：去边框
    style.FrameBorderSize   = 0.0f;
    
    style.WindowPadding     = ImVec2(10, 10);
    style.FramePadding      = ImVec2(5, 5);
    style.ItemSpacing       = ImVec2(8, 6);
}

// 边缘缩放区域大小
static const int RESIZE_BORDER_SIZE = 6;

// 处理无边框窗口的边缘缩放
static void handleWindowResize(GLFWwindow* window) {
    static bool isResizing = false;
    static bool resizeLeft = false, resizeRight = false, resizeTop = false, resizeBottom = false;
    static int startWinX, startWinY, startWinW, startWinH;
    static double startMouseScreenX, startMouseScreenY;
    
    int winW, winH;
    glfwGetWindowSize(window, &winW, &winH);
    
    double localMx, localMy;
    glfwGetCursorPos(window, &localMx, &localMy);
    
    // 获取窗口在屏幕上的位置
    int winX, winY;
    glfwGetWindowPos(window, &winX, &winY);
    
    // 计算鼠标屏幕坐标
    double screenMx = winX + localMx;
    double screenMy = winY + localMy;
    
    // 判断鼠标在哪个边缘（使用局部坐标）
    bool onLeft   = localMx >= 0 && localMx < RESIZE_BORDER_SIZE;
    bool onRight  = localMx > winW - RESIZE_BORDER_SIZE && localMx <= winW;
    bool onTop    = localMy >= 0 && localMy < RESIZE_BORDER_SIZE;
    bool onBottom = localMy > winH - RESIZE_BORDER_SIZE && localMy <= winH;
    
    // 只在窗口内判断
    bool inWindow = localMx >= 0 && localMx <= winW && localMy >= 0 && localMy <= winH;
    bool onBorder = inWindow && (onLeft || onRight || onTop || onBottom);
    
    // 使用 ImGui 的光标系统
    if (!isResizing && onBorder) {
        if ((onLeft && onTop) || (onRight && onBottom)) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
        } else if ((onRight && onTop) || (onLeft && onBottom)) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNESW);
        } else if (onLeft || onRight) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        } else if (onTop || onBottom) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        }
    }
    
    // 处理拖拽缩放
    bool mouseDown = glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
    
    if (mouseDown && !isResizing && onBorder) {
        // 开始缩放
        isResizing = true;
        resizeLeft = onLeft;
        resizeRight = onRight;
        resizeTop = onTop;
        resizeBottom = onBottom;
        startWinX = winX;
        startWinY = winY;
        startWinW = winW;
        startWinH = winH;
        startMouseScreenX = screenMx;
        startMouseScreenY = screenMy;
    }
    
    if (!mouseDown) {
        isResizing = false;
    }
    
    if (isResizing) {
        // 用屏幕坐标计算增量
        double dx = screenMx - startMouseScreenX;
        double dy = screenMy - startMouseScreenY;
        
        int newX = startWinX;
        int newY = startWinY;
        int newW = startWinW;
        int newH = startWinH;
        
        const int MIN_W = 400;
        const int MIN_H = 300;
        
        if (resizeRight) {
            newW = (std::max)(MIN_W, startWinW + static_cast<int>(dx));
        }
        if (resizeBottom) {
            newH = (std::max)(MIN_H, startWinH + static_cast<int>(dy));
        }
        if (resizeLeft) {
            int dw = static_cast<int>(dx);
            if (startWinW - dw < MIN_W) {
                dw = startWinW - MIN_W;
            }
            newX = startWinX + dw;
            newW = startWinW - dw;
        }
        if (resizeTop) {
            int dh = static_cast<int>(dy);
            if (startWinH - dh < MIN_H) {
                dh = startWinH - MIN_H;
            }
            newY = startWinY + dh;
            newH = startWinH - dh;
        }
        
        glfwSetWindowPos(window, newX, newY);
        glfwSetWindowSize(window, newW, newH);
    }
}

// 渲染主菜单栏 (兼职自定义标题栏)
static void renderMainMenuBar(GLFWwindow* window) {
    // 增加一点高度，让它更像标题栏
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 10.0f)); 
    
    if (ImGui::BeginMainMenuBar()) {
        
        // --- 1. 标题区域 ---
        ImGui::TextDisabled("CRUST DEBUG"); // 显示应用名
        ImGui::SameLine();
        ImGui::Separator(); // 竖线分隔
        ImGui::SameLine();

        // --- 2. 菜单区域 ---
        if (ImGui::BeginMenu("File")) {
            if (ImGui::MenuItem("Connect...", "Ctrl+C")) { /*...*/ }
            ImGui::Separator();
            if (ImGui::MenuItem("Exit", "Alt+F4")) {
                glfwSetWindowShouldClose(window, GLFW_TRUE);
            }
            ImGui::EndMenu();
        }
        
        if (ImGui::BeginMenu("View")) {
            g_pluginManager->renderViewMenu();
            ImGui::EndMenu();
        }
        
        if (ImGui::BeginMenu("Plugins")) {
            if (ImGui::MenuItem("Reload All")) { /*...*/ }
            ImGui::Separator();
            if (ImGui::MenuItem("Plugin Manager...")) { /*...*/ }
            ImGui::EndMenu();
        }
        
        if (ImGui::BeginMenu("Help")) {
            if (ImGui::MenuItem("About")) { /*...*/ }
            ImGui::EndMenu();
        }

        // --- 3. 窗口拖拽逻辑 ---
        // 如果鼠标在菜单栏上，且没有悬停在任何具体菜单项上，且按住了左键
        if (ImGui::IsWindowHovered() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
            // 获取拖拽增量
            ImVec2 delta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
            if (delta.x != 0 || delta.y != 0) {
                int x, y;
                glfwGetWindowPos(window, &x, &y);
                glfwSetWindowPos(window, x + (int)delta.x, y + (int)delta.y);
                // 重置增量，防止累积
                ImGui::ResetMouseDragDelta(ImGuiMouseButton_Left);
            }
        }

        // --- 4. 右侧区域 (状态 + 最小化/关闭) ---
        float buttonWidth = 45.0f; // 按钮稍微宽一点，方便点击
        float statusWidth = 120.0f;
        float rightAreaWidth = statusWidth + buttonWidth * 2;
        
        // 把光标移到右边
        ImGui::SameLine(ImGui::GetWindowWidth() - rightAreaWidth);

        // 共享内存状态
        if (g_backend && g_backend->isConnected()) {
            ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "Game Active");
        } else {
            ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f), "No Game");
        }

        ImGui::SameLine();
        ImGui::Separator();
        ImGui::SameLine();

        // 透明按钮样式 - 无背景，只在悬浮时改变文字颜色
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));           // 透明背景
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0, 0, 0, 0));    // 悬浮也透明
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0, 0, 0, 0));     // 按下也透明

        // 最小化按钮 - 悬浮时变亮
        ImVec2 minBtnPos = ImGui::GetCursorScreenPos();
        ImVec2 minBtnSize = ImVec2(buttonWidth, ImGui::GetFrameHeight());
        bool minHovered = ImGui::IsMouseHoveringRect(minBtnPos, 
            ImVec2(minBtnPos.x + minBtnSize.x, minBtnPos.y + minBtnSize.y));
        ImVec4 minColor = minHovered ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f) : ImVec4(0.7f, 0.7f, 0.7f, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, minColor);
        if (ImGui::Button("-", minBtnSize)) {
            glfwIconifyWindow(window);
        }
        ImGui::PopStyleColor();  // Text

        // 关闭按钮 - 悬浮时变红
        ImGui::SameLine();
        ImVec2 closeBtnPos = ImGui::GetCursorScreenPos();
        ImVec2 closeBtnSize = ImVec2(buttonWidth, ImGui::GetFrameHeight());
        bool closeHovered = ImGui::IsMouseHoveringRect(closeBtnPos, 
            ImVec2(closeBtnPos.x + closeBtnSize.x, closeBtnPos.y + closeBtnSize.y));
        ImVec4 closeColor = closeHovered ? ImVec4(1.0f, 0.3f, 0.3f, 1.0f) : ImVec4(0.7f, 0.7f, 0.7f, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, closeColor);
        if (ImGui::Button("X", closeBtnSize)) {
            glfwSetWindowShouldClose(window, GLFW_TRUE);
        }
        ImGui::PopStyleColor();  // Text
        
        ImGui::PopStyleColor(3);  // Button, ButtonHovered, ButtonActive
        
        ImGui::EndMainMenuBar();
    }
    ImGui::PopStyleVar();
}

// 设置 DockSpace
static void setupDockSpace(GLFWwindow* window) {
    ImGuiDockNodeFlags dockspace_flags = ImGuiDockNodeFlags_None;
    
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::SetNextWindowViewport(viewport->ID);
    
    // 关键：NoDocking, NoTitleBar, NoBackground 确保它是透明的容器
    ImGuiWindowFlags window_flags = 
        ImGuiWindowFlags_NoDocking | 
        ImGuiWindowFlags_NoTitleBar | 
        ImGuiWindowFlags_NoCollapse | 
        ImGuiWindowFlags_NoResize | 
        ImGuiWindowFlags_NoMove | 
        ImGuiWindowFlags_NoBringToFrontOnFocus | 
        ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_NoBackground; // 完全透明，显示后面的清除色（如果需要）或者被子窗口盖住
    
    // 去掉 Padding，让 DockSpace 填满
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    
    ImGui::Begin("DockSpace", nullptr, window_flags);
    ImGui::PopStyleVar(3);
    
    ImGuiID dockspace_id = ImGui::GetID("MainDockSpace");
    ImGui::DockSpace(dockspace_id, ImVec2(0.0f, 0.0f), dockspace_flags);
    
    // 在 DockSpace 之后渲染菜单栏
    renderMainMenuBar(window);
    
    ImGui::End();
}

int main(int argc, char** argv) {
    glfwSetErrorCallback(glfwErrorCallback);
    
    if (!glfwInit()) {
        std::cerr << "Failed to initialize GLFW" << std::endl;
        return 1;
    }
    
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    
    // 【修改点 1】去掉系统边框
    glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
    
    GLFWwindow* window = glfwCreateWindow(1600, 900, "Crust Debug Tool", nullptr, nullptr);
    if (!window) {
        std::cerr << "Failed to create GLFW window" << std::endl;
        glfwTerminate();
        return 1;
    }
    
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);
    
    if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)) {
        std::cerr << "Failed to initialize GLAD" << std::endl;
        glfwTerminate();
        return 1;
    }
    
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable; 
    io.Fonts->Clear();  // 清除默认字体
    // 加载嵌入的自定义字体 (Cubic_11)
    // 中文 glyph 范围
    static const ImWchar glyphRanges[] = {
        0x0020, 0x00FF, // 基本拉丁
        0x2000, 0x206F, // 通用标点
        0x3000, 0x303F, // CJK 符号和标点
        0x3040, 0x309F, // 平假名
        0x30A0, 0x30FF, // 片假名
        0x4E00, 0x9FFF, // CJK 统一汉字
        0xFF00, 0xFFEF, // 全角字符
        0x2500, 0x2600, // 包含 ● ■ ▲ ▼ 等
        0,
    };
    
    // ImGui 需要可修改的内存，所以复制嵌入的字体数据
    // 使用 ImGui 的内存分配器，让 ImGui 管理这块内存
    void* fontDataCopy = IM_ALLOC(crust::gui::cubic11_size);
    memcpy(fontDataCopy, crust::gui::cubic11_data, crust::gui::cubic11_size);
    
    ImFontConfig fontConfig;
    fontConfig.FontDataOwnedByAtlas = true;  // 让 ImGui 管理复制的内存
    
    ImFont* customFont = io.Fonts->AddFontFromMemoryTTF(
        fontDataCopy,
        static_cast<int>(crust::gui::cubic11_size),
        14.0f,
        &fontConfig,
        glyphRanges
    );
    
    if (customFont) {
        std::cout << "Loaded embedded font: Cubic_11 (" << crust::gui::cubic11_size << " bytes)" << std::endl;
    } else {
        std::cout << "Failed to load embedded font, using default" << std::endl;
        io.Fonts->AddFontDefault();
    }
    
    setupImGuiStyle();
    
    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init("#version 330");
    
    // (初始化后端和插件逻辑保持不变...)
    g_backend = std::make_unique<SharedMemoryBackend>();
    g_asyncIpcService = std::make_unique<AsyncIpcService>(g_backend.get());
    static PluginManager pluginManager;
    g_pluginManager = &pluginManager;
    
    auto instancePlugin = new InstanceListPlugin(g_backend.get());
    g_pluginManager->registerPlugin(instancePlugin);
    auto memoryPlugin = new MemoryStatsPlugin(g_backend.get());
    memoryPlugin->setAsyncIpcService(g_asyncIpcService.get());
    g_pluginManager->registerPlugin(memoryPlugin);
    auto mapPlugin = new MapPlugin(g_backend.get());
    mapPlugin->setAsyncIpcService(g_asyncIpcService.get());
    g_pluginManager->registerPlugin(mapPlugin);
    auto ipcDiagPlugin = new IpcDiagnosticsPlugin(g_backend.get());
    g_pluginManager->registerPlugin(ipcDiagPlugin);
    g_pluginManager->initializeAll(g_backend.get());
    g_backend->connect();
    
    // 创建并设置 MarkProvider (在 connect 之后，DirtyTracker 才被初始化)
    g_markProvider = std::make_unique<SharedMemoryMarkProvider>();
    g_markProvider->setTracker(&g_backend->getDirtyTracker());
    mapPlugin->setMarkProvider(g_markProvider.get());
    
    g_asyncIpcService->start();
    
    auto lastTime = std::chrono::high_resolution_clock::now();
    
    while (!glfwWindowShouldClose(window)) {
        glfwPollEvents();
        
        auto currentTime = std::chrono::high_resolution_clock::now();
        float deltaTime = std::chrono::duration<float>(currentTime - lastTime).count();
        lastTime = currentTime;
        
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        
        // 传入 window 指针用于处理拖拽和关闭
        setupDockSpace(window);
        
        g_pluginManager->renderAll(deltaTime);
        
        // 处理无边框窗口的边缘缩放（在 ImGui 帧结束后）
        handleWindowResize(window);
        
        ImGui::Render();
        
        int display_w, display_h;
        glfwGetFramebufferSize(window, &display_w, &display_h);
        glViewport(0, 0, display_w, display_h);
        // 背景清除色可以设得和 ImGuiWindowBg 一样，避免闪烁
        glClearColor(0.10f, 0.10f, 0.10f, 1.0f); 
        glClear(GL_COLOR_BUFFER_BIT);
        
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        
        // 处理多视口/平台窗口 (如果启用了 ViewportsEnable)
        if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {
            GLFWwindow* backup_current_context = glfwGetCurrentContext();
            ImGui::UpdatePlatformWindows();
            ImGui::RenderPlatformWindowsDefault();
            glfwMakeContextCurrent(backup_current_context);
        }
        
        glfwSwapBuffers(window);
    }
    
    // (清理代码保持不变...)
    g_pluginManager->shutdownAll();
    g_markProvider.reset();  // 先清理 MarkProvider
    g_asyncIpcService->stop();
    g_asyncIpcService.reset();
    g_backend.reset();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    
    return 0;
}