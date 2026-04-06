#pragma once

#include "io/NetworkPalette.h"
#include "memory/SectionData.h"
#include "section/Section.h"
#include <cstdint>

namespace crust {

// 前向声明
class SectionDataPool;

namespace io {

/**
 * Section 直接编解码器
 * 
 * 直接操作 C++ Section 数据结构，无需通过 Java 中转
 * 
 * 编码流程: Section (C++ native) → Network bytes (Minecraft protocol)
 * 解码流程: Network bytes → Section (C++ native)
 * 
 * ID 说明：
 * - C++ 使用 uint16_t 存储方块状态 ID
 * - 网络协议使用 int32_t（但实际上方块状态数量 < 65536）
 * - 两者是相同的 ID，只是类型不同，直接转换即可
 */
class SectionDirectCodec {
public:
    /**
     * 编码 Section 到网络格式
     * 
     * @param buffer 输出缓冲区
     * @param section Section 指针（将自动 inflate 如果需要）
     * @param pool SectionDataPool 引用（从 World::getContext() 获取）
     * @return 写入的字节数，失败返回 -1
     */
    static int encode(ByteBuffer& buffer, Section* section, SectionDataPool& pool);
    
    /**
     * 从网络格式解码到 Section
     * 
     * @param buffer 输入缓冲区
     * @param section Section 指针（将自动 inflate）
     * @param pool SectionDataPool 引用（从 World::getContext() 获取）
     * @return 读取的字节数，失败返回 -1
     */
    static int decode(ByteBuffer& buffer, Section* section, SectionDataPool& pool);
    
    /**
     * 编码 SectionData 到网络格式（更底层）
     * 
     * @param buffer 输出缓冲区
     * @param data SectionData 指针
     * @return 写入的字节数，失败返回 -1
     */
    static int encodeData(ByteBuffer& buffer, const SectionData* data);
    
    /**
     * 从网络格式解码到 SectionData
     * 
     * @param buffer 输入缓冲区
     * @param data SectionData 指针
     * @return 读取的字节数，失败返回 -1
     */
    static int decodeData(ByteBuffer& buffer, SectionData* data);
    
    /**
     * 计算编码后的大小
     * 
     * @param section Section 指针
     * @param pool SectionDataPool 引用（从 World::getContext() 获取）
     * @return 编码后的字节数
     */
    static int calculateEncodedSize(Section* section, SectionDataPool& pool);
    
    /**
     * 计算 SectionData 编码后的大小
     */
    static int calculateEncodedSizeData(const SectionData* data);

    // ========================================================================
    // Biome-only 编码 (用于 ClientboundChunksBiomesPacket)
    // ========================================================================

    /**
     * 仅编码 biome 数据到网络格式 (不含 blocks/nonEmptyBlockCount)
     */
    static int encodeBiomesOnly(ByteBuffer& buffer, Section* section, SectionDataPool& pool);

    /**
     * 计算 biome 编码后的大小
     */
    static int calculateBiomesEncodedSize(Section* section, SectionDataPool& pool);

private:
    /**
     * 编码 biome 数据（从本地调色板格式到网络 PalettedContainer）
     */
    static int encodeBiomes(ByteBuffer& buffer, const SectionHeader& header);
    
    /**
     * 解码 biome 数据
     */
    static int decodeBiomes(ByteBuffer& buffer, SectionHeader& header);
};

/**
 * 光照直接编解码器
 * 
 * C++ 中光照已经是 nibble array 格式，可以直接使用
 */
class LightDirectCodec {
public:
    /**
     * 获取 Section 的 block light 数据指针
     * 
     * 数据已经是 2048 字节 nibble array 格式，可直接发送
     */
    static const uint8_t* getBlockLightData(const SectionData* data);
    
    /**
     * 获取 Section 的 sky light 数据指针
     */
    static const uint8_t* getSkyLightData(const SectionData* data);
    
    /**
     * 写入 block light 数据
     */
    static void setBlockLightData(SectionData* data, const uint8_t* lightData);
    
    /**
     * 写入 sky light 数据
     */
    static void setSkyLightData(SectionData* data, const uint8_t* lightData);
};

} // namespace io
} // namespace crust
