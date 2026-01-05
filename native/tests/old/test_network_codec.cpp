#include <gtest/gtest.h>
#include "io/VarInt.h"
#include "io/BitStorage.h"
#include "io/NetworkPalette.h"
#include "crust_api.h"
#include <vector>
#include <random>
#include <cstring>

using namespace crust::io;

// ============================================================================
// VarInt 测试
// ============================================================================

class VarIntTest : public ::testing::Test {};

TEST_F(VarIntTest, SmallPositiveValues) {
    uint8_t buffer[5];
    
    // 0
    EXPECT_EQ(1, VarInt::write(buffer, 5, 0));
    EXPECT_EQ(0, buffer[0]);
    int32_t result;
    EXPECT_EQ(1, VarInt::read(buffer, 5, result));
    EXPECT_EQ(0, result);
    
    // 127
    EXPECT_EQ(1, VarInt::write(buffer, 5, 127));
    EXPECT_EQ(127, buffer[0]);
    EXPECT_EQ(1, VarInt::read(buffer, 5, result));
    EXPECT_EQ(127, result);
}

TEST_F(VarIntTest, MultiByteValues) {
    uint8_t buffer[5];
    int32_t result;
    
    // 128 (需要2字节)
    EXPECT_EQ(2, VarInt::write(buffer, 5, 128));
    EXPECT_EQ(2, VarInt::read(buffer, 5, result));
    EXPECT_EQ(128, result);
    
    // 255
    EXPECT_EQ(2, VarInt::write(buffer, 5, 255));
    EXPECT_EQ(2, VarInt::read(buffer, 5, result));
    EXPECT_EQ(255, result);
    
    // 2097151 (3字节)
    EXPECT_EQ(3, VarInt::write(buffer, 5, 2097151));
    EXPECT_EQ(3, VarInt::read(buffer, 5, result));
    EXPECT_EQ(2097151, result);
}

TEST_F(VarIntTest, NegativeValues) {
    uint8_t buffer[5];
    int32_t result;
    
    // -1
    EXPECT_EQ(5, VarInt::write(buffer, 5, -1));
    EXPECT_EQ(5, VarInt::read(buffer, 5, result));
    EXPECT_EQ(-1, result);
    
    // -128
    EXPECT_EQ(5, VarInt::write(buffer, 5, -128));
    EXPECT_EQ(5, VarInt::read(buffer, 5, result));
    EXPECT_EQ(-128, result);
}

TEST_F(VarIntTest, ByteSizeCalculation) {
    EXPECT_EQ(1, VarInt::getByteSize(0));
    EXPECT_EQ(1, VarInt::getByteSize(127));
    EXPECT_EQ(2, VarInt::getByteSize(128));
    EXPECT_EQ(2, VarInt::getByteSize(16383));
    EXPECT_EQ(3, VarInt::getByteSize(16384));
    EXPECT_EQ(5, VarInt::getByteSize(-1));
}

// ============================================================================
// BitStorage 测试
// ============================================================================

class BitStorageTest : public ::testing::Test {};

TEST_F(BitStorageTest, BasicSetGet) {
    BitStorage storage(4, 16);  // 4 bits, 16 values
    
    storage.set(0, 5);
    storage.set(1, 10);
    storage.set(15, 15);
    
    EXPECT_EQ(5, storage.get(0));
    EXPECT_EQ(10, storage.get(1));
    EXPECT_EQ(15, storage.get(15));
}

TEST_F(BitStorageTest, ValuesPerLong) {
    // 4 bits: 64/4 = 16 values per long
    BitStorage storage4(4, 64);
    EXPECT_EQ(4, storage4.getDataSize());  // 64 / 16 = 4 longs
    
    // 5 bits: 64/5 = 12 values per long
    BitStorage storage5(5, 64);
    EXPECT_EQ(6, storage5.getDataSize());  // ceil(64 / 12) = 6 longs
    
    // 15 bits: 64/15 = 4 values per long
    BitStorage storage15(15, 64);
    EXPECT_EQ(16, storage15.getDataSize());  // ceil(64 / 4) = 16 longs
}

TEST_F(BitStorageTest, NonCrossingBoundary) {
    // 验证值不会跨越 long 边界
    BitStorage storage(5, 100);  // 5 bits, 12 values per long
    
    // 设置所有位置的值
    for (int i = 0; i < 100; ++i) {
        storage.set(i, i % 32);  // max 5-bit value = 31
    }
    
    // 验证所有值
    for (int i = 0; i < 100; ++i) {
        EXPECT_EQ(i % 32, storage.get(i)) << "Failed at index " << i;
    }
}

TEST_F(BitStorageTest, FillAndExtract) {
    std::vector<int32_t> values(4096);
    for (int i = 0; i < 4096; ++i) {
        values[i] = i % 100;  // 需要 7 bits
    }
    
    BitStorage storage(7, 4096);
    storage.fill(values.data());
    
    std::vector<int32_t> extracted(4096);
    storage.extract(extracted.data());
    
    for (int i = 0; i < 4096; ++i) {
        EXPECT_EQ(values[i], extracted[i]) << "Mismatch at index " << i;
    }
}

// ============================================================================
// PalettedContainerCodec 测试
// ============================================================================

class PalettedContainerTest : public ::testing::Test {};

TEST_F(PalettedContainerTest, SingleValueOptimization) {
    // 所有值相同应使用 SINGLE_VALUE 策略
    std::vector<int32_t> values(4096, 42);
    
    std::vector<uint8_t> buffer(1024);
    ByteBuffer buf(buffer.data(), buffer.size());
    
    int encoded = PalettedContainerCodec::encode(buf, values.data(), 
                                                  ContainerStrategy::SECTION_STATES);
    EXPECT_GT(encoded, 0);
    EXPECT_LT(encoded, 20);  // 单值应该很小
    
    // 解码
    buf.setPosition(0);
    std::vector<int32_t> decoded(4096);
    int decodedBytes = PalettedContainerCodec::decode(buf, decoded.data(),
                                                       ContainerStrategy::SECTION_STATES);
    EXPECT_EQ(encoded, decodedBytes);
    
    for (int i = 0; i < 4096; ++i) {
        EXPECT_EQ(42, decoded[i]);
    }
}

TEST_F(PalettedContainerTest, LinearPalette) {
    // 2-16个不同值应使用 LINEAR 策略
    std::vector<int32_t> values(4096);
    for (int i = 0; i < 4096; ++i) {
        values[i] = i % 8;  // 8 different values
    }
    
    std::vector<uint8_t> buffer(8192);
    ByteBuffer buf(buffer.data(), buffer.size());
    
    int encoded = PalettedContainerCodec::encode(buf, values.data(),
                                                  ContainerStrategy::SECTION_STATES);
    EXPECT_GT(encoded, 0);
    
    buf.setPosition(0);
    std::vector<int32_t> decoded(4096);
    int decodedBytes = PalettedContainerCodec::decode(buf, decoded.data(),
                                                       ContainerStrategy::SECTION_STATES);
    EXPECT_EQ(encoded, decodedBytes);
    
    for (int i = 0; i < 4096; ++i) {
        EXPECT_EQ(values[i], decoded[i]) << "Mismatch at index " << i;
    }
}

TEST_F(PalettedContainerTest, BiomePalette) {
    // 测试生物群系调色板 (64个值)
    std::vector<int32_t> biomes(64);
    for (int i = 0; i < 64; ++i) {
        biomes[i] = i % 10;  // 10 different biomes
    }
    
    std::vector<uint8_t> buffer(1024);
    ByteBuffer buf(buffer.data(), buffer.size());
    
    int encoded = PalettedContainerCodec::encode(buf, biomes.data(),
                                                  ContainerStrategy::SECTION_BIOMES);
    EXPECT_GT(encoded, 0);
    
    buf.setPosition(0);
    std::vector<int32_t> decoded(64);
    int decodedBytes = PalettedContainerCodec::decode(buf, decoded.data(),
                                                       ContainerStrategy::SECTION_BIOMES);
    EXPECT_EQ(encoded, decodedBytes);
    
    for (int i = 0; i < 64; ++i) {
        EXPECT_EQ(biomes[i], decoded[i]);
    }
}

// ============================================================================
// C API 测试
// ============================================================================

class NetworkCodecCAPITest : public ::testing::Test {};

TEST_F(NetworkCodecCAPITest, SectionEncodeDecode) {
    std::vector<int32_t> blocks(4096);
    std::vector<int32_t> biomes(64);
    
    for (int i = 0; i < 4096; ++i) blocks[i] = i % 20;
    for (int i = 0; i < 64; ++i) biomes[i] = i % 3;
    
    std::vector<uint8_t> buffer(16384);
    
    int encoded = crust_encodeSectionNetwork(
        buffer.data(), buffer.size(),
        4096 - 205,  // 非空方块数
        blocks.data(), biomes.data());
    EXPECT_GT(encoded, 0);
    
    int16_t decodedCount;
    std::vector<int32_t> decodedBlocks(4096);
    std::vector<int32_t> decodedBiomes(64);
    
    int decoded = crust_decodeSectionNetwork(
        buffer.data(), encoded,
        &decodedCount, decodedBlocks.data(), decodedBiomes.data());
    EXPECT_EQ(encoded, decoded);
    
    for (int i = 0; i < 4096; ++i) {
        EXPECT_EQ(blocks[i], decodedBlocks[i]);
    }
    for (int i = 0; i < 64; ++i) {
        EXPECT_EQ(biomes[i], decodedBiomes[i]);
    }
}

TEST_F(NetworkCodecCAPITest, VarIntAPI) {
    uint8_t buffer[5];
    
    int written = crust_writeVarInt(buffer, 5, 300);
    EXPECT_EQ(2, written);
    
    int32_t value;
    int read = crust_readVarInt(buffer, 5, &value);
    EXPECT_EQ(2, read);
    EXPECT_EQ(300, value);
    
    EXPECT_EQ(2, crust_getVarIntSize(300));
}
