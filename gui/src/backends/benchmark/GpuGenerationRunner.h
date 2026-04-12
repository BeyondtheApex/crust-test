/**
 * GpuGenerationRunner.h - GUI 端 GPU 世界生成运行器
 *
 * 通过动态加载 crust_native.dll 调用 GPU Runner C API。
 * 提供非阻塞的生成控制和进度查询。
 */

#ifndef CRUST_GUI_GPU_GENERATION_RUNNER_H
#define CRUST_GUI_GPU_GENERATION_RUNNER_H

#include <string>
#include <cstdint>
#include <functional>

#ifdef _WIN32
#include <windows.h>
#endif

namespace crust {
namespace gui {

// Runner 状态常量 (与 gpu_runner_api.h 一致)
enum class GpuRunnerStatus : int {
    Idle     = 0,
    Running  = 1,
    Complete = 2,
    Error    = 3
};

// 运行模式
enum class GpuRunMode : int {
    BothPasses = 0,
    Pass1Only  = 1,  // 生成+导出
    Pass2Only  = 2   // 纯性能测试
};
enum class GpuRunnerPhase : int {
    None          = 0,
    GpuInit       = 1,
    LoadingIR     = 2,
    Configuring   = 3,
    Compiling     = 4,
    VEPrecompute  = 5,
    Pass1Gen      = 6,
    Pass2Perf     = 7,
    WritingJson   = 8
};

static const char* gpuPhaseString(GpuRunnerPhase p) {
    switch (p) {
        case GpuRunnerPhase::GpuInit:      return "Initializing GPU...";
        case GpuRunnerPhase::LoadingIR:    return "Loading IR files...";
        case GpuRunnerPhase::Configuring:  return "Configuring generator...";
        case GpuRunnerPhase::Compiling:    return "Compiling shaders...";
        case GpuRunnerPhase::VEPrecompute: return "VE region precompute...";
        case GpuRunnerPhase::Pass1Gen:     return "Pass 1: Generating + Exporting";
        case GpuRunnerPhase::Pass2Perf:    return "Pass 2: Performance test";
        case GpuRunnerPhase::WritingJson:  return "Writing results...";
        default: return "Idle";
    }
}

// 进度信息 (镜像 CrustRunnerProgress)
struct GpuRunnerProgress {
    GpuRunnerStatus status = GpuRunnerStatus::Idle;
    GpuRunnerPhase  phase  = GpuRunnerPhase::None;
    int32_t chunksProcessed = 0;
    int32_t totalChunks = 0;
    int32_t currentBatch = 0;
    int32_t totalBatches = 0;
    double  elapsedMs = 0.0;
    double  pass1ThroughputChunks = 0.0;
    double  pass2ThroughputChunks = 0.0;
    uint64_t nonAirBlocks = 0;
    double  nonAirPercent = 0.0;

    float progressFraction() const {
        if (totalChunks <= 0) return 0.0f;
        return static_cast<float>(chunksProcessed) / totalChunks;
    }
};

/**
 * GpuGenerationRunner - 动态加载 crust_native.dll 运行 GPU 世界生成
 */
class GpuGenerationRunner {
public:
    GpuGenerationRunner() = default;
    ~GpuGenerationRunner() { destroy(); unloadDll(); }

    // 不可拷贝
    GpuGenerationRunner(const GpuGenerationRunner&) = delete;
    GpuGenerationRunner& operator=(const GpuGenerationRunner&) = delete;

    /** 设置 DLL 路径 (默认在 exe 同目录或 run/native/) */
    void setDllPath(const std::string& path) { dllPath_ = path; }

    /** 加载 DLL 并解析符号 */
    bool loadDll() {
        if (loaded_) return true;
#ifdef _WIN32
        // 尝试多个路径
        std::string paths[] = {
            dllPath_.empty() ? std::string("") : dllPath_,
            "crust_native.dll",
            "../run/native/crust_native.dll",
            "../../run/native/crust_native.dll",
            "../../../run/native/crust_native.dll",
            "../../../../run/native/crust_native.dll",
        };
        // 也尝试 exe 所在目录
        char exePath[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, exePath, MAX_PATH);
        std::string exeDir(exePath);
        auto slash = exeDir.find_last_of("\\/");
        if (slash != std::string::npos) exeDir = exeDir.substr(0, slash);

        for (auto& p : paths) {
            if (p.empty()) continue;
            hDll_ = LoadLibraryA(p.c_str());
            if (hDll_) break;
        }
        if (!hDll_) {
            // 尝试 exe 目录的相对路径
            std::string exeRelPaths[] = {
                exeDir + "/crust_native.dll",
                exeDir + "/../../../../run/native/crust_native.dll",
            };
            for (auto& p : exeRelPaths) {
                hDll_ = LoadLibraryA(p.c_str());
                if (hDll_) break;
            }
        }
        if (!hDll_) {
            lastError_ = "Failed to load crust_native.dll (tried multiple paths)";
            return false;
        }
        fn_create_     = (Fn_create)GetProcAddress(hDll_, "crust_runner_create");
        fn_destroy_    = (Fn_destroy)GetProcAddress(hDll_, "crust_runner_destroy");
        fn_is_valid_   = (Fn_is_valid)GetProcAddress(hDll_, "crust_runner_is_valid");
        fn_start_      = (Fn_start)GetProcAddress(hDll_, "crust_runner_start");
        fn_get_status_ = (Fn_get_status)GetProcAddress(hDll_, "crust_runner_get_status");
        fn_get_progress_ = (Fn_get_progress)GetProcAddress(hDll_, "crust_runner_get_progress");
        fn_get_error_  = (Fn_get_error)GetProcAddress(hDll_, "crust_runner_get_error");
        fn_set_mode_   = (Fn_set_mode)GetProcAddress(hDll_, "crust_runner_set_mode");
        fn_set_record_tasks_ = (Fn_set_record_tasks)GetProcAddress(hDll_, "crust_runner_set_record_tasks");

        if (!fn_create_ || !fn_destroy_ || !fn_start_ || !fn_get_status_) {
            lastError_ = "Failed to resolve crust_runner_* symbols";
            FreeLibrary(hDll_);
            hDll_ = nullptr;
            return false;
        }
        loaded_ = true;
#endif
        return loaded_;
    }

    /** 卸载 DLL */
    void unloadDll() {
        destroy();
#ifdef _WIN32
        if (hDll_) { FreeLibrary(hDll_); hDll_ = nullptr; }
#endif
        loaded_ = false;
    }

    bool isLoaded() const { return loaded_; }

    /** 创建 Runner 并验证 benchmark 目录 */
    bool create(const std::string& benchmarkDir) {
        if (!loaded_) { lastError_ = "DLL not loaded"; return false; }
        destroy();
        runner_ = fn_create_(benchmarkDir.c_str());
        if (!runner_) { lastError_ = "crust_runner_create returned null"; return false; }
        if (fn_is_valid_ && !fn_is_valid_(runner_)) {
            lastError_ = "Benchmark directory is not valid";
            fn_destroy_(runner_);
            runner_ = nullptr;
            return false;
        }
        return true;
    }

    /** 设置运行模式 (在 start 之前调用) */
    void setMode(GpuRunMode mode) {
        if (runner_ && fn_set_mode_) {
            fn_set_mode_(runner_, static_cast<int>(mode));
        }
    }

    /** 启用/禁用任务记录 (在 start 之前调用) */
    void setRecordTasks(bool enable) {
        if (runner_ && fn_set_record_tasks_) {
            fn_set_record_tasks_(runner_, enable ? 1 : 0);
        }
    }

    /** 启动 GPU 生成 (非阻塞) */
    bool start() {
        if (!runner_) { lastError_ = "Runner not created"; return false; }
        if (!fn_start_(runner_)) { lastError_ = "Failed to start generation"; return false; }
        return true;
    }

    /** 获取当前状态 */
    GpuRunnerStatus getStatus() const {
        if (!runner_) return GpuRunnerStatus::Idle;
        return static_cast<GpuRunnerStatus>(fn_get_status_(runner_));
    }

    /** 获取进度 */
    GpuRunnerProgress getProgress() const {
        GpuRunnerProgress p;
        if (!runner_ || !fn_get_progress_) return p;
        // CrustRunnerProgress 二进制布局与 GpuRunnerProgress 兼容
        struct CRP {
            int32_t status, phase, chunksProcessed, totalChunks, currentBatch, totalBatches;
            double elapsedMs, pass1Tp, pass2Tp;
            uint64_t nonAirBlocks;
            double nonAirPercent;
        };
        CRP crp{};
        fn_get_progress_(runner_, &crp);
        p.status = static_cast<GpuRunnerStatus>(crp.status);
        p.phase = static_cast<GpuRunnerPhase>(crp.phase);
        p.chunksProcessed = crp.chunksProcessed;
        p.totalChunks = crp.totalChunks;
        p.currentBatch = crp.currentBatch;
        p.totalBatches = crp.totalBatches;
        p.elapsedMs = crp.elapsedMs;
        p.pass1ThroughputChunks = crp.pass1Tp;
        p.pass2ThroughputChunks = crp.pass2Tp;
        p.nonAirBlocks = crp.nonAirBlocks;
        p.nonAirPercent = crp.nonAirPercent;
        return p;
    }

    /** 获取错误信息 */
    std::string getError() const {
        if (runner_ && fn_get_error_) {
            const char* e = fn_get_error_(runner_);
            if (e && e[0]) return e;
        }
        return lastError_;
    }

    /** 销毁 Runner (等待完成) */
    void destroy() {
        if (runner_ && fn_destroy_) {
            fn_destroy_(runner_);
            runner_ = nullptr;
        }
    }

    bool isRunning() const { return getStatus() == GpuRunnerStatus::Running; }
    bool isComplete() const { return getStatus() == GpuRunnerStatus::Complete; }

private:
    bool loaded_ = false;
    void* runner_ = nullptr;
    std::string dllPath_;
    std::string lastError_;

#ifdef _WIN32
    HMODULE hDll_ = nullptr;
#endif

    // 函数指针类型
    using Fn_create     = void*(*)(const char*);
    using Fn_destroy    = void(*)(void*);
    using Fn_is_valid   = int(*)(void*);
    using Fn_start      = int(*)(void*);
    using Fn_get_status = int(*)(void*);
    using Fn_get_progress = void(*)(void*, void*);
    using Fn_get_error  = const char*(*)(void*);
    using Fn_set_mode   = void(*)(void*, int);
    using Fn_set_record_tasks = void(*)(void*, int);

    Fn_create fn_create_ = nullptr;
    Fn_destroy fn_destroy_ = nullptr;
    Fn_is_valid fn_is_valid_ = nullptr;
    Fn_start fn_start_ = nullptr;
    Fn_get_status fn_get_status_ = nullptr;
    Fn_get_progress fn_get_progress_ = nullptr;
    Fn_get_error fn_get_error_ = nullptr;
    Fn_set_mode fn_set_mode_ = nullptr;
    Fn_set_record_tasks fn_set_record_tasks_ = nullptr;
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_GPU_GENERATION_RUNNER_H
