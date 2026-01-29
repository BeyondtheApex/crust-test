#!/usr/bin/env python3
"""
計算 Minecraft Aquifer 的 positionalRandomFactory 種子
與 Java RandomState 的計算邏輯完全一致
"""

import hashlib


def mixStafford13(z):
    """Java RandomSupport.mixStafford13"""
    z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & 0xFFFFFFFFFFFFFFFF
    z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & 0xFFFFFFFFFFFFFFFF
    return z ^ (z >> 31)


def rotl64(x, k):
    """64-bit left rotation"""
    return ((x << k) | (x >> (64 - k))) & 0xFFFFFFFFFFFFFFFF


def xoroshiro_next(lo, hi):
    """Xoroshiro128++ nextLong"""
    result = rotl64((lo + hi) & 0xFFFFFFFFFFFFFFFF, 17)
    result = (result + lo) & 0xFFFFFFFFFFFFFFFF

    hi ^= lo
    new_lo = rotl64(lo, 49) ^ hi ^ ((hi << 21) & 0xFFFFFFFFFFFFFFFF)
    new_hi = rotl64(hi, 28)

    return result, new_lo, new_hi


def compute_aquifer_seed(world_seed):
    """
    計算 Aquifer positionalRandomFactory 種子

    模擬 Java:
      this.random = settings.getRandomSource().newInstance(levelSeed).forkPositional()
      this.aquiferRandom = this.random.fromHashOf("minecraft:aquifer").forkPositional()
    """
    SILVER_RATIO_64 = 7640891576956012809
    GOLDEN_RATIO_64 = (-7046029254386353131) & 0xFFFFFFFFFFFFFFFF

    # Step 1: upgradeSeedTo128bit(levelSeed)
    i = world_seed ^ SILVER_RATIO_64
    j = (i + GOLDEN_RATIO_64) & 0xFFFFFFFFFFFFFFFF

    # mixed()
    seedLo_factory = mixStafford13(i)
    seedHi_factory = mixStafford13(j)

    print(f"Step 1 (forkPositional from worldSeed):")
    print(f"  factory seedLo = {seedLo_factory} (0x{seedLo_factory:016x})")
    print(f"  factory seedHi = {seedHi_factory} (0x{seedHi_factory:016x})")

    # Step 2: fromHashOf("minecraft:aquifer")
    h = hashlib.md5(b"minecraft:aquifer").digest()
    hash_lo = int.from_bytes(h[0:8], "big")
    hash_hi = int.from_bytes(h[8:16], "big")

    print(f"\nStep 2 (MD5 of 'minecraft:aquifer'):")
    print(f"  hash_lo = {hash_lo} (0x{hash_lo:016x})")
    print(f"  hash_hi = {hash_hi} (0x{hash_hi:016x})")

    # XOR
    xor_lo = (seedLo_factory ^ hash_lo) & 0xFFFFFFFFFFFFFFFF
    xor_hi = (seedHi_factory ^ hash_hi) & 0xFFFFFFFFFFFFFFFF

    print(f"\nStep 3 (XOR):")
    print(f"  xor_lo = {xor_lo} (0x{xor_lo:016x})")
    print(f"  xor_hi = {xor_hi} (0x{xor_hi:016x})")

    # Step 3: forkPositional - 調用 nextLong() 兩次
    s0_lo = xor_lo
    s0_hi = xor_hi

    # 如果都是 0，使用默認值
    if s0_lo == 0 and s0_hi == 0:
        s0_lo = (-7046029254386353131) & 0xFFFFFFFFFFFFFFFF
        s0_hi = 7640891576956012809

    r1, s1_lo, s1_hi = xoroshiro_next(s0_lo, s0_hi)
    r2, s2_lo, s2_hi = xoroshiro_next(s1_lo, s1_hi)

    print(f"\nStep 4 (forkPositional - two nextLong calls):")
    print(f"  result seedLo = {r1} (0x{r1:016x})")
    print(f"  result seedHi = {r2} (0x{r2:016x})")

    # 分割成 32 位
    loX = r1 & 0xFFFFFFFF
    loY = (r1 >> 32) & 0xFFFFFFFF
    hiX = r2 & 0xFFFFFFFF
    hiY = (r2 >> 32) & 0xFFFFFFFF

    print(f"\n=== Final Result (for BlockGenBlockIds) ===")
    print(f"factorySeedLoX = {loX}u;")
    print(f"factorySeedLoY = {loY}u;")
    print(f"factorySeedHiX = {hiX}u;")
    print(f"factorySeedHiY = {hiY}u;")

    return loX, loY, hiX, hiY


if __name__ == "__main__":
    import sys

    world_seed = int(sys.argv[1]) if len(sys.argv) > 1 else 12345
    print(f"Computing Aquifer seed for worldSeed = {world_seed}\n")
    compute_aquifer_seed(world_seed)
