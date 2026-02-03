#!/usr/bin/env python3
import struct
import os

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


def parse_ir(filename):
    with open(filename, "rb") as f:
        header = struct.unpack("<IIIIIIII", f.read(32))
        magic, version, node_count, _, _, _, root_index, _ = header
        if magic != 0x52494443:
            return None, None, None

        f.seek(112)
        nodes = []
        for i in range(node_count):
            node_data = f.read(48)
            if len(node_data) < 48:
                break
            node_type = node_data[0]
            children = struct.unpack("<IIII", node_data[4:20])
            nodes.append(
                {
                    "type": node_type,
                    "children": [
                        c for c in children if c != 0xFFFFFFFF and c < node_count
                    ],
                }
            )
        return nodes, root_index, node_count


def find_interp_info(nodes, root_idx):
    interp_nodes = [(i, n) for i, n in enumerate(nodes) if n["type"] == 40]
    root_type = NODE_TYPES.get(nodes[root_idx]["type"], "?")

    # Build parent map
    parents = {}
    for i, n in enumerate(nodes):
        for c in n["children"]:
            if c not in parents:
                parents[c] = []
            parents[c].append(i)

    return interp_nodes, root_type, parents, root_idx


def print_tree(nodes, idx, parents, depth=0, max_depth=4, prefix=""):
    if depth > max_depth:
        return
    node = nodes[idx]
    type_name = NODE_TYPES.get(node["type"], f"?{node['type']}")
    marker = "**INTERP**" if node["type"] == 40 else ""
    print(f"{prefix}[{idx}] {type_name} {marker}")

    for i, child in enumerate(node["children"]):
        is_last = i == len(node["children"]) - 1
        child_prefix = prefix + ("    " if is_last else "│   ")
        connector = "└── " if is_last else "├── "
        print(f"{prefix}{connector}", end="")
        print_tree(nodes, child, parents, depth + 1, max_depth, child_prefix)


def main():
    base_path = "run/crust_dumps/ir_export"

    # Detailed tree for finalDensity
    path = os.path.join(base_path, "finalDensity.bin")
    nodes, root_idx, node_count = parse_ir(path)
    if nodes:
        print("=== finalDensity IR Tree (top 6 levels) ===\n")
        print_tree(nodes, root_idx, {}, 0, 6, "")


if __name__ == "__main__":
    main()
