#!/usr/bin/env python3
import struct
import sys
import os

# Node type enum from density_ir.h
NODE_TYPES = {
    0: "Constant",
    1: "YClampedGradient",
    2: "Noise",
    3: "BlendAlpha",
    4: "BlendOffset",
    5: "EndIsland",
    10: "Abs",
    11: "Square",
    12: "Cube",
    13: "HalfNegative",
    14: "QuarterNegative",
    15: "Squeeze",
    16: "Clamp",
    20: "Add",
    21: "Mul",
    22: "Min",
    23: "Max",
    30: "RangeChoice",
    31: "Spline",
    32: "ShiftedNoise",
    33: "Shift",
    34: "ShiftA",
    35: "ShiftB",
    36: "WeirdScaled",
    37: "BlendDensity",
    38: "BlendedNoise",
    40: "Interpolated",
    41: "FlatCache",
    42: "Cache2D",
    43: "CacheOnce",
    44: "CacheAllInCell",
    50: "Beardifier",
    51: "Reference",
    60: "FindTopSurface",
}


def parse_ir_detailed(filename):
    """Parse IR file and return detailed node information"""
    with open(filename, "rb") as f:
        header_data = f.read(112)
        if len(header_data) < 112:
            return None

        (
            magic,
            version,
            node_count,
            noise_count,
            spline_count,
            spline_point_count,
            root_index,
            noise_data_offset,
        ) = struct.unpack("<IIIIIIII", header_data[:32])

        if magic != 0x52494443:
            return None

        # Read nodes (48 bytes each, not 64!)
        f.seek(112)
        nodes = []
        for i in range(node_count):
            node_data = f.read(48)  # IRNode is 48 bytes
            if len(node_data) < 48:
                break
            node_type = node_data[0]
            noise_type_hint = node_data[1]
            # Parse children (4 uint32 at offset 4-20)
            children = struct.unpack("<IIII", node_data[4:20])
            nodes.append(
                {
                    "type": node_type,
                    "type_name": NODE_TYPES.get(node_type, f"Unknown({node_type})"),
                    "noise_hint": noise_type_hint,
                    "children": [
                        c for c in children if c != 0xFFFFFFFF and c < node_count
                    ],
                }
            )

        return {
            "version": version,
            "nodes": nodes,
            "noise_count": noise_count,
            "root_index": root_index,
        }


NOISE_HINTS = {
    0: "TEMPERATURE",
    1: "HUMIDITY",
    2: "CONTINENTALNESS",
    3: "EROSION",
    4: "RIDGES",
    5: "SHIFT_X",
    6: "SHIFT_Z",
    255: "UNKNOWN",
}


def print_cache_structure(name, ir_data):
    """Print the structure of FlatCache/Cache2D nodes"""
    if not ir_data:
        return

    nodes = ir_data["nodes"]
    cache_nodes = []

    for i, node in enumerate(nodes):
        if node["type"] in [41, 42]:  # FlatCache or Cache2D
            cache_nodes.append((i, node))

    if not cache_nodes:
        return

    print(f"\n{name}:")
    print(
        f"  Total nodes: {len(nodes)}, Root: {ir_data['root_index']}, Noise: {ir_data['noise_count']}"
    )

    for idx, node in cache_nodes:
        hint = NOISE_HINTS.get(node["noise_hint"], f"?{node['noise_hint']}")
        print(
            f"  [{idx}] {node['type_name']} (hint={hint}) -> children: {node['children']}"
        )
        # Print child chain (2 levels)
        for child_idx in node["children"]:
            if child_idx < len(nodes):
                child = nodes[child_idx]
                child_hint = NOISE_HINTS.get(child.get("noise_hint", 255), "")
                print(
                    f"      [{child_idx}] {child['type_name']}{(' hint='+child_hint) if child['type'] in [41,42] else ''}"
                )
                for grandchild_idx in child["children"]:
                    if grandchild_idx < len(nodes):
                        grandchild = nodes[grandchild_idx]
                        print(f"          [{grandchild_idx}] {grandchild['type_name']}")


def main():
    base_path = "run/crust_dumps/ir_export"
    files = [
        "continents",
        "erosion",
        "depth",
        "ridges",
        "temperature",
        "vegetation",
        "finalDensity",
        "preliminarySurfaceLevel",
    ]

    for name in files:
        path = os.path.join(base_path, f"{name}.bin")
        if os.path.exists(path):
            ir_data = parse_ir_detailed(path)
            print_cache_structure(name, ir_data)


if __name__ == "__main__":
    main()

if __name__ == "__main__":
    main()
