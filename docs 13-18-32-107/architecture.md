# Crust GPU 地形生成系統架構

## 1. 系統總覽架構

```mermaid
flowchart TB
    subgraph Input["輸入層"]
        MC["Minecraft JSON<br/>DensityFunction IR"]
        Seed["世界種子"]
        ChunkReq["Chunk 請求"]
    end
    
    subgraph Compiler["IR 編譯器"]
        Parser["JSON 解析器"]
        IRBuilder["DensityIR 構建"]
        Analyzer["IR 分析器<br/>(Cache2D/3D 識別)"]
        GLSLGen["GLSL 代碼生成"]
    end
    
    subgraph Scheduler["調度系統"]
        RegionMgr["Region 管理器"]
        PoolAlloc["Pool Slot 分配"]
        DepCalc["依賴計算"]
        BatchOrg["批次組織"]
    end
    
    subgraph Executor["GPU 執行器"]
        VE["VE 執行器<br/>(Vertical Existence)"]
        Section["Section 執行器"]
        Phase1["Phase 1: Interp Cache"]
        Phase2["Phase 2: Density"]
        Phase3["Phase 3: Block Gen"]
    end
    
    subgraph Memory["GPU 記憶體"]
        RegionPool["Region Pool<br/>(Cache2D + Heights)"]
        DensitySSBO["Density SSBO"]
        InterpCache["Interp Cache SSBO"]
        BlockOutput["Block Output SSBO"]
    end
    
    subgraph Output["輸出層"]
        SectionData["SectionData<br/>(4096 blocks)"]
        Biome["Biome 數據"]
    end
    
    MC --> Parser --> IRBuilder --> Analyzer --> GLSLGen
    Seed --> VE
    ChunkReq --> RegionMgr --> PoolAlloc --> DepCalc --> BatchOrg
    
    BatchOrg --> VE
    VE --> RegionPool
    BatchOrg --> Section
    
    Section --> Phase1 --> InterpCache
    Phase1 --> Phase2
    RegionPool --> Phase2
    Phase2 --> DensitySSBO
    
    DensitySSBO --> Phase3
    RegionPool --> Phase3
    InterpCache --> Phase3
    Phase3 --> BlockOutput --> SectionData
    Phase3 --> Biome
```

## 2. IR 類型與緩存分析

```mermaid
flowchart LR
    subgraph IRTypes["DensityFunction IR 類型"]
        direction TB
        Noise["噪聲節點<br/>NormalNoise<br/>ShiftedNoise"]
        Math["數學節點<br/>Add/Mul/Clamp"]
        Spline["Spline 節點<br/>多點插值"]
        Cache["緩存標記<br/>Cache2D/3D/Once"]
        Climate["Climate 參數<br/>Temperature<br/>Humidity<br/>Continents..."]
    end
    
    subgraph CacheAnalysis["緩存分析"]
        direction TB
        C2D["Cache2D 識別<br/>只依賴 X/Z"]
        C3D["Cache3D 識別<br/>依賴 X/Y/Z"]
        COnce["CacheOnce<br/>單點緩存"]
    end
    
    subgraph Precompute["預計算分配"]
        direction TB
        VEPhase["VE 階段<br/>(26 種 2D 噪聲)"]
        Phase1Comp["Phase 1<br/>(3D 角點緩存)"]
        Phase2Comp["Phase 2<br/>(實時計算)"]
    end
    
    Noise --> C2D & C3D
    Cache --> C2D & C3D & COnce
    Climate --> C2D
    
    C2D --> VEPhase
    C3D --> Phase1Comp
    COnce --> Phase2Comp
```

## 3. Region Pool 記憶體布局

```mermaid
flowchart TB
    subgraph RegionSlot["Region Slot (10544 floats = 42176 bytes)"]
        direction LR
        
        subgraph Cache2D["Cache2D 區域 (10400 floats)"]
            direction TB
            C0["Chunk 0<br/>650 floats"]
            C1["Chunk 1<br/>650 floats"]
            C15["Chunk 15<br/>650 floats"]
            C0 --- C1
            C1 -.- C15
        end
        
        subgraph Heights["Surface Heights (128 uint32)"]
            H["256 × int16<br/>(packed)"]
        end
        
        subgraph Skip["SkipSamplingY (16 uint32)"]
            S["16 × int32<br/>(per chunk)"]
        end
        
        Cache2D --> Heights --> Skip
    end
    
    subgraph ChunkLayout["單 Chunk Cache2D (650 floats)"]
        direction TB
        N0["Noise 0: 25 pts"]
        N1["Noise 1: 25 pts"]
        N25["Noise 25: 25 pts"]
        N0 --- N1
        N1 -.- N25
    end
    
    subgraph NoiseTypes["噪聲類型 (0-25)"]
        direction LR
        Builtin["內建 0-10<br/>Temperature<br/>Humidity<br/>Continents<br/>Erosion<br/>Weirdness<br/>..."]
        Custom["自定義 11-25<br/>Depth<br/>Offset<br/>Factor<br/>Jaggedness<br/>..."]
    end
```

## 4. GPU 執行流水線

```mermaid
flowchart TB
    subgraph VEStage["VE 階段 (Region 級別)"]
        direction LR
        VEIn["Region 請求<br/>(4×4 Chunks)"]
        VEComp["計算 256 線程"]
        VEOut["輸出到<br/>Region Pool"]
        
        VEIn --> VEComp --> VEOut
        
        subgraph VEWork["VE 工作內容"]
            VE1["Cache2D 計算<br/>(26種 × 25點 × 16Chunk)"]
            VE2["Surface Heights<br/>(16 × 16 × 16)"]
            VE3["SkipSamplingY<br/>(16 Chunks)"]
        end
    end
    
    subgraph Phase1Stage["Phase 1: Interp Cache (Section 級別)"]
        direction LR
        P1In["Section 座標"]
        P1Comp["計算 3D 角點<br/>(5×5×5 grid)"]
        P1Out["Interp Cache SSBO"]
        
        P1In --> P1Comp --> P1Out
    end
    
    subgraph Phase2Stage["Phase 2: Density (Section 級別)"]
        direction LR
        P2In["Push Constants<br/>(座標+Region Slot)"]
        P2Read["讀取 Cache2D<br/>Region Pool"]
        P2Comp["計算 Density<br/>75 採樣點"]
        P2Out["Density SSBO"]
        
        P2In --> P2Read --> P2Comp --> P2Out
    end
    
    subgraph Phase3Stage["Phase 3: Block Gen (Section 級別)"]
        direction LR
        P3In["Section Params<br/>(4 Region Slots)"]
        P3Read["讀取 Density<br/>+ Cache2D"]
        P3Dec["方塊決策<br/>Aquifer/Ore/Surface"]
        P3Out["Block Output<br/>(4096 blocks)"]
        
        P3In --> P3Read --> P3Dec --> P3Out
    end
    
    VEStage --> Phase1Stage --> Phase2Stage --> Phase3Stage
```

## 5. 數據流與偏移計算

```mermaid
flowchart LR
    subgraph Coords["座標系統"]
        World["世界座標<br/>(blockX, blockZ)"]
        Chunk["Chunk 座標<br/>(chunkX = blockX >> 4)"]
        Region["Region 座標<br/>(regionX = chunkX >> 2)"]
        Local["Region 內局部<br/>(localX = chunkX & 3)"]
    end
    
    World --> Chunk --> Region --> Local
    
    subgraph Offset["偏移計算"]
        SlotBase["slotBase = regionSlot × 10544"]
        ChunkOff["chunkOffset = (localZ × 4 + localX) × 650"]
        NoiseOff["noiseOffset = noiseType × 25 + pz × 5 + px"]
        Final["finalOffset = slotBase + chunkOffset + noiseOffset"]
    end
    
    Local --> ChunkOff
    SlotBase --> Final
    ChunkOff --> Final
    NoiseOff --> Final
```

## 6. IR 編譯流程

```mermaid
flowchart TB
    subgraph Parse["解析階段"]
        JSON["JSON 輸入"]
        Load["載入 DensityFunction"]
        Build["構建 DensityIR 樹"]
    end
    
    subgraph Analysis["分析階段"]
        Traverse["遍歷 IR 樹"]
        Identify["識別緩存節點"]
        
        subgraph CacheTypes["緩存類型判定"]
            Check2D{"只依賴 X/Z?"}
            Check3D{"依賴 Y?"}
            MarkC2D["標記 Cache2D"]
            MarkC3D["標記 Cache3D"]
            MarkOnce["標記 CacheOnce"]
        end
        
        Traverse --> Identify --> Check2D
        Check2D -->|是| MarkC2D
        Check2D -->|否| Check3D
        Check3D -->|是| MarkC3D
        Check3D -->|否| MarkOnce
    end
    
    subgraph SlotAssign["槽位分配"]
        Builtin["內建噪聲<br/>0-10 (固定)"]
        Custom["自定義噪聲<br/>11+ (動態分配)"]
        SlotMap["建立 SlotMap<br/>(IR Node -> Slot ID)"]
    end
    
    subgraph CodeGen["代碼生成"]
        GenVE["生成 VE Shader<br/>Cache2D 計算"]
        GenP1["生成 Phase1 Shader<br/>Interp Cache"]
        GenP2["生成 Phase2 Shader<br/>Density 計算"]
        GenP3["生成 Phase3 Shader<br/>Block 決策"]
    end
    
    JSON --> Load --> Build --> Traverse
    MarkC2D & MarkC3D & MarkOnce --> SlotAssign
    Builtin --> SlotMap
    Custom --> SlotMap
    SlotMap --> GenVE & GenP1 & GenP2 & GenP3
```

## 7. 調度與依賴管理

```mermaid
flowchart TB
    subgraph Request["請求處理"]
        ChunkList["Chunk 列表"]
        GroupByReg["按 Region 分組"]
        CalcDep["計算區域依賴<br/>(Aquifer: dx∈[-3,+1])"]
    end
    
    subgraph Pool["Region Pool 管理"]
        LRU["LRU 淘汰策略"]
        AllocSlot["分配 Slot"]
        EvictOld["淘汰舊 Region"]
        
        subgraph PoolState["Pool 狀態"]
            Active["活躍 Slots"]
            Free["空閒 Slots"]
            SlotTable["Slot 映射表<br/>RegionPos -> SlotID"]
        end
    end
    
    subgraph Batch["批次組織"]
        VEBatch["VE 批次<br/>(N Regions)"]
        SectionBatch["Section 批次<br/>(M Sections)"]
        
        subgraph Ordering["執行順序"]
            O1["1. VE 預計算"]
            O2["2. Phase 1 角點"]
            O3["3. Phase 2 密度"]
            O4["4. Phase 3 方塊"]
        end
    end
    
    ChunkList --> GroupByReg --> CalcDep
    CalcDep --> AllocSlot
    LRU --> EvictOld --> Free
    Free --> AllocSlot --> Active
    AllocSlot --> SlotTable
    
    SlotTable --> VEBatch --> SectionBatch
    SectionBatch --> O1 --> O2 --> O3 --> O4
```

## 8. Push Constants 與 UBO 結構

```mermaid
flowchart LR
    subgraph Phase2Push["Phase 2 Push Constants (64 bytes)"]
        direction TB
        P2A["sectionWorldPos<br/>(ivec4: xyz + sectionIndex)"]
        P2B["absInt<br/>(ivec4: xyz + regionSlotIndex)"]
        P2C["absFrac<br/>(vec4: xyz + chunkLocalIdx)"]
        P2D["outputInfo<br/>(uvec4: outputSectionIndex + pad)"]
    end
    
    subgraph Phase3UBO["Phase 3 Section Params UBO"]
        direction TB
        P3A["sectionWorld X/Y/Z"]
        P3B["taskType, seaLevel"]
        P3C["minWorldY, maxWorldY"]
        P3D["currentChunk X/Z"]
        P3E["regionSlots[4]<br/>(ivec4)"]
        P3F["regionBaseChunks[8]<br/>(2 × ivec4)"]
    end
```

## 9. Shader 間數據傳遞

```mermaid
sequenceDiagram
    participant CPU
    participant VE as VE Shader
    participant Pool as Region Pool
    participant P1 as Phase 1
    participant P2 as Phase 2
    participant P3 as Phase 3
    participant Out as Output Buffer
    
    CPU->>VE: Region 請求 (regionX, regionZ, slot)
    VE->>Pool: 寫入 Cache2D (26種 × 25點 × 16Chunk)
    VE->>Pool: 寫入 Surface Heights (256 int16)
    VE->>Pool: 寫入 SkipSamplingY (16 int32)
    VE->>CPU: 返回 VE 結果 (lightweightResult)
    
    CPU->>P1: Section 座標 + Interp Cache 節點
    P1->>P1: 計算 3D 角點緩存 (5×5×5)
    
    CPU->>P2: Push Constants (座標 + regionSlot + chunkLocalIdx)
    P2->>Pool: 讀取 Cache2D 數據
    P2->>P2: 計算 Density (75 點)
    P2->>P2: 寫入 Density SSBO
    
    CPU->>P3: UBO (4 Region Slots + Base Coords)
    P3->>Pool: 讀取 Cache2D (跨 Region)
    P3->>P3: 讀取 Density SSBO
    P3->>P3: 方塊決策 (Aquifer/Ore/Surface)
    P3->>Out: 寫入 Block IDs (4096 × uint16)
```

## 10. 常量對照表

| 常量名 | 值 | 說明 |
|--------|------|------|
| REGION_SIZE | 4 | 每個 Region 4×4 Chunks |
| CHUNKS_PER_REGION | 16 | 16 Chunks per Region |
| FLOATS_PER_CHUNK | 650 | 26 noises × 25 points |
| REGION_SLOT_FLOATS | 10544 | 10400 + 128 + 16 |
| SURFACE_HEIGHTS | 256 | 16 chunks × 16 points |
| SKIP_SAMPLING_Y | 16 | 16 chunks × 1 int32 |
| CACHE2D_POINTS | 25 | 5×5 grid per chunk |
| BUILTIN_NOISES | 11 | 7 standard + 4 large |
| CUSTOM_NOISES | 15 | 動態分配 |
| TOTAL_NOISES | 26 | 11 + 15 |

## 11. 文件職責對照

| 文件 | 職責 |
|------|------|
| ir_compiler.cpp | IR 解析、分析、GLSL 生成 |
| VerticalExistenceGpuExecutor.cpp | VE 預計算執行 |
| SectionGpuExecutor.cpp | Section 三階段執行 |
| SectionSchedulingHelper.cpp | 區域依賴計算 |
| GpuRegionCache2DPool.cpp | Region Pool 管理 |
| ve_classify_shader.glsl | VE 計算 shader |
| density_shader.glsl | Phase 2 密度 shader |
| phase3_block_gen_shader.glsl | Phase 3 方塊 shader |
