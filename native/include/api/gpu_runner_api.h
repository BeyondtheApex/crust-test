/**
 * gpu_runner_api.h - GPU 世界生成 Runner C API
 *
 * 提供在 benchmark 目录上运行 GPU 世界生成的能力。
 * 在后台线程执行，支持进度查询。
 *
 * 使用流程:
 *   void* r = crust_runner_create("path/to/benchmark");
 *   if (crust_runner_is_valid(r)) {
 *       crust_runner_start(r);
 *       while (crust_runner_get_status(r) == CRUST_RUNNER_RUNNING) {
 *           CrustRunnerProgress p;
 *           crust_runner_get_progress(r, &p);
 *           printf("%.1f%%\n", 100.0 * p.chunksProcessed / p.totalChunks);
 *       }
 *   }
 *   crust_runner_destroy(r);
 */

#ifndef CRUST_GPU_RUNNER_API_H
#define CRUST_GPU_RUNNER_API_H

#include "../crust_core.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Runner 状态 */
#define CRUST_RUNNER_IDLE       0
#define CRUST_RUNNER_RUNNING    1
#define CRUST_RUNNER_COMPLETE   2
#define CRUST_RUNNER_ERROR      3

/* 运行阶段 */
#define CRUST_PHASE_NONE           0
#define CRUST_PHASE_GPU_INIT       1  /* GPU 系统初始化 */
#define CRUST_PHASE_LOADING_IR     2  /* 加载 IR 文件 */
#define CRUST_PHASE_CONFIGURING    3  /* 配置 WorldGenerator */
#define CRUST_PHASE_COMPILING      4  /* 初始化/编译着色器 */
#define CRUST_PHASE_VE_PRECOMPUTE  5  /* VE 区域预计算 */
#define CRUST_PHASE_PASS1_GEN      6  /* Pass1: 生成+导出 */
#define CRUST_PHASE_PASS2_PERF     7  /* Pass2: 纯性能测试 */
#define CRUST_PHASE_WRITING_JSON   8  /* 写入性能 JSON */

/* 运行模式 */
#define CRUST_MODE_BOTH_PASSES  0  /* Pass1 + Pass2 */
#define CRUST_MODE_PASS1_ONLY   1  /* 仅 Pass1 (生成+导出) */
#define CRUST_MODE_PASS2_ONLY   2  /* 仅 Pass2 (纯性能测试) */

/**
 * 进度信息结构
 */
typedef struct CrustRunnerProgress {
    int32_t status;              /* CRUST_RUNNER_* */
    int32_t phase;               /* CRUST_PHASE_* */
    int32_t chunksProcessed;     /* 已处理的 chunk 数量 */
    int32_t totalChunks;         /* 总 chunk 数量 */
    int32_t currentBatch;        /* 当前批次索引 */
    int32_t totalBatches;        /* 总批次数 */
    double  elapsedMs;           /* 已用时间 (毫秒) */
    double  pass1ThroughputChunks; /* Pass1 吞吐 (chunks/sec) */
    double  pass2ThroughputChunks; /* Pass2 吞吐 (chunks/sec) */
    uint64_t nonAirBlocks;       /* 非空气方块数 */
    double  nonAirPercent;       /* 非空气方块百分比 */
} CrustRunnerProgress;

/**
 * 创建 Runner 实例
 * @param benchmark_dir benchmark 导出目录路径 (含 metadata.json, ir/ 等)
 * @return 不透明指针，失败返回 NULL
 */
CRUST_API void* crust_runner_create(const char* benchmark_dir);

/**
 * 销毁 Runner 实例 (如果正在运行会先停止)
 */
CRUST_API void crust_runner_destroy(void* runner);

/**
 * 检查 benchmark 目录是否有效 (含 metadata.json, ir/ 目录, blockStateRegistry.json)
 * @return 1=有效, 0=无效
 */
CRUST_API int crust_runner_is_valid(void* runner);

/**
 * 启动 GPU 生成 (非阻塞，启动后台线程)
 * @return 1=成功启动, 0=失败
 */
CRUST_API int crust_runner_start(void* runner);

/**
 * 设置运行模式 (必须在 start 前调用)
 * @param mode CRUST_MODE_BOTH_PASSES / PASS1_ONLY / PASS2_ONLY
 */
CRUST_API void crust_runner_set_mode(void* runner, int mode);

/**
 * 启用/禁用任务记录 (必须在 start 前调用)
 * 启用后，每个 GPU 批次的任务数据会导出为 .bin 文件
 * 存放在 benchmark 目录下的 task_dumps/ 子目录
 * @param runner Runner 实例
 * @param enable 1=启用, 0=禁用 (默认禁用)
 */
CRUST_API void crust_runner_set_record_tasks(void* runner, int enable);

/**
 * 查询当前状态
 * @return CRUST_RUNNER_IDLE / RUNNING / COMPLETE / ERROR
 */
CRUST_API int crust_runner_get_status(void* runner);

/**
 * 获取详细进度信息
 * @param out 输出进度结构
 */
CRUST_API void crust_runner_get_progress(void* runner, CrustRunnerProgress* out);

/**
 * 获取错误信息 (status==ERROR 时有效)
 * @return 错误字符串 (静态分配，不需要释放)
 */
CRUST_API const char* crust_runner_get_error(void* runner);

#ifdef __cplusplus
}
#endif

#endif /* CRUST_GPU_RUNNER_API_H */
