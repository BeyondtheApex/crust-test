# Crust 区块生成调度器设计文档

## 1. 背景与目标

### 1.1 现有能力

| 组件 | 吞吐量 | 执行方式 | 位置 |
|------|--------|---------|------|
| GPU Noise 生成 | ~5000 chunks/s | 三重缓冲流水线 (Prep/GPU/Readback)，batch 上限 256 | Native C++ |
| 光照引擎 | ~4500 chunks/s | 9色棋盘格并行 BFS，16分片队列 | Native C++ |
| Surface/Carvers/Features | vanilla 速度 | 单线程顺序 | Java (Vanilla MC) |
| I/O | 跳过 | crust-asm 拦截 readChunk/save，强制重新生成 | Java (ASM) |

### 1.2 设计目标

- **最大化端到端吞吐量**：GPU Noise + Java 中间阶段 + 光照的流水线重叠，避免任何阶段空转
- **最小化延迟**：玩家前方的 chunk 优先生成+光照完成，快速变为可见
- **拓扑感知调度**：GPU batch 组装考虑下游依赖解锁，避免产出大量"无法继续推进"的 chunk
- **自适应 batch 大小**：根据 GPU 帧进度、队列压力、下游饥饿度动态调节
- **预留迭代空间**：所有调优参数可配置，Telemetry 数据记录便于后续数据驱动优化

---

## 2. 完整生成管线

### 2.1 阶段定义与依赖

```
阶段                  执行位置      邻居依赖半径         备注
────────────────────────────────────────────────────────────────
STRUCTURE_STARTS      Java(Vanilla)  r=0                 首阶段
STRUCTURE_REFERENCES  Java(Vanilla)  r=8 STRUCT_STARTS   
NOISE                 GPU(Native)    r=8 STRUCT_STARTS   batch 提交, biomes+noise 合并
SURFACE               Java(Vanilla)  r=1 NOISE           需 lock token
CARVERS               Java(Vanilla)  r=8 STRUCT_STARTS   需 lock token
FEATURES              Java(Vanilla)  r=1 CARVERS         需 lock token，跨 chunk 写入
INITIALIZE_LIGHT      Native C++     r=0                 per-section
LIGHT                 Native C++     r=1 INIT_LIGHT      9色棋盘格批量并行
SPAWN                 Java(Vanilla)  r=1 NOISE           
FULL                  标记完成       r=0                 
```

### 2.2 邻居依赖可视化

```
STRUCT_STARTS (r=0)
  └→ STRUCT_REFS (r=8) ─→ NOISE (r=8 STRUCT_STARTS, GPU biomes+noise)
                              └→ SURFACE (r=1 NOISE)
                                  └→ CARVERS (r=8 STRUCT_STARTS)
                                      └→ FEATURES (r=1 CARVERS)
                                          └→ INIT_LIGHT (r=0)
                                              └→ LIGHT (r=1)
                                                  └→ SPAWN (r=1 NOISE) → FULL
```

---

## 3. 架构总览

### 3.1 Java / Native 职责划分

| 层 | 组件 | 位置 | 说明 |
|----|------|------|------|
| 调度决策 | StatusAdvancer | Java | 继承 FlowSched StatusAdvancingScheduler |
| 调度决策 | BucketPriorityQueue | Java | O(1) 入队的分桶队列 |
| 调度决策 | AdaptiveBatchScheduler | Java | 基于 GPU 帧时序决定提交时机 |
| 调度决策 | LightBatchScheduler | Java | 邻居就绪检测 + 批量触发 |
| 并发安全 | Lock Tokens | Java | ReentrantLock，防止 FEATURES 跨 chunk 冲突 |
| GPU 执行 | GpuPipelineExecutor | Native C++ | 3 线程流水线 (Prep/GPU/Readback) |
| GPU 执行 | PrepThread 优先级排序 | Native C++ | 按 priority→unlockValue→playerDistance 排序 |
| 光照执行 | LightEngine | Native C++ | 9色棋盘格并行 BFS |
| 通信 | GpuGenRequestRing | 共享内存 | Java 写 → Native 读 (32B/slot) |
| 监控 | Frame Timing API | Native C++ | lastJobDurationUs / idleDurationUs / inflightCount |

### 3.2 整体架构图

```
 ╔══════════════════════ JAVA ════════════════════════╗
 ║  ChunkRequestSource (MC tick / 玩家移动)           ║
 ║      │                                             ║
 ║      ▼                                             ║
 ║  StatusAdvancer (extends FlowSched)                ║
 ║  per-chunk 状态机, 依赖检查, 自动推进              ║
 ║      │ (按阶段分发)                                ║
 ║      ├──→ Java Worker Pool + Lock Tokens           ║
 ║      │    (SURFACE / CARVERS / FEATURES)           ║
 ║      ├──→ AdaptiveBatchScheduler                   ║
 ║      │    查询 GPU 帧时序 → 决定提交时机           ║
 ║      │    BucketPriorityQueue → popBatch()         ║
 ║      │        │                                    ║
 ║      │        ▼ 写入 GpuGenRequest (32B)           ║
 ╠══════│════════╪════════════════════════════════════╣
 ║      │    [Ring Buffer 共享内存]                    ║
 ╠══════│════════╪════════════════════════════════════╣
 ║      │        ▼                                    ║
 ║      │   PrepThread: claimBatch → sort → build     ║
 ║      │   GpuThread:  Vulkan dispatch               ║
 ║      │   ReadbackThread: copy → mark COMPLETE      ║
 ║      │        │                                    ║
 ╠══════│════════╪════════════════════════════════════╣
 ║      │    [status 字段轮询]                        ║
 ╠══════│════════╪════════════════════════════════════╣
 ║      │        ▼                                    ║
 ║      ├──→ StatusAdvancer.onStageComplete(NOISE)    ║
 ║      │    更新邻居 neighborCounts → tryAdvance      ║
 ║      │                                             ║
 ║      └──→ LightBatchScheduler                      ║
 ║           邻居就绪检测 → crust_lightChunkBatch()   ║
 ╚════════════════════════════════════════════════════╝
```

---

## 4. 核心组件设计

### 4.1 StatusAdvancer — 状态推进器

TheSectionSystem 继承 FlowSched 的 `StatusAdvancingScheduler<SectionPos, SectionState, SectionGenContext, SectionHolder>`。
每个 chunk 维护 `currentStatus` 和 `targetStatus`。依赖满足时自动提交下一阶段任务。

```java
// TheSectionSystem 已有的 FlowSched 框架
class TheSectionSystem extends StatusAdvancingScheduler<...> {
    // 需要新增的字段
    private final int[] neighborCounts;    // 每 chunk × 每阶段 的已就绪邻居数
    private final int[] playerDistances;   // 每 chunk 到最近玩家的 Chebyshev 距离
    
    // FlowSched 回调: 阶段完成时
    @Override
    void onStageComplete(SectionPos pos, ChunkStatus completedStage) {
        // 通知所有依赖此 chunk 的邻居
        for (SectionPos neighbor : getDependentNeighbors(pos, completedStage)) {
            neighborCounts[neighbor][completedStage]++;
            tryAdvance(neighbor);
        }
        tryAdvance(pos); // 自身也可能可以推进
    }
    
    void tryAdvance(SectionPos pos) {
        ChunkStatus next = getNextStatus(pos);
        if (next == null || !dependenciesMet(pos, next)) return;
        dispatch(pos, next); // 提交到对应执行器
    }
}
```

### 4.2 Lock Token 机制 (借鉴 C2ME, Java 实现)

Java 阶段（SURFACE / CARVERS / FEATURES）可能跨 chunk 边界写入方块。
两个相邻 chunk 不能同时执行 FEATURES → 需要细粒度锁。

```java
enum LockUsage { WORLDGEN, LIGHTING }

record LockToken(long packedPos, LockUsage usage) {}

// 每个 chunk 位置 × 用途对应一个 ReentrantLock
class LockManager {
    private final ConcurrentHashMap<LockToken, ReentrantLock> locks = new ConcurrentHashMap<>();
    
    ReentrantLock getLock(int chunkX, int chunkZ, LockUsage usage) {
        long packed = ((long) chunkX << 32) | (chunkZ & 0xFFFFFFFFL);
        return locks.computeIfAbsent(new LockToken(packed, usage), k -> new ReentrantLock());
    }
}
```

**锁获取策略（同 C2ME ExecutorManager）：**

1. 任务尝试获取所有 lock tokens
2. 全部获取成功 → 立即执行
3. 有一个获取失败 → 释放已获取的，将任务挂到该 lock 的等待队列
4. lock 释放时 → 唤醒等待队列头部任务，重新尝试获取

**FEATURES 阶段 lock 范围：** r=1（锁定目标 chunk + 8邻居）
**LIGHT 阶段 lock 范围：** r=1（同上，但使用 LIGHTING 类型，与 WORLDGEN 不冲突）

### 4.3 GPU 自适应 Batch 调度器 (Java 实现)

#### 4.3.1 核心问题

GPU 三重缓冲意味着最多 3 个 frame 同时在飞行：

```
Frame A: [Readback] ← 完成后可重用
Frame B: [GPU执行中]
Frame C: [Prep中 或 空闲]
```

**不能一有空闲 frame 就立刻提交**：如果 Frame B 还要 4ms 才完成，而你在 T=0 就
把 Frame C 填了 10 个 chunk，后面 4ms 内涌入的 200 个 chunk 就只能等 Frame A 释放。

#### 4.3.2 提交窗口期机制

Java 通过查询 Native 帧时序 API 估算 GPU 状态，在合适时机提交。

**Native 提供的 3 个 C API：**

| API | 返回值 | 用途 |
|-----|--------|------|
| `crust_gpuGenGetLastJobDurationUs()` | 上一个 batch 的处理耗时 (μs) | 计算 EMA 帧时间 |
| `crust_gpuGenGetIdleDurationUs()` | 距上次 batch 完成的时间 (μs) | 估算当前帧进度 |
| `crust_gpuGenGetInflightCount()` | 已 claim 但未完成的 chunk 数 | 判断 GPU 空闲/饱和 |

**GPU 帧进度估算：**

```java
// 替代原 estimateGpuFrameProgress()
float estimateProgress() {
    long idleUs = crust_gpuGenGetIdleDurationUs();
    long lastJobUs = crust_gpuGenGetLastJobDurationUs();
    int inflight = (int) crust_gpuGenGetInflightCount();
    
    if (inflight == 0) return 1.0f;           // GPU 空闲，可立即提交
    if (lastJobUs == 0) return 0.0f;          // 无历史数据
    return Math.min(1.0f, (float) idleUs / lastJobUs);  // 0.0 ~ 1.0
}
```

```java
class AdaptiveBatchScheduler {
    // === 帧时间估算 (EMA) ===
    private float estimatedFrameMs = 5.0f;
    private static final float EMA_ALPHA = 0.3f;
    
    void onFrameComplete(long actualUs) {
        float actualMs = actualUs / 1000.0f;
        estimatedFrameMs = EMA_ALPHA * actualMs + (1 - EMA_ALPHA) * estimatedFrameMs;
    }
    
    // === 可调参数 ===
    float submitWindowRatio = 0.7f; // GPU帧进度达到70%时开始考虑提交
    float maxWaitMs = 8.0f;         // 硬超时
    float minWaitMs = 0.5f;         // 提交冷却
    int maxBatchSize = 256;         // 单 batch 上限
    int urgentThreshold = 128;      // 下游饥饿阈值
    
    // === 决策逻辑 ===
    BatchDecision decide() {
        float timeSinceSubmit = getTimeSinceLastSubmitMs();  // Java 端计时
        float gpuProgress = estimateProgress();               // 查询 native API
        int readyCount = bucketQueue.totalSize();             // Java 端队列
        int starvedCount = downstreamWaiting.get();           // Java 端计数器
        
        // 1. 紧急模式：下游严重饥饿
        if (starvedCount > urgentThreshold && readyCount > 0)
            return new BatchDecision(Math.min(readyCount, maxBatchSize), true);
        
        // 2. 硬超时
        if (timeSinceSubmit > maxWaitMs && readyCount > 0)
            return new BatchDecision(Math.min(readyCount, maxBatchSize), true);
        
        // 3. 冷却期
        if (timeSinceSubmit < minWaitMs)
            return new BatchDecision(0, false);
        
        // 4. 窗口期：GPU帧接近完成
        if (gpuProgress >= submitWindowRatio && readyCount > 0) {
            float remainingMs = estimatedFrameMs * (1.0f - gpuProgress);
            if (remainingMs < 1.0f || readyCount >= 64)
                return new BatchDecision(Math.min(readyCount, maxBatchSize), true);
        }
        
        // 5. 默认：不提交
        return new BatchDecision(0, false);
    }
}
```

**场景分析：**

| 场景 | readyCount | gpuProgress | starved | 行为 |
|------|-----------|-------------|---------|------|
| 传送到新区域 | 441 | any | 0→高 | 紧急/立即提交256 |
| 匀速行走 | 1-3 | 0.9+ | 低 | 窗口期提交 1-3 |
| 中等负载 | 30 | 0.5 | 20 | 等到 gpuProgress≥0.7 再提交 |
| GPU 空闲 | 5 | 1.0 (idle) | 0 | 立即提交 5 |

#### 4.3.3 GpuGenRequest 结构 (32B, 共享内存)

Java 通过 BucketPriorityQueue.popBatch() 取出 chunk，写入 Ring Buffer：

```
偏移   字段              类型       说明
─────────────────────────────────────────────────
0x00   chunkX            int32      Chunk X
0x04   chunkZ            int32      Chunk Z
0x08   sectionMask       uint32     需生成的 section 位遮罩
0x0C   beardifierMask    uint32     有 Beardifier 的 section 位遮罩
0x10   columnAddr        uint64     ChunkColumn* 句柄
0x18   requestId         uint16     请求 ID (Java 追踪用)
0x1A   priority          uint8      0=URGENT, 1=HIGH, 2=NORMAL, 3=LOW
0x1B   status            uint8      0=空, 1=待处理, 2=处理中, 3=完成, 4=错误
0x1C   playerDistance    uint16     到最近玩家的 Chebyshev 距离
0x1E   unlockValue       uint16     已完成 NOISE 的邻居数
```

**Native PrepThread 排序**：claim 到一批请求后，按 `priority ASC → unlockValue DESC → playerDistance ASC` 排序后再构建 GPU 任务。这是 native 内部行为，Java 无需感知。

#### 4.3.4 分桶优先级队列 (Java 实现)

**目标：** O(1) 入队，O(batch) 出队，无需全量排序。

```java
class BucketPriorityQueue {
    static final int BUCKET_COUNT = 8;
    
    // 桶定义:
    // Bucket 0: unlockValue >= 7  (即将解锁下游的 chunk，最高优先)
    // Bucket 1: unlockValue >= 5
    // Bucket 2: unlockValue >= 3
    // Bucket 3: unlockValue >= 1
    // Bucket 4: unlockValue == 0, playerDist < 8
    // Bucket 5: unlockValue == 0, playerDist < 16
    // Bucket 6: unlockValue == 0, playerDist < 32
    // Bucket 7: unlockValue == 0, playerDist >= 32 (最低优先)
    
    private final ArrayDeque<ChunkRequest>[] buckets;
    private final AtomicInteger totalSize = new AtomicInteger();
    
    // 可调阈值
    private final int[] unlockThresholds = {7, 5, 3, 1};
    private final int[] distThresholds = {8, 16, 32};
    
    int getBucket(int unlockValue, int playerDist) {
        for (int i = 0; i < 4; i++)
            if (unlockValue >= unlockThresholds[i]) return i;
        for (int i = 0; i < 3; i++)
            if (playerDist < distThresholds[i]) return 4 + i;
        return 7;
    }
    
    void push(ChunkRequest req) {  // O(1)
        int b = getBucket(req.unlockValue, req.playerDist);
        buckets[b].addLast(req);
        totalSize.incrementAndGet();
    }
    
    List<ChunkRequest> popBatch(int maxCount) {  // O(maxCount)
        var result = new ArrayList<ChunkRequest>(maxCount);
        for (int b = 0; b < BUCKET_COUNT && result.size() < maxCount; b++) {
            var bucket = buckets[b];
            while (!bucket.isEmpty() && result.size() < maxCount) {
                result.add(bucket.pollFirst());
                totalSize.decrementAndGet();
            }
        }
        return result;
    }
}
```

**unlockValue 计算 (Java 端)：**

```java
// 当 chunk 完成 NOISE 时
void onNoiseComplete(SectionPos pos) {
    // 更新自身 + 8邻居的 unlockValue
    for (SectionPos neighbor : getNeighbors(pos, 1)) {
        int count = 0;
        for (SectionPos nn : getNeighbors(neighbor, 1)) {
            if (getStatus(nn) >= NOISE) count++;
        }
        setUnlockValue(neighbor, count);
        // 如果 neighbor 在 noiseReadyQueue 中，需要重新分桶
        // 延迟策略: 标记旧条目无效 (generation stamp)，重新 push
    }
}
```

### 4.4 光照 Batch 调度 (Java 协调 + Native 执行)

光照使用现有的 9色棋盘格并行机制 (`crust_lightChunkBatch`, 已实现)。

**触发条件：** chunk 的 8 邻居都完成 INIT_LIGHT。

```java
class LightBatchScheduler {
    private final List<int[]> lightReadyQueue = new ArrayList<>();
    
    void onInitLightComplete(SectionPos pos) {
        // 检查自身和 8 邻居是否都可以做 LIGHT
        for (SectionPos target : concat(pos, getNeighbors(pos, 1))) {
            if (allNeighborsAtLeast(target, INIT_LIGHT)) {
                lightReadyQueue.add(new int[]{target.x(), target.z()});
            }
        }
    }
    
    void flush(int worldId) {
        if (lightReadyQueue.isEmpty()) return;
        int[] coords = flattenCoords(lightReadyQueue); // [x0,z0, x1,z1, ...]
        crust_lightChunkBatch(worldId, coords, lightReadyQueue.size());
        lightReadyQueue.clear();
    }
}
```

---

## 5. 数据流详解

### 5.1 单个 Chunk 的生命周期

```
1. MC tick 产生 chunk 请求 (targetStatus = FULL)
   └→ StatusAdvancer 创建 ChunkEntry

2. STRUCTURE_STARTS (r=0, 无依赖)
   └→ Java Worker Pool 执行
   └→ onStageComplete → 通知 r=8 范围的邻居

3. STRUCTURE_REFERENCES (需要 r=8 邻居都完成 STRUCT_STARTS)
   └→ 依赖满足后 → Java Worker Pool  

4. BIOMES (需要 r=8 邻居完成 STRUCT_STARTS)
   └→ 依赖满足后 → Java Worker Pool

5. NOISE (需要 r=1 邻居完成 BIOMES)
   └→ 进入 BucketPriorityQueue (GPU Ready Queue)
   └→ AdaptiveBatchScheduler 在合适时机提交 GPU batch
   └→ GPU 三重缓冲流水线执行
   └→ Readback 完成 → onStageComplete
   └→ 更新邻居的 unlockValue

6. SURFACE → CARVERS → FEATURES
   └→ Java Worker Pool + Lock Token (r=1)
   └→ 同一区域的 chunk 不并行，防止跨 chunk 写入冲突

7. INITIALIZE_LIGHT (r=0)
   └→ Native C++ 执行 per-section 光照初始化

8. LIGHT (需要 r=1 邻居完成 INIT_LIGHT)
   └→ LightBatchScheduler 收集就绪 chunk
   └→ 9色棋盘格并行 BFS 传播

9. SPAWN → FULL
   └→ 标记完成，chunk 可被玩家看到
```

### 5.2 流水线重叠示意

```
时间 →
GPU:   [Batch A Noise] [Batch B Noise] [Batch C Noise] ...
Java:        [A: Surface/Carvers/Features] [B: Surface/...] ...
Light:                  [A: Light batch]   [B: Light] ...

GPU 产出 Batch A → Java 处理 A 的同时 GPU 做 Batch B
Java 完成 A → Light 处理 A 的同时 Java 做 B，GPU 做 C
三级流水线完全重叠
```

---

## 6. 与 C2ME 的对比和借鉴

### 6.1 借鉴的核心概念

| C2ME 概念 | Crust 适配 |
|-----------|-----------|
| StatusAdvancingScheduler | TheSectionSystem 继承 FlowSched (Java) |
| Lock Token (WORLDGEN/LIGHTING) | Java ReentrantLock，防止 FEATURES 邻居冲突 |
| DynamicPriorityQueue (64级) | 8 桶 BucketPriorityQueue (Java)，GPU batch 无需 64 级 |
| Chebyshev 距离优先级 | playerDistance 写入 GpuGenRequest，native 排序时使用 |
| 批量合并优先级更新 | unlockValue 变化时延迟重分桶 (generation stamp) |
| Mid-tick chunk tasks | 借鉴：在 tick 中间检查和推进 chunk 状态 |
| SingleThreadExecutor (MPSC) | 调度协调线程使用 MPSC 队列 |

### 6.2 Crust 独有

| 特性 | 说明 |
|------|------|
| GPU Batch 调度 | C2ME 无 GPU，所有阶段都是 CPU per-chunk |
| 三重缓冲窗口期 | 基于帧时序 API (lastJobDurationUs + idleDurationUs) 的提交时机优化 |
| 自适应 batch 大小 | 无下限，根据压力和 GPU 状态动态决定 |
| 拓扑感知 batch 组装 | Java 端 BucketPriorityQueue + Native PrepThread 二级排序 |
| 9色棋盘格光照并行 | C2ME 光照是异步单线程 |
| Java↔Native 分层 | 调度决策在 Java，GPU/Light 执行在 Native，Ring Buffer 通信 |

---

## 7. 可调参数与 Telemetry

### 7.1 参数表

```java
class SchedulerTuning {
    // GPU Batch 调度
    float submitWindowRatio = 0.7f;   // GPU帧进度阈值
    float maxWaitMs = 8.0f;           // 硬超时
    float minWaitMs = 0.5f;           // 提交冷却
    int   maxBatchSize = 256;         // 单 batch 上限
    int   urgentThreshold = 128;      // 下游饥饿紧急阈值
    
    // 分桶阈值
    int[] bucketUnlockThresholds = {7, 5, 3, 1};
    int[] bucketDistThresholds   = {8, 16, 32};
    
    // EMA
    float emaAlpha = 0.3f;            // 帧时间平滑系数
    
    // Lock Token
    int   maxConcurrentFeatures = 0;  // 0 = 自动 (hw_threads - GPU线程数 - 2)
    
    // 光照
    int   lightBatchFlushInterval = 2; // 每N个GPU batch完成后flush一次光照
}
```

### 7.2 Telemetry（数据驱动迭代预留）

```java
class SchedulerTelemetry {
    // 每个 batch 记录
    record BatchRecord(
        int batchSize,
        float gpuTimeMs,       // 来自 crust_gpuGenGetLastJobDurationUs()
        int unlockedDownstream, // 此 batch 完成后解锁的下游 chunk 数
        float waitTimeMs        // 从就绪到提交的等待时间
    ) {}
    
    final List<BatchRecord> batchHistory = new ArrayList<>();
    
    // 聚合统计
    float avgBatchSize;
    float avgGpuFrameMs;
    float avgUnlockedPerBatch;     // 每批解锁效率 (越高越好)
    float avgDownstreamWaitMs;     // 下游平均等待时间 (越低越好)
    float pipelineUtilization;     // GPU利用率 (0~1)
    
    // 后续可实现 autoTune()：
    // - avgDownstreamWaitMs 高 → 降低 submitWindowRatio
    // - avgBatchSize 太小 → 增加 maxWaitMs
    // - pipelineUtilization 高 → 当前参数合适
}
```

---

## 8. 实现优先级

### Phase 0: Native 基础设施 ✅ 已完成
1. ✅ GpuGenRequest 结构扩展 — priority / playerDistance / unlockValue (32B)
2. ✅ PrepThread 优先级排序 — priority ASC → unlockValue DESC → playerDistance ASC
3. ✅ 帧时序查询 API — lastJobDurationUs / idleDurationUs / inflightCount
4. ✅ 旧代码清理 — 删除 VETaskSubmitter / CrustSchedulerThread / CompletionPoller / SectionQueue / SectionTaskClassifier

### Phase 1: 核心调度框架 (Java)
1. `StatusAdvancer` — neighborCounts 跟踪 + 依赖检查 + 自动推进
2. `AdaptiveBatchScheduler` — GPU batch 窗口期 + 自适应大小
3. `BucketPriorityQueue` — O(1) 入队的分桶队列

### Phase 2: 并行化 + 安全 (Java)
4. Lock Token 机制 — Java Worker Pool 的 per-chunk ReentrantLock
5. Java 阶段并行化 — SURFACE/CARVERS/FEATURES 多线程执行

### Phase 3: 光照集成 (Java 协调)
6. `LightBatchScheduler` — 邻居就绪检测 + crust_lightChunkBatch 触发
7. 端到端流水线 — GPU → Java → Light 三级重叠

### Phase 4: 调优
8. Telemetry 数据收集
9. 参数自动调优框架

---

## 9. 预估性能

| 配置 | 预计吞吐量 | 瓶颈 |
|------|-----------|------|
| 仅 GPU Noise | ~5000 chunks/s | GPU 计算 |
| GPU + Light 流水线 | ~4000-4500 chunks/s | 光照 BFS (CPU) |
| GPU + Java + Light 全管线 | 取决于 Java 阶段速度 | Java Features 并行度 |

**关键不确定性：** Java 阶段（Surface/Carvers/Features）的并行化上限未知。
C2ME 通过 lock token 实现了这些阶段的安全并行，但具体吞吐量取决于 JVM GC 
压力和 vanilla 代码的线程安全性。这部分需要实测数据。
