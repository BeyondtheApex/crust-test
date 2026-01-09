#!/usr/bin/env python3
"""
将 TTF 字体文件转换为 C++ 头文件（编译时嵌入）

用法: python embed_font.py <input.ttf> <output.h> [variable_name]

输出格式:
    - 字体数据作为 constexpr unsigned char 数组
    - 包含字体大小常量
"""

import sys
import os

def embed_font(input_path: str, output_path: str, var_name: str = "embedded_font"):
    """将字体文件转换为 C++ 头文件"""
    
    # 读取字体文件
    with open(input_path, 'rb') as f:
        data = f.read()
    
    font_size = len(data)
    
    # 生成头文件
    header_guard = f"CRUST_GUI_EMBEDDED_{var_name.upper()}_H"
    
    with open(output_path, 'w', encoding='utf-8') as f:
        f.write(f"// 自动生成 - 不要手动编辑\n")
        f.write(f"// 源文件: {os.path.basename(input_path)}\n")
        f.write(f"// 大小: {font_size} bytes\n")
        f.write(f"\n")
        f.write(f"#ifndef {header_guard}\n")
        f.write(f"#define {header_guard}\n")
        f.write(f"\n")
        f.write(f"#include <cstddef>\n")
        f.write(f"\n")
        f.write(f"namespace crust {{\n")
        f.write(f"namespace gui {{\n")
        f.write(f"\n")
        f.write(f"// 嵌入的字体数据\n")
        f.write(f"constexpr size_t {var_name}_size = {font_size};\n")
        f.write(f"\n")
        f.write(f"// 字体二进制数据\n")
        f.write(f"alignas(16) constexpr unsigned char {var_name}_data[] = {{\n")
        
        # 每行 16 个字节
        bytes_per_line = 16
        for i in range(0, font_size, bytes_per_line):
            chunk = data[i:i+bytes_per_line]
            hex_values = ', '.join(f'0x{b:02x}' for b in chunk)
            f.write(f"    {hex_values},\n")
        
        f.write(f"}};\n")
        f.write(f"\n")
        f.write(f"}} // namespace gui\n")
        f.write(f"}} // namespace crust\n")
        f.write(f"\n")
        f.write(f"#endif // {header_guard}\n")
    
    print(f"Generated {output_path}")
    print(f"  Font size: {font_size} bytes")
    print(f"  Variable: crust::gui::{var_name}_data")

def main():
    if len(sys.argv) < 3:
        print("Usage: python embed_font.py <input.ttf> <output.h> [variable_name]")
        sys.exit(1)
    
    input_path = sys.argv[1]
    output_path = sys.argv[2]
    var_name = sys.argv[3] if len(sys.argv) > 3 else "embedded_font"
    
    if not os.path.exists(input_path):
        print(f"Error: Input file not found: {input_path}")
        sys.exit(1)
    
    embed_font(input_path, output_path, var_name)

if __name__ == "__main__":
    main()
