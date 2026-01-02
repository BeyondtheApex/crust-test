"""
Crust API - 从 crust_api.h 自动生成 crust_api_c.h

这个脚本从 crust_api.h 中提取所有 C 兼容的内容，生成供 jextract 使用的纯 C 头文件。

用法:
    python generate_c_header.py
"""

import re
import os
from pathlib import Path

# 配置
SCRIPT_DIR = Path(__file__).parent
INPUT_FILE = SCRIPT_DIR / "include" / "crust_api.h"
OUTPUT_FILE = SCRIPT_DIR / "include" / "crust_api_c.h"

# 需要从 crust_core.h 提取的常量
CORE_CONSTANTS = """
/* 从 crust_core.h 提取的常量 */
#define CRUST_SECTION_SIZE 16
#define CRUST_SECTION_VOLUME 4096
#define CRUST_AIR_BLOCK_ID 0

/* Section 对象大小 (64 字节) */
#define CRUST_SECTION_OBJECT_SIZE 64

/* SectionData 大小 (12416 字节) */
#define CRUST_SECTION_DATA_SIZE 12416

/* Section 对象内偏移量 */
#define CRUST_SECTION_OFFSET_LOD_HEADER         0x00
#define CRUST_SECTION_OFFSET_DOMINANT_BLOCK     0x00
#define CRUST_SECTION_OFFSET_NON_EMPTY_COUNT    0x02
#define CRUST_SECTION_OFFSET_TICKING_COUNT      0x04
#define CRUST_SECTION_OFFSET_FLUID_COUNT        0x06
#define CRUST_SECTION_OFFSET_STATE              0x0C
#define CRUST_SECTION_OFFSET_FLAGS              0x0D
#define CRUST_SECTION_OFFSET_BIOME_PALETTE_SIZE 0x0E
#define CRUST_SECTION_OFFSET_DATA_HANDLE        0x10
#define CRUST_SECTION_OFFSET_VERSION            0x14
#define CRUST_SECTION_OFFSET_DOMINANT_BIOME     0x18
#define CRUST_SECTION_OFFSET_UNIFIED_COMPLEX_ID 0x1C

/* SectionData 内偏移量 */
#define CRUST_SECTIONDATA_OFFSET_STATE          0x00
#define CRUST_SECTIONDATA_OFFSET_BIOME_PALETTE  0x02
#define CRUST_SECTIONDATA_OFFSET_VERSION        0x18
#define CRUST_SECTIONDATA_OFFSET_BIOME_INDICES  0x20
#define CRUST_SECTIONDATA_OFFSET_BIOME_PALETTE_DATA 0x60
#define CRUST_SECTIONDATA_OFFSET_BLOCK_DATA     0x80
#define CRUST_SECTIONDATA_OFFSET_BLOCK_LIGHT    0x2080
#define CRUST_SECTIONDATA_OFFSET_SKY_LIGHT      0x2880

/* SectionState 枚举 */
#define CRUST_STATE_EMPTY     0
#define CRUST_STATE_UNIFORM   1
#define CRUST_STATE_LOD_ONLY  2
#define CRUST_STATE_INFLATED  3
"""

# 头文件模板
HEADER_TEMPLATE = """/**
 * Crust API - 纯 C 头文件 (自动生成，供 jextract 使用)
 * 
 * 此文件由 generate_c_header.py 自动生成，请勿手动修改！
 * 源文件: crust_api.h
 * 
 * 生成命令: python generate_c_header.py
 */

#ifndef CRUST_API_C_H
#define CRUST_API_C_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* 导出宏 */
#ifdef _WIN32
    #ifdef CRUST_EXPORTS
        #define CRUST_API __declspec(dllexport)
    #else
        #define CRUST_API __declspec(dllimport)
    #endif
#else
    #define CRUST_API __attribute__((visibility("default")))
#endif

{constants}

{content}

#endif /* CRUST_API_C_H */
"""


def extract_c_content(cpp_content: str) -> str:
    """从 C++ 头文件内容中提取 C 兼容部分"""
    
    lines = cpp_content.split('\n')
    output_lines = []
    in_extern_c = False
    in_enum = False
    in_struct = False
    in_function_decl = False  # 跟踪多行函数声明
    skip_block = False
    skip_until_endif = False
    
    for i, line in enumerate(lines):
        stripped = line.strip()
        
        # 跳过 include crust_core.h
        if '#include "crust_core.h"' in line:
            continue
        
        # 跳过 #ifndef CRUST_API_H 等头部保护
        if stripped.startswith('#ifndef CRUST_API_H') or stripped.startswith('#define CRUST_API_H'):
            continue
        if stripped == '#endif // CRUST_API_H':
            continue
        
        # 检测 extern "C" 块
        if 'extern "C"' in line:
            in_extern_c = True
            continue
        
        # 检测 #ifdef __cplusplus ... #endif 块
        if stripped == '#ifdef __cplusplus':
            skip_until_endif = True
            continue
        if skip_until_endif:
            if stripped == '#endif':
                skip_until_endif = False
            continue
        
        # 跳过 constexpr (在 namespace 外)
        if stripped.startswith('constexpr'):
            continue
        
        # 跳过 namespace
        if stripped.startswith('namespace'):
            skip_block = True
            continue
        if skip_block:
            if stripped == '}':
                skip_block = False
            continue
        
        # 跳过纯 C++ 构造
        if 'class ' in stripped or 'template' in stripped:
            continue
        
        # 跟踪多行函数声明
        if in_function_decl:
            output_lines.append(line)
            if stripped.endswith(';'):
                in_function_decl = False
            continue
        
        # 检测 enum/struct 开始
        if 'typedef enum' in line or ('enum ' in stripped and not stripped.startswith('//')):
            in_enum = True
        if 'typedef struct' in line or ('struct ' in stripped and '{' in stripped):
            in_struct = True
        
        # 保留 enum/struct 内容
        if in_enum or in_struct:
            output_lines.append(line)
            if stripped.endswith(';') and ('}' in line):
                in_enum = False
                in_struct = False
            continue
        
        # 检测多行函数声明开始
        if stripped.startswith('CRUST_API') and not stripped.endswith(';'):
            output_lines.append(line)
            in_function_decl = True
            continue
        
        # 保留 typedef, CRUST_API 函数, 宏定义, 注释
        if (stripped.startswith('typedef') or 
            stripped.startswith('CRUST_API') or
            stripped.startswith('#define') or
            stripped.startswith('#pragma') or
            stripped.startswith('//') or
            stripped.startswith('/*') or
            stripped.startswith('*') or
            stripped.startswith('*/') or
            stripped == ''):
            output_lines.append(line)
    
    return '\n'.join(output_lines)


def expand_includes(content: str, base_dir: Path) -> str:
    """递归展开 #include 指令，只处理本地头文件"""
    include_pattern = re.compile(r'#include\s+"([^"]+)"')
    
    def replace_include(match):
        include_path = match.group(1)
        # 跳过 crust_core.h (已处理)
        if include_path == 'crust_core.h':
            return ''
        
        full_path = base_dir / include_path
        if full_path.exists():
            print(f"  展开 include: {include_path}")
            with open(full_path, 'r', encoding='utf-8') as f:
                return f.read()
        return match.group(0)  # 保留原始 include
    
    return include_pattern.sub(replace_include, content)


def main():
    print(f"Reading: {INPUT_FILE}")
    
    with open(INPUT_FILE, 'r', encoding='utf-8') as f:
        cpp_content = f.read()
    
    # 展开本地 include
    include_dir = SCRIPT_DIR / "include"
    cpp_content = expand_includes(cpp_content, include_dir)
    
    # 提取 C 内容
    c_content = extract_c_content(cpp_content)
    
    # 生成最终文件
    output = HEADER_TEMPLATE.format(
        constants=CORE_CONSTANTS,
        content=c_content
    )
    
    # 清理多余空行
    output = re.sub(r'\n{3,}', '\n\n', output)
    
    print(f"Writing: {OUTPUT_FILE}")
    with open(OUTPUT_FILE, 'w', encoding='utf-8') as f:
        f.write(output)
    
    print("Done!")
    
    # 统计
    func_count = len(re.findall(r'CRUST_API\s+\w+', output))
    print(f"Extracted {func_count} CRUST_API functions/types")


if __name__ == '__main__':
    main()
