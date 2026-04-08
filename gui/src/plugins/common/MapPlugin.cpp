/**
 * MapPlugin.cpp - 2D 地图插件实现
 */

#include "MapPlugin.h"
#include "layers/ChunkGridLayer.h"
#include "layers/TerrainColorLayer.h"
#include "layers/SectionMarkLayer.h"
#include <imgui.h>
#include <cmath>

namespace crust {
namespace gui {

// ============================================================================
// 构造/初始化
// ============================================================================

MapPlugin::MapPlugin(IVoxelSource* source)
    : source_(source) {
}

void MapPlugin::initialize(IVoxelSource* source) {
    source_ = source;
    
    // 添加默认图层 - 将 source 传递给需要数据访问的图层
    addLayer(std::make_unique<TerrainColorLayer>(source_));
    
    // 创建并添加 SectionMarkLayer
    auto sectionMarkLayer = std::make_unique<SectionMarkLayer>();
    sectionMarkLayer_ = sectionMarkLayer.get();  // 保存指针
    addLayer(std::move(sectionMarkLayer));
    
    addLayer(std::make_unique<ChunkGridLayer>());
}

void MapPlugin::shutdown() {
    layers_.clear();
    sectionMarkLayer_ = nullptr;
    source_ = nullptr;
    asyncIpcService_ = nullptr;
}

void MapPlugin::setMarkProvider(ISectionMarkProvider* provider) {
    if (sectionMarkLayer_) {
        sectionMarkLayer_->setMarkProvider(provider);
    }
}

void MapPlugin::forceRefresh() {
    // 重置所有图层的刷新计时器
    for (auto& layer : layers_) {
        layer->setRefreshTimer(999.0f);  // 下一帧会超过任何刷新间隔
    }
    // 清除上次视口（保留以兼容旧逻辑）
    lastViewport_ = MapViewport{};
}

// ============================================================================
// 图层管理
// ============================================================================

void MapPlugin::addLayer(std::unique_ptr<IMapLayer> layer) {
    if (layer) {
        layers_.push_back(std::move(layer));
        sortLayers();
    }
}

void MapPlugin::removeLayer(const char* name) {
    layers_.erase(
        std::remove_if(layers_.begin(), layers_.end(),
            [name](const std::unique_ptr<IMapLayer>& layer) {
                return strcmp(layer->getName(), name) == 0;
            }),
        layers_.end());
}

IMapLayer* MapPlugin::getLayer(const char* name) {
    for (auto& layer : layers_) {
        if (strcmp(layer->getName(), name) == 0) {
            return layer.get();
        }
    }
    return nullptr;
}

const std::vector<IMapLayer*> MapPlugin::getLayers() const {
    std::vector<IMapLayer*> result;
    result.reserve(layers_.size());
    for (const auto& layer : layers_) {
        result.push_back(layer.get());
    }
    return result;
}

void MapPlugin::sortLayers() {
    std::sort(layers_.begin(), layers_.end(),
        [](const std::unique_ptr<IMapLayer>& a, 
           const std::unique_ptr<IMapLayer>& b) {
            return a->getZOrder() < b->getZOrder();
        });
}

// ============================================================================
// 视口控制
// ============================================================================

void MapPlugin::centerOn(double worldX, double worldZ) {
    viewport_.centerX = worldX;
    viewport_.centerZ = worldZ;
}

void MapPlugin::setZoom(double zoom) {
    viewport_.zoom = std::clamp(zoom, viewport_.minZoom, viewport_.maxZoom);
}

// ============================================================================
// 主渲染循环
// ============================================================================

void MapPlugin::render(float deltaTime) {
    if (!visible_) return;
    
    ImGui::SetNextWindowSize(ImVec2(600, 500), ImGuiCond_FirstUseEver);
    
    if (!ImGui::Begin("2D Map", &visible_)) {
        ImGui::End();
        return;
    }
    
    frameNumber_++;
    
    // 渲染工具栏
    renderToolbar();
    
    // 获取可用的绘图区域
    ImVec2 contentPos = ImGui::GetCursorScreenPos();
    ImVec2 contentSize = ImGui::GetContentRegionAvail();
    
    // 确保有足够空间
    if (contentSize.x < 100 || contentSize.y < 100) {
        ImGui::Text("Window too small");
        ImGui::End();
        return;
    }
    
    // 更新视口参数
    viewport_.screenPos = contentPos;
    viewport_.screenSize = contentSize;
    
    // 创建绘图区域
    ImGui::InvisibleButton("map_canvas", contentSize, 
        ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    
    bool isHovered = ImGui::IsItemHovered();
    bool isActive = ImGui::IsItemActive();
    
    // 处理输入
    if (isHovered || isActive) {
        handleInput();
    }
    
    // 遍历图层调用刷新
    refreshLayers(deltaTime);
    
    // 渲染所有图层
    renderLayers(deltaTime);

    // 渲染选择覆盖层
    renderSelectionOverlay();

    // 右键菜单
    renderContextMenu();
    
    // 渲染鼠标位置信息
    if (isHovered) {
        ImVec2 mousePos = ImGui::GetMousePos();
        double worldX, worldZ;
        viewport_.screenToWorld(mousePos.x, mousePos.y, worldX, worldZ);
        
        int blockX = static_cast<int>(std::floor(worldX));
        int blockZ = static_cast<int>(std::floor(worldZ));
        int chunkX = blockX >> 4;
        int chunkZ = blockZ >> 4;
        
        ImGui::SetCursorScreenPos(ImVec2(contentPos.x + 5, contentPos.y + 5));
        ImGui::Text("Block: %d, %d  Chunk: %d, %d  Zoom: %.2fx", 
                    blockX, blockZ, chunkX, chunkZ, viewport_.zoom);
    }
    
    ImGui::End();
}

// 待续: handleInput, updateChunkCache, renderLayers, renderToolbar

// ============================================================================
// 输入处理
// ============================================================================

void MapPlugin::handleInput() {
    ImGuiIO& io = ImGui::GetIO();
    
    // 鼠标滚轮缩放
    if (io.MouseWheel != 0.0f) {
        ImVec2 mousePos = ImGui::GetMousePos();
        double factor = (io.MouseWheel > 0) ? 1.2 : (1.0 / 1.2);
        viewport_.zoomTo(viewport_.zoom * factor, mousePos.x, mousePos.y);
    }
    
    // 左键拖拽: 选择区域
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        ImVec2 mousePos = ImGui::GetMousePos();
        viewport_.screenToWorld(mousePos.x, mousePos.y,
                                dragStartWorldX_, dragStartWorldZ_);
        isDraggingSelection_ = true;
    }
    if (isDraggingSelection_ && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        ImVec2 mousePos = ImGui::GetMousePos();
        double endX, endZ;
        viewport_.screenToWorld(mousePos.x, mousePos.y, endX, endZ);
        
        // 转为区块坐标
        int cx1 = static_cast<int>(std::floor(dragStartWorldX_ / 16.0));
        int cz1 = static_cast<int>(std::floor(dragStartWorldZ_ / 16.0));
        int cx2 = static_cast<int>(std::floor(endX / 16.0));
        int cz2 = static_cast<int>(std::floor(endZ / 16.0));
        
        selection_.minCx = (std::min)(cx1, cx2);
        selection_.minCz = (std::min)(cz1, cz2);
        selection_.maxCx = (std::max)(cx1, cx2);
        selection_.maxCz = (std::max)(cz1, cz2);
        selection_.active = true;
    }
    if (isDraggingSelection_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        isDraggingSelection_ = false;
        if (selection_.active && selectionHandler_) {
            selectionHandler_->onSelectionChanged(selection_);
        }
    }
    
    // 右键拖拽: 平移视口
    if (ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
        ImVec2 delta = io.MouseDelta;
        if (delta.x != 0 || delta.y != 0) {
            viewport_.pan(delta.x, delta.y);
            rightDragged_ = true;
        }
    }

    // 右键点击 (非拖拽): 打开上下文菜单
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
        if (!rightDragged_) {
            ImGui::OpenPopup("map_context_menu");
        }
        rightDragged_ = false;
    }
}

// ============================================================================
// 异步请求管理
// ============================================================================

bool MapPlugin::isViewportDirty() const {
    // 检查视口是否变化 (影响可见区块范围的属性)
    constexpr double EPSILON = 0.001;
    
    // 检查屏幕尺寸是否有效 (第一帧可能还没设置)
    if (lastViewport_.screenSize.x < 1.0f || lastViewport_.screenSize.y < 1.0f) {
        return true;  // 第一次有效渲染
    }
    
    if (std::abs(viewport_.centerX - lastViewport_.centerX) > EPSILON) return true;
    if (std::abs(viewport_.centerZ - lastViewport_.centerZ) > EPSILON) return true;
    if (std::abs(viewport_.zoom - lastViewport_.zoom) > EPSILON) return true;
    if (std::abs(viewport_.screenSize.x - lastViewport_.screenSize.x) > 1.0f) return true;
    if (std::abs(viewport_.screenSize.y - lastViewport_.screenSize.y) > 1.0f) return true;
    
    return false;
}

void MapPlugin::submitViewportRequest() {
    if (!asyncIpcService_ || !source_ || !source_->isConnected()) {
        return;
    }
    
    // 获取可见区块范围
    int minCx, minCz, maxCx, maxCz;
    viewport_.getVisibleChunkRange(minCx, minCz, maxCx, maxCz);
    
    // 限制查询数量
    const int MAX_CHUNKS = 4096;  // 64x64 区块
    int width = maxCx - minCx + 1;
    int height = maxCz - minCz + 1;
    int totalChunks = width * height;
    
    if (totalChunks > MAX_CHUNKS) {
        // 缩放太小，限制范围到中心 64x64
        int halfSize = 32;
        int cx = static_cast<int>(viewport_.centerX / 16);
        int cz = static_cast<int>(viewport_.centerZ / 16);
        minCx = cx - halfSize;
        maxCx = cx + halfSize - 1;
        minCz = cz - halfSize;
        maxCz = cz + halfSize - 1;
    }
    
    // 提交异步请求 (不阻塞)
    asyncIpcService_->requestChunkList(minCx, minCz, maxCx, maxCz);
    
    // 更新最后视口
    lastViewport_ = viewport_;
}

// ============================================================================
// 图层刷新
// ============================================================================

void MapPlugin::refreshLayers(float deltaTime) {
    bool needIpc = false;
    
    // 创建刷新上下文
    MapRenderContext ctx;
    ctx.dataSource = source_;
    ctx.drawList = nullptr;  // 刷新时不需要绘图
    ctx.chunkCache = &localChunkCache_;
    ctx.deltaTime = deltaTime;
    ctx.frameNumber = frameNumber_;
    
    for (auto& layer : layers_) {
        if (!layer->isEnabled()) continue;
        
        float refreshRate = layer->getRefreshRate();
        if (refreshRate <= 0.0f) {
            // 每帧刷新
            if (layer->refresh(viewport_, ctx)) {
                needIpc = true;
            }
        } else {
            // 按刷新率控制
            float timer = layer->getRefreshTimer() + deltaTime;
            float interval = 1.0f / refreshRate;
            
            if (timer >= interval) {
                timer = 0.0f;
                if (layer->refresh(viewport_, ctx)) {
                    needIpc = true;
                }
            }
            
            layer->setRefreshTimer(timer);
        }
    }
    
    // 如果有图层需要 IPC 数据，提交请求
    if (needIpc) {
        submitViewportRequest();
    }
}

// ============================================================================
// 图层渲染
// ============================================================================

void MapPlugin::renderLayers(float deltaTime) {
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    
    // 裁剪到绘图区域
    drawList->PushClipRect(viewport_.screenPos, 
        ImVec2(viewport_.screenPos.x + viewport_.screenSize.x,
               viewport_.screenPos.y + viewport_.screenSize.y), true);
    
    // 从异步服务获取缓存数据 (不阻塞)
    if (asyncIpcService_ && asyncIpcService_->hasChunkListUpdate(lastSeenChunkListId_)) {
        // 复制新数据
        const auto& asyncCache = asyncIpcService_->getChunkListCache();
        
        localChunkCache_.chunks.clear();
        localChunkCache_.chunks.reserve(asyncCache.chunks.size());
        for (const auto& ac : asyncCache.chunks) {
            CachedChunkInfo info;
            info.cx = ac.cx;
            info.cz = ac.cz;
            info.handle = ac.handle;
            info.sectionMask = ac.sectionMask;
            info.isLoaded = ac.isLoaded;
            localChunkCache_.chunks.push_back(info);
        }
        
        localChunkCache_.minCx = asyncCache.minCx;
        localChunkCache_.minCz = asyncCache.minCz;
        localChunkCache_.maxCx = asyncCache.maxCx;
        localChunkCache_.maxCz = asyncCache.maxCz;
        localChunkCache_.updateTime = asyncCache.updateTime;
        localChunkCache_.valid = asyncCache.valid;
        lastSeenChunkListId_ = asyncIpcService_->getChunkListUpdateId();
    }
    
    // 创建渲染上下文
    MapRenderContext ctx;
    ctx.dataSource = source_;
    ctx.drawList = drawList;
    ctx.chunkCache = &localChunkCache_;  // 传递缓存指针
    ctx.deltaTime = deltaTime;
    ctx.frameNumber = frameNumber_;
    
    // 按 zOrder 渲染所有启用的图层
    for (auto& layer : layers_) {
        if (layer->isEnabled()) {
            layer->render(viewport_, ctx);
        }
    }
    
    drawList->PopClipRect();
}

// ============================================================================
// 选择覆盖层
// ============================================================================

void MapPlugin::renderSelectionOverlay() {
    if (!selection_.active) return;
    
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    
    ImVec2 p1 = viewport_.worldToScreen(selection_.minCx * 16, selection_.minCz * 16);
    ImVec2 p2 = viewport_.worldToScreen((selection_.maxCx + 1) * 16,
                                         (selection_.maxCz + 1) * 16);
    
    // 半透明蓝色填充
    drawList->AddRectFilled(p1, p2, IM_COL32(66, 150, 250, 40));
    // 蓝色边框
    drawList->AddRect(p1, p2, IM_COL32(66, 150, 250, 200), 0.0f, 0, 2.0f);
}

// ============================================================================
// 右键菜单
// ============================================================================

void MapPlugin::renderContextMenu() {
    if (!ImGui::BeginPopup("map_context_menu")) return;
    
    if (selectionHandler_ && selection_.active) {
        auto items = selectionHandler_->getContextMenuItems(selection_);
        for (auto& item : items) {
            switch (item.type) {
            case ContextMenuItem::Info:
                ImGui::TextDisabled("%s", item.label.c_str());
                break;
            case ContextMenuItem::Button:
                if (ImGui::MenuItem(item.label.c_str())) {
                    if (item.action) item.action();
                }
                break;
            case ContextMenuItem::Separator:
                ImGui::Separator();
                break;
            }
        }
    } else {
        ImGui::TextDisabled("No selection");
    }
    
    // 清除选择按钮
    if (selection_.active) {
        ImGui::Separator();
        if (ImGui::MenuItem("Clear Selection")) {
            selection_.active = false;
            if (selectionHandler_)
                selectionHandler_->onSelectionChanged(selection_);
        }
    }
    
    ImGui::EndPopup();
}

// ============================================================================
// 工具栏
// ============================================================================

void MapPlugin::renderToolbar() {
    // 缩放控制
    ImGui::SetNextItemWidth(100);
    double zoom = viewport_.zoom;
    if (ImGui::SliderScalar("Zoom", ImGuiDataType_Double, &zoom, 
                            &viewport_.minZoom, &viewport_.maxZoom, "%.2f")) {
        viewport_.zoom = zoom;
    }
    ImGui::SameLine();
    
    // 居中按钮
    if (ImGui::Button("Center")) {
        centerOn(0, 0);
    }
    ImGui::SameLine();
    
    // 刷新按钮
    if (ImGui::Button("Refresh")) {
        forceRefresh();
    }
    ImGui::SameLine();
    
    // 图层配置
    if (ImGui::Button("Layers")) {
        ImGui::OpenPopup("layer_config");
    }
    ImGui::SameLine();
    
    // 遍历图层渲染 toolbar 控件
    for (auto& layer : layers_) {
        if (layer->isEnabled()) {
            ImGui::PushID(layer->getName());
            layer->renderToolbarControls();
            ImGui::SameLine();
            ImGui::PopID();
        }
    }
    
    // 信息区分隔
    ImGui::TextUnformatted("|");
    ImGui::SameLine();
    
    // 遍历图层渲染 toolbar 信息
    for (auto& layer : layers_) {
        if (layer->isEnabled()) {
            ImGui::PushID(layer->getName());
            layer->renderToolbarInfo();
            ImGui::SameLine();
            ImGui::PopID();
        }
    }
    
    // 移除最后一个 SameLine 的效果
    ImGui::NewLine();
    
    if (ImGui::BeginPopup("layer_config")) {
        renderLayerConfig();
        ImGui::EndPopup();
    }
    
    ImGui::Separator();
}

void MapPlugin::renderLayerConfig() {
    ImGui::Text("Layers:");
    ImGui::Separator();
    
    for (auto& layer : layers_) {
        bool enabled = layer->isEnabled();
        if (ImGui::Checkbox(layer->getName(), &enabled)) {
            layer->setEnabled(enabled);
        }
        
        // 展开图层配置
        ImGui::PushID(layer->getName());
        layer->renderConfigUI();
        ImGui::PopID();
    }
}

} // namespace gui
} // namespace crust
