#!/usr/bin/env python3
"""
驗證 C++ 和 GLSL std430 結構體的對齊和大小匹配

GLSL std430 規則:
- 標量 (int, uint, float): 4 bytes 對齊, 4 bytes 大小
- vec2, ivec2, uvec2: 8 bytes 對齊, 8 bytes 大小
- vec3, ivec3, uvec3: 16 bytes 對齊, 12 bytes 大小 (佔用 16 bytes 空間)
- vec4, ivec4, uvec4: 16 bytes 對齊, 16 bytes 大小
- 標量陣列 [N]: 每個元素 16 bytes 對齊 (除非在結構體內)
- 結構體內的陣列: 元素按自然對齊排列
- 結構體: 最大成員對齊的倍數
"""

from dataclasses import dataclass
from typing import List, Tuple


@dataclass
class Field:
    name: str
    cpp_type: str
    glsl_type: str
    count: int = 1  # 陣列長度，1 = 非陣列


def calc_std430_size(fields: List[Field]) -> Tuple[int, List[Tuple[str, int, int]]]:
    """
    計算 std430 結構體的大小和每個成員的偏移量

    Returns:
        (total_size, [(field_name, offset, size), ...])
    """
    # std430 基本類型大小和對齊
    type_info = {
        # (size, alignment)
        "int": (4, 4),
        "uint": (4, 4),
        "float": (4, 4),
        "ivec2": (8, 8),
        "uvec2": (8, 8),
        "vec2": (8, 8),
        "ivec3": (12, 16),
        "uvec3": (12, 16),
        "vec3": (12, 16),
        "ivec4": (16, 16),
        "uvec4": (16, 16),
        "vec4": (16, 16),
    }

    offset = 0
    max_align = 4  # 結構體對齊至少為 4
    layout = []

    for field in fields:
        glsl_type = field.glsl_type
        count = field.count

        if glsl_type in type_info:
            elem_size, elem_align = type_info[glsl_type]
        elif (
            glsl_type.startswith("int[")
            or glsl_type.startswith("uint[")
            or glsl_type.startswith("float[")
        ):
            # 標量陣列在結構體內按自然對齊排列
            elem_size = 4
            elem_align = 4
        else:
            raise ValueError(f"Unknown GLSL type: {glsl_type}")

        # 對齊到元素對齊要求
        if offset % elem_align != 0:
            padding = elem_align - (offset % elem_align)
            offset += padding

        field_offset = offset

        if count > 1:
            # 陣列: 總大小 = count * elem_size
            field_size = count * elem_size
        else:
            field_size = elem_size

        layout.append((field.name, field_offset, field_size))
        offset += field_size
        max_align = max(max_align, elem_align)

    # 結構體對齊到最大成員對齊
    if offset % max_align != 0:
        offset = ((offset + max_align - 1) // max_align) * max_align

    return offset, layout


def verify_aquifer_grid_task():
    """驗證 AquiferGridTask 結構"""
    print("=" * 60)
    print("AquiferGridTask (C++ 聲稱 112 bytes)")
    print("=" * 60)

    fields = [
        # Group 1: 16 bytes
        Field("columnIdx", "uint32_t", "uint"),
        Field("chunkX", "int32_t", "int"),
        Field("chunkZ", "int32_t", "int"),
        Field("gridPointCount", "uint32_t", "uint"),
        # Group 2: 16 bytes
        Field("minGridY", "int32_t", "int"),
        Field("maxGridY", "int32_t", "int"),
        Field("gridOutputOffset", "uint32_t", "uint"),
        Field("sectionMask", "uint32_t", "uint"),
        # Group 3: 16 bytes (int[4])
        Field("regionSlots", "int32_t[4]", "int", 4),
        # Group 4-5: 32 bytes (int[8])
        Field("regionBaseChunks", "int32_t[8]", "int", 8),
        # Group 6: 16 bytes
        Field("absIntX", "int32_t", "int"),
        Field("absIntY", "int32_t", "int"),
        Field("absIntZ", "int32_t", "int"),
        Field("_padInt", "int32_t", "int"),
        # Group 7: 16 bytes
        Field("absFracX", "float", "float"),
        Field("absFracY", "float", "float"),
        Field("absFracZ", "float", "float"),
        Field("_padFrac", "float", "float"),
    ]

    total_size, layout = calc_std430_size(fields)

    print("\nGLSL std430 布局:")
    for name, offset, size in layout:
        print(f"  offset {offset:3d}: {name:20s} ({size} bytes)")

    print(f"\n總大小: {total_size} bytes")

    expected = 112
    if total_size == expected:
        print(f"✅ 匹配 C++ 聲稱的 {expected} bytes")
    else:
        print(f"❌ 不匹配! C++ 聲稱 {expected} bytes, 計算得 {total_size} bytes")

    return total_size == expected


def verify_aquifer_grid_point():
    """驗證 AquiferGridPoint 結構"""
    print("\n" + "=" * 60)
    print("AquiferGridPoint (C++ 聲稱 32 bytes)")
    print("=" * 60)

    fields = [
        Field("centerX", "int32_t", "int"),
        Field("centerY", "int32_t", "int"),
        Field("centerZ", "int32_t", "int"),
        Field("fluidLevel", "int32_t", "int"),
        Field("fluidType", "uint32_t", "uint"),
        Field("gridX", "uint32_t", "uint"),
        Field("gridY", "uint32_t", "uint"),
        Field("gridZ", "uint32_t", "uint"),
    ]

    total_size, layout = calc_std430_size(fields)

    print("\nGLSL std430 布局:")
    for name, offset, size in layout:
        print(f"  offset {offset:3d}: {name:20s} ({size} bytes)")

    print(f"\n總大小: {total_size} bytes")

    expected = 32
    if total_size == expected:
        print(f"✅ 匹配 C++ 聲稱的 {expected} bytes")
    else:
        print(f"❌ 不匹配! C++ 聲稱 {expected} bytes, 計算得 {total_size} bytes")

    return total_size == expected


def verify_fluid_status():
    """驗證 FluidStatus 結構"""
    print("\n" + "=" * 60)
    print("FluidStatus")
    print("=" * 60)

    fields = [
        Field("fluidLevel", "int32_t", "int"),
        Field("fluidType", "uint32_t", "uint"),
    ]

    total_size, layout = calc_std430_size(fields)

    print("\nGLSL std430 布局:")
    for name, offset, size in layout:
        print(f"  offset {offset:3d}: {name:20s} ({size} bytes)")

    print(f"\n總大小: {total_size} bytes")

    return True  # 無 C++ 對應聲稱


def verify_region_pool_constants():
    """驗證 Region Pool 常量計算"""
    print("\n" + "=" * 60)
    print("Region Pool 常量驗證")
    print("=" * 60)

    # 配置參數
    CHUNKS_PER_REGION = 16
    SURFACE_HEIGHTS_PER_CHUNK = 16
    SKIP_SAMPLING_Y_PER_CHUNK = 1
    points_per_noise = 25

    def calc_region_layout(noise_count, custom_noise_count=0):
        """計算 Region Pool 布局"""
        total_noise = noise_count + custom_noise_count
        floats_per_chunk = total_noise * points_per_noise
        floats_per_region = CHUNKS_PER_REGION * floats_per_chunk

        cache2d_bytes = floats_per_region * 4
        surface_bytes = CHUNKS_PER_REGION * SURFACE_HEIGHTS_PER_CHUNK * 2  # int16
        skip_sampling_bytes = CHUNKS_PER_REGION * SKIP_SAMPLING_Y_PER_CHUNK * 4  # int32

        skip_sampling_offset = ((cache2d_bytes + surface_bytes + 3) // 4) * 4
        total_bytes = (
            (cache2d_bytes + surface_bytes + skip_sampling_bytes + 3) // 4
        ) * 4

        return {
            "total_noise": total_noise,
            "floats_per_chunk": floats_per_chunk,
            "floats_per_region": floats_per_region,
            "cache2d_bytes": cache2d_bytes,
            "surface_bytes": surface_bytes,
            "skip_sampling_bytes": skip_sampling_bytes,
            "skip_sampling_offset": skip_sampling_offset,
            "total_bytes": total_bytes,
            "slot_size_uints": total_bytes // 4,
            "skip_sampling_offset_uints": skip_sampling_offset // 4,
        }

    # 標準配置 (11 內置噪聲 + 0 自定義)
    print("\n標準配置 (builtin=11, custom=0):")
    layout_std = calc_region_layout(11, 0)
    for k, v in layout_std.items():
        print(f"  {k} = {v}")

    # 擴展配置 (11 內置 + 15 自定義，與 Phase 3 實際值)
    print("\n擴展配置 (builtin=11, custom=15 = Phase 3 實際):")
    layout_ext = calc_region_layout(11, 15)
    for k, v in layout_ext.items():
        print(f"  {k} = {v}")

    # 舊的錯誤配置
    print("\n舊的錯誤配置 (noise_count=3):")
    layout_old = calc_region_layout(3, 0)
    for k, v in layout_old.items():
        print(f"  {k} = {v}")

    # Phase 3 生成的 shader 中的值
    print("\n" + "-" * 40)
    print("Phase 3 shader 實際值 (phase3_block_gen_shader.glsl):")
    print("  REGION_FLOATS_PER_CHUNK = 650")
    print("  REGION_FLOATS_PER_REGION = 10400")
    print("  REGION_SLOT_SIZE_UINTS = 10544")

    # 反推 Phase 3 的噪聲配置
    phase3_floats_per_chunk = 650
    phase3_noise_count = phase3_floats_per_chunk // points_per_noise
    print(f"\n反推 Phase 3 noise_count = {phase3_noise_count} (650/25)")
    print(f"  = 11 builtin + {phase3_noise_count - 11} custom")

    return True


def main():
    print("GLSL std430 結構體對齊驗證")
    print("=" * 60)

    all_pass = True

    all_pass &= verify_aquifer_grid_task()
    all_pass &= verify_aquifer_grid_point()
    verify_fluid_status()
    verify_region_pool_constants()

    print("\n" + "=" * 60)
    if all_pass:
        print("✅ 所有結構體驗證通過!")
    else:
        print("❌ 存在結構體大小不匹配!")
    print("=" * 60)

    return 0 if all_pass else 1


if __name__ == "__main__":
    exit(main())
