/**
 * @file ir_plugin.cpp
 * @brief IR 编译器插件系统实现
 */

#ifdef CRUST_USE_VULKAN

#include "gpu/ir_plugin.h"
#include "gpu/ir_compiler.h"
#include <set>
#include <utility>

namespace crust {
namespace gpu {

// ============================================================================
// CodeGenContext 实现
// ============================================================================

std::string CodeGenContext::newTempVar() {
    // 委托给编译器
    // 注意：需要在 ir_compiler.h 中将 newTempVar 设为 public 或添加友元
    return m_compiler->newTempVar();
}

void CodeGenContext::emit(const std::string& line) {
    m_compiler->emit(line);
}

void CodeGenContext::emitComment(const std::string& comment) {
    m_compiler->emitComment(comment);
}

std::string CodeGenContext::visitChild(uint32_t nodeIdx) {
    return m_compiler->visitNode(nodeIdx);
}

const generator::DensityIR& CodeGenContext::getIR() const {
    return *m_compiler->m_currentIR;
}

const generator::IRNode& CodeGenContext::getNode(uint32_t idx) const {
    return m_compiler->getNode(idx);
}

bool CodeGenContext::isInPhase2() const {
    return m_compiler->m_inPhase2;
}

bool CodeGenContext::isInPhase1Interp() const {
    return m_compiler->m_inPhase1Interp;
}

bool CodeGenContext::isInBiomePhase() const {
    return m_compiler->m_inBiomePhase;
}

bool CodeGenContext::isStandaloneBody() const {
    return m_compiler->m_isStandaloneBody;
}

bool CodeGenContext::isBeardifierEnabled() const {
    return m_compiler->m_beardifierEnabled;
}

uint32_t CodeGenContext::noiseIndexOffset() const {
    return m_compiler->m_noiseIndexOffset;
}

std::string CodeGenContext::emitCache2DNode(const generator::IRNode& node) {
    if (m_compiler->m_config.disableCache2D) {
        return visitChild(node.child1);
    }

    if (m_compiler->m_cache2dAnalysis != nullptr) {
        int slot = m_compiler->m_cache2dAnalysis->findSlot(
            m_compiler->m_currentIRType, m_nodeIndex, node.noiseTypeHint);
        if (slot >= 0 && (m_compiler->m_inPhase2 || m_compiler->m_inPhase1Interp || m_compiler->m_inBiomePhase)) {
            std::string var = newTempVar();
            emitComment("从 Region Pool Cache2D 读取 (slot=" + std::to_string(slot) + ")");
            emit("    float " + var + " = readCache2DFromPool(" + std::to_string(slot) + "u);");
            return var;
        }
    }

    return visitChild(node.child1);
}

std::string CodeGenContext::emitInterpolatedNode(const generator::IRNode& node) {
    if (m_compiler->m_config.disableInterpolatedCache || !m_compiler->m_inPhase2) {
        return visitChild(node.child1);
    }

    if (m_compiler->m_cache3dAnalysis != nullptr) {
        int slot = m_compiler->m_cache3dAnalysis->findInterpSlot(
            m_compiler->m_currentIRType, m_nodeIndex);
        if (slot >= 0) {
            InterpolatedNodeInfo info;
            info.nodeIndex = m_nodeIndex;
            info.slotIndex = static_cast<uint32_t>(slot);
            return m_compiler->emitInterpTrilinearLookup(info);
        }
    }

    return visitChild(node.child1);
}

std::string CodeGenContext::emitCacheAllInCellNode(const generator::IRNode& node) {
    if (m_compiler->m_inPhase2 && m_compiler->m_cache3dAnalysis != nullptr) {
        int slot = m_compiler->m_cache3dAnalysis->findCacheAllSlot(
            m_compiler->m_currentIRType, m_nodeIndex);
        if (slot >= 0) {
            CacheAllInCellNodeInfo info;
            info.nodeIndex = m_nodeIndex;
            info.slotIndex = static_cast<uint32_t>(slot);
            return m_compiler->emitCacheAllLookup(info);
        }
    }

    return visitChild(node.child1);
}

std::string CodeGenContext::emitCacheOnceNode(const generator::IRNode& node) {
    return visitChild(node.child1);
}

CodeGenContext::NodeVarMapSnapshot CodeGenContext::snapshotNodeCache() const {
    return m_compiler->m_nodeVarMap;
}

void CodeGenContext::clearNodeCache() {
    m_compiler->m_nodeVarMap.clear();
}

void CodeGenContext::restoreNodeCache(NodeVarMapSnapshot snapshot) {
    m_compiler->m_nodeVarMap = std::move(snapshot);
}

// ============================================================================
// NodeGeneratorRegistry 实现
// ============================================================================

NodeGeneratorRegistry& NodeGeneratorRegistry::instance() {
    static NodeGeneratorRegistry s_instance;
    return s_instance;
}

bool NodeGeneratorRegistry::registerGenerator(uint8_t typeId, GeneratorPtr generator, bool override) {
    if (!override && m_generators.find(typeId) != m_generators.end()) {
        return false; // 已存在且不允许覆盖
    }
    m_generators[typeId] = generator;
    return true;
}

bool NodeGeneratorRegistry::registerFactory(uint8_t typeId, GeneratorFactory factory, bool override) {
    if (!override && m_factories.find(typeId) != m_factories.end()) {
        return false;
    }
    m_factories[typeId] = factory;
    return true;
}

NodeGeneratorRegistry::GeneratorPtr NodeGeneratorRegistry::getGenerator(uint8_t typeId) {
    // 首先检查已实例化的生成器
    auto it = m_generators.find(typeId);
    if (it != m_generators.end()) {
        return it->second;
    }
    
    // 检查工厂
    auto factoryIt = m_factories.find(typeId);
    if (factoryIt != m_factories.end()) {
        GeneratorPtr gen = factoryIt->second();
        m_generators[typeId] = gen; // 缓存实例
        m_instantiatedGenerators.push_back(gen);
        return gen;
    }
    
    return nullptr;
}

bool NodeGeneratorRegistry::hasGenerator(uint8_t typeId) const {
    return m_generators.find(typeId) != m_generators.end() 
        || m_factories.find(typeId) != m_factories.end();
}

std::vector<std::string> NodeGeneratorRegistry::getCustomGLSLLibraries() {
    std::vector<std::string> result;
    
    // 1. 确保所有 Factory 都已被实例化
    // 这样我们才能调用 getRequiredGLSL() 获取库代码
    for (auto& [typeId, factory] : m_factories) {
        if (m_generators.find(typeId) == m_generators.end()) {
            // 实例化并缓存
            GeneratorPtr gen = factory();
            m_generators[typeId] = gen;
            m_instantiatedGenerators.push_back(gen);
        }
    }
    
    // 2. 收集所有已注册生成器的 GLSL 库（去重防止重定义错误）
    std::set<std::string> distinctLibs;
    
    for (auto& [typeId, gen] : m_generators) {
        std::string lib = gen->getRequiredGLSL();
        if (!lib.empty() && distinctLibs.find(lib) == distinctLibs.end()) {
            distinctLibs.insert(lib);
            result.push_back(lib);
        }
    }
    
    return result;
}

void NodeGeneratorRegistry::clear() {
    m_generators.clear();
    m_factories.clear();
    m_instantiatedGenerators.clear();
}

// ============================================================================
// GLSLLibraryExtension 实现
// ============================================================================

GLSLLibraryExtension& GLSLLibraryExtension::instance() {
    static GLSLLibraryExtension s_instance;
    return s_instance;
}

void GLSLLibraryExtension::addLibrary(const std::string& name, const std::string& glslCode) {
    m_libraries[name] = glslCode;
}

void GLSLLibraryExtension::removeLibrary(const std::string& name) {
    m_libraries.erase(name);
}

std::string GLSLLibraryExtension::getAllCustomLibraries() const {
    std::string result;
    for (const auto& [name, code] : m_libraries) {
        result += "// === Custom Library: " + name + " ===\n";
        result += code;
        result += "\n\n";
    }
    return result;
}

void GLSLLibraryExtension::clear() {
    m_libraries.clear();
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
