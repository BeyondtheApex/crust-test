package com.beyondtheapex.crust.mc.hook;

import com.beyondtheapex.crust.bridge.native_bridge.CrustChunk;
import com.beyondtheapex.crust.mc.api.ICrustSection;
import com.beyondtheapex.crust.mc.core.SectionCore;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.LevelChunkSection;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.lang.foreign.MemorySegment;

/**
 * ChunkStatusHook — ChunkStatusTasks 的 ASM 钩子
 *
 * <p>在 FEATURES 阶段入口处：
 * <ol>
 *   <li>调用 C++ rescanColumnCounters 重算所有 Section 的 LOD 计数器</li>
 *   <li>关闭 bulkMode，切换回 native downcall 路径</li>
 *   <li>同步 C++ 计数器到 Java 字段（hasOnlyAir 等需要正确值）</li>
 * </ol>
 * 这保证 primeHeightmaps / FEATURES 装饰物放置看到正确的方块数据和计数器。
 */
public final class ChunkStatusHook {

    private static final Logger LOGGER = LoggerFactory.getLogger(ChunkStatusHook.class);

    private ChunkStatusHook() {}

    /**
     * 在 generateFeatures() HEAD 注入，primeHeightmaps 之前调用。
     *
     * @param chunk 正在进入 FEATURES 阶段的 ChunkAccess（通常是 ProtoChunk）
     */
    public static void onBeforeFeatures(ChunkAccess chunk) {
        if (chunk == null) return;

        LevelChunkSection[] sections = chunk.getSections();
        if (sections == null || sections.length == 0) return;

        // 获取 columnPtr（从第一个 bound section）
        MemorySegment columnPtr = null;
        for (LevelChunkSection section : sections) {
            if (section instanceof ICrustSection cs && cs.ba_crust$isBound()) {
                SectionCore core = ((SectionHook.SectionCoreHolder) section).ba_crust$getCore();
                if (core != null) {
                    // 通过 core 的 getter 获取 columnPtr
                    int[] coords = cs.ba_crust$getCoords();
                    if (coords != null) {
                        columnPtr = core.getColumnPtr();
                        break;
                    }
                }
            }
        }

        // 1. C++ rescan: 重算所有 Section 的 LOD 计数器
        if (columnPtr != null) {
            CrustChunk.rescanColumnCounters(columnPtr);
        }

        // 2. 关闭 bulkMode + 同步计数器到 Java
        for (LevelChunkSection section : sections) {
            if (section instanceof ICrustSection cs && cs.ba_crust$isBound()) {
                if (cs.ba_crust$isBulkMode()) {
                    cs.ba_crust$setBulkMode(false);
                }
                // 同步 C++ 计数器到 Java 字段 (nonEmptyBlockCount 等)
                cs.ba_crust$syncCountersFromCore();
            }
        }
    }
}
