#!/usr/bin/env python3
"""
驗證 GLSL 的 Xoroshiro128++ 實現是否與 Java 精確匹配

Java 算法 (Xoroshiro128PlusPlus.java):
    public long nextLong() {
        long i = this.seedLo;
        long j = this.seedHi;
        long k = Long.rotateLeft(i + j, 17) + i;
        j ^= i;
        this.seedLo = Long.rotateLeft(i, 49) ^ j ^ j << 21;
        this.seedHi = Long.rotateLeft(j, 28);
        return k;
    }

Java XoroshiroRandomSource.nextFloat():
    return (float)this.nextBits(24) * 5.9604645E-8F;

nextBits(bits):
    return this.randomNumberGenerator.nextLong() >>> 64 - bits;

所以 nextFloat = (nextLong() >>> 40) * 5.9604645E-8f
"""

import struct

# 模擬 64 位無符號運算
MASK64 = (1 << 64) - 1


def rotl64(x, k):
    """64 位左旋轉"""
    return ((x << k) | (x >> (64 - k))) & MASK64


def add64(a, b):
    """64 位加法 (無符號)"""
    return (a + b) & MASK64


def xoroshiro_next_long(state):
    """
    Xoroshiro128++ nextLong
    state = [seedLo, seedHi]
    Returns (result, new_state)
    """
    lo, hi = state

    # result = rotl(lo + hi, 17) + lo
    result = add64(rotl64(add64(lo, hi), 17), lo)

    # hi ^= lo
    hi = hi ^ lo

    # new_lo = rotl(lo, 49) ^ hi ^ (hi << 21)
    new_lo = rotl64(lo, 49) ^ hi ^ ((hi << 21) & MASK64)

    # new_hi = rotl(hi, 28)
    new_hi = rotl64(hi, 28)

    return result, [new_lo, new_hi]


def xoroshiro_next_float(state):
    """
    XoroshiroRandomSource.nextFloat()
    """
    result, new_state = xoroshiro_next_long(state)
    # >>> 40 取高 24 位
    bits = result >> 40
    return bits * 5.9604645e-8, new_state


# ============================================================================
# 模擬 GLSL 實現 (使用兩個 32 位整數表示 64 位)
# ============================================================================

MASK32 = (1 << 32) - 1


def uvec2_to_long(uvec2):
    """uvec2 (lo, hi) -> 64 位整數"""
    return uvec2[0] | (uvec2[1] << 32)


def long_to_uvec2(val):
    """64 位整數 -> uvec2 (lo, hi)"""
    return [val & MASK32, (val >> 32) & MASK32]


def glsl_add64(a, b):
    """GLSL 64 位加法 (使用 uvec2)"""
    lo = (a[0] + b[0]) & MASK32
    carry = 1 if lo < a[0] else 0
    hi = (a[1] + b[1] + carry) & MASK32
    return [lo, hi]


def glsl_xor64(a, b):
    """GLSL 64 位 XOR"""
    return [a[0] ^ b[0], a[1] ^ b[1]]


def glsl_shl64(a, shift):
    """GLSL 64 位左移"""
    if shift == 0:
        return a.copy()
    if shift >= 32:
        return [0, (a[0] << (shift - 32)) & MASK32]
    hi = ((a[1] << shift) | (a[0] >> (32 - shift))) & MASK32
    lo = (a[0] << shift) & MASK32
    return [lo, hi]


def glsl_shr64(a, shift):
    """GLSL 64 位邏輯右移（無符號）"""
    if shift == 0:
        return a.copy()
    if shift >= 32:
        return [(a[1] >> (shift - 32)) & MASK32, 0]
    lo = ((a[0] >> shift) | (a[1] << (32 - shift))) & MASK32
    hi = (a[1] >> shift) & MASK32
    return [lo, hi]


def glsl_sar64(a, shift):
    """GLSL 64 位算術右移（有符號）- 負數時高位補 1"""
    if shift == 0:
        return a.copy()

    # 檢查符號位 (最高位)
    negative = (a[1] & 0x80000000) != 0

    if shift >= 64:
        return [MASK32, MASK32] if negative else [0, 0]

    if shift >= 32:
        lo = (a[1] >> (shift - 32)) & MASK32
        hi = MASK32 if negative else 0
        # 對低位部分也需要符號擴展
        if negative and shift > 32:
            lo |= (MASK32 << (64 - shift)) & MASK32
        return [lo, hi]

    # shift < 32
    lo = ((a[0] >> shift) | (a[1] << (32 - shift))) & MASK32
    hi = (a[1] >> shift) & MASK32
    # 如果是負數，高位補 1
    if negative:
        hi |= (MASK32 << (32 - shift)) & MASK32
    return [lo, hi]


def glsl_rotl64(a, k):
    """GLSL 64 位左旋轉"""
    left = glsl_shl64(a, k)
    right = glsl_shr64(a, 64 - k)
    return [left[0] | right[0], left[1] | right[1]]


def glsl_xoroshiro_next_long(state):
    """
    GLSL 版本的 Xoroshiro128++ nextLong
    state = [[s0_lo, s0_hi], [s1_lo, s1_hi]]
    """
    s0 = state[0].copy()
    s1 = state[1].copy()

    # result = rotl(s0 + s1, 17) + s0
    sum_val = glsl_add64(s0, s1)
    rotated = glsl_rotl64(sum_val, 17)
    result = glsl_add64(rotated, s0)

    # s1 ^= s0
    s1 = glsl_xor64(s1, s0)

    # s0 = rotl(s0, 49) ^ s1 ^ (s1 << 21)
    s0_rot = glsl_rotl64(s0, 49)
    s1_shl = glsl_shl64(s1, 21)
    new_s0 = glsl_xor64(glsl_xor64(s0_rot, s1), s1_shl)

    # s1 = rotl(s1, 28)
    new_s1 = glsl_rotl64(s1, 28)

    return result, [new_s0, new_s1]


def glsl_xoroshiro_next_float(state):
    """GLSL 版本的 nextFloat"""
    result, new_state = glsl_xoroshiro_next_long(state)
    # >>> 40 等於 >> 40 (無符號)
    # 高 24 位 = (result.y >> 8)
    bits = result[1] >> 8
    return bits * 5.9604645e-8, new_state


# ============================================================================
# Mth.getSeed 驗證
# ============================================================================


def java_mth_get_seed(x, y, z):
    """
    Java Mth.getSeed 完整 64 位實現
    long i = x * 3129871 ^ z * 116129781L ^ y;
    i = i * i * 42317861L + i * 11L;
    return i >> 16;
    """

    # 注意: Java 的 long 是有符號 64 位，Python int 是無限精度
    # 需要模擬 64 位溢出
    def to_signed64(val):
        val = val & MASK64
        if val >= (1 << 63):
            val -= 1 << 64
        return val

    def to_unsigned64(val):
        return val & MASK64

    # x * 3129871 (32 位乘法，結果可能是 64 位)
    term_x = x * 3129871
    # z * 116129781L (64 位乘法)
    term_z = z * 116129781

    i = term_x ^ term_z ^ y
    i = to_signed64(i)  # 模擬 Java long 溢出

    # i * i * 42317861L + i * 11L
    i_squared = to_signed64(i * i)
    result = to_signed64(i_squared * 42317861 + i * 11)

    # >> 16 (算術右移)
    return result >> 16


def glsl_mth_get_seed(x, y, z):
    """
    GLSL 版本的 Mth.getSeed (使用 uvec2 模擬 64 位)
    """

    def sign_extend_64(val):
        """將 int 符號擴展到 uvec2"""
        if val < 0:
            return [val & MASK32, MASK32]  # 負數高位全 1
        return [val & MASK32, 0]

    def mul64_const(a, b):
        """64 位乘以 32 位常數"""
        # 分塊乘法
        a_lo = a[0] & 0xFFFF
        a_lo_hi = (a[0] >> 16) & 0xFFFF
        b_lo = b & 0xFFFF
        b_hi = (b >> 16) & 0xFFFF

        p0 = a_lo * b_lo
        p1 = a_lo * b_hi
        p2 = a_lo_hi * b_lo
        p3 = a_lo_hi * b_hi

        mid = (p0 >> 16) + (p1 & 0xFFFF) + (p2 & 0xFFFF)
        result_lo = (p0 & 0xFFFF) | ((mid & 0xFFFF) << 16)
        carry = mid >> 16
        result_hi = p3 + (p1 >> 16) + (p2 >> 16) + carry

        # 加上 a_hi * b
        result_hi = (result_hi + a[1] * b) & MASK32

        return [result_lo & MASK32, result_hi]

    # 計算各項
    term_x = mul64_const(sign_extend_64(x), 3129871)
    term_z = mul64_const(sign_extend_64(z), 116129781)
    term_y = sign_extend_64(y)

    # i = term_x ^ term_z ^ term_y
    i = glsl_xor64(glsl_xor64(term_x, term_z), term_y)

    # i * i (64x64 -> 64 位低位)
    i_lo = i[0]
    i_hi = i[1]

    # i_lo^2
    lo_sq = mul64_const([i_lo, 0], i_lo)
    # 2 * i_hi * i_lo
    cross = (i_hi * i_lo * 2) & MASK32
    lo_sq[1] = (lo_sq[1] + cross) & MASK32

    i_squared = lo_sq

    # i_squared * 42317861
    part1 = mul64_const(i_squared, 42317861)

    # i * 11
    part2 = mul64_const(i, 11)

    # result = part1 + part2
    result = glsl_add64(part1, part2)

    # >> 16 (算術右移，保留符號位！)
    result = glsl_sar64(result, 16)

    return uvec2_to_long(result)


# ============================================================================
# 測試
# ============================================================================


def test_xoroshiro():
    print("=" * 60)
    print("Xoroshiro128++ nextLong/nextFloat 驗證")
    print("=" * 60)

    # 測試種子 (與 Java 相同的初始狀態)
    seed_lo = 12345678901234
    seed_hi = 98765432109876

    # Java 風格狀態
    java_state = [seed_lo, seed_hi]

    # GLSL 風格狀態 (uvec2 * 2)
    glsl_state = [long_to_uvec2(seed_lo), long_to_uvec2(seed_hi)]

    print(f"\n初始種子: lo={seed_lo}, hi={seed_hi}")
    print(f"GLSL uvec2: s0={glsl_state[0]}, s1={glsl_state[1]}")

    # 生成 10 個隨機數
    all_match = True
    for i in range(10):
        java_result, java_state = xoroshiro_next_long(java_state)
        glsl_result, glsl_state = glsl_xoroshiro_next_long(glsl_state)

        glsl_result_long = uvec2_to_long(glsl_result)

        match = java_result == glsl_result_long
        all_match = all_match and match

        status = "✓" if match else "✗"
        print(f"\n[{i+1}] nextLong:")
        print(f"    Java:  {java_result} (0x{java_result:016X})")
        print(f"    GLSL:  {glsl_result_long} (0x{glsl_result_long:016X}) {status}")
        if not match:
            print(f"    差異:  {abs(java_result - glsl_result_long)}")

    print(f"\n{'=' * 60}")
    print(f"nextLong 測試結果: {'全部通過 ✓' if all_match else '有失敗 ✗'}")

    # 測試 nextFloat
    print(f"\n{'=' * 60}")
    print("nextFloat 驗證")
    print("=" * 60)

    java_state = [seed_lo, seed_hi]
    glsl_state = [long_to_uvec2(seed_lo), long_to_uvec2(seed_hi)]

    float_match = True
    for i in range(5):
        java_float, java_state = xoroshiro_next_float(java_state)
        glsl_float, glsl_state = glsl_xoroshiro_next_float(glsl_state)

        # 由於浮點精度，允許小誤差
        match = abs(java_float - glsl_float) < 1e-10
        float_match = float_match and match

        status = "✓" if match else "✗"
        print(f"\n[{i+1}] nextFloat:")
        print(f"    Java:  {java_float:.15f}")
        print(f"    GLSL:  {glsl_float:.15f} {status}")
        if not match:
            print(f"    差異:  {abs(java_float - glsl_float)}")

    print(f"\n{'=' * 60}")
    print(f"nextFloat 測試結果: {'全部通過 ✓' if float_match else '有失敗 ✗'}")

    return all_match and float_match


def test_mth_get_seed():
    print("\n" + "=" * 60)
    print("Mth.getSeed 驗證")
    print("=" * 60)

    test_coords = [
        (0, 0, 0),
        (1, 2, 3),
        (-1, -2, -3),
        (100, 50, 200),
        (-100, -50, -200),
        (1000000, 0, -1000000),
    ]

    all_match = True
    for x, y, z in test_coords:
        java_result = java_mth_get_seed(x, y, z)
        glsl_result = glsl_mth_get_seed(x, y, z)

        # GLSL 結果是無符號的，需要比較低 48 位
        java_unsigned = java_result & ((1 << 48) - 1)
        glsl_unsigned = glsl_result & ((1 << 48) - 1)

        match = java_unsigned == glsl_unsigned
        all_match = all_match and match

        status = "✓" if match else "✗"
        print(f"\n({x}, {y}, {z}):")
        print(f"    Java:  {java_result} (unsigned: {java_unsigned})")
        print(f"    GLSL:  {glsl_result} {status}")
        if not match:
            print(f"    差異:  {abs(java_unsigned - glsl_unsigned)}")

    print(f"\n{'=' * 60}")
    print(f"Mth.getSeed 測試結果: {'全部通過 ✓' if all_match else '有失敗 ✗'}")

    return all_match


def test_orevein_seed_chain():
    """
    測試 OreVein 完整的種子鏈:
    1. worldSeed (64-bit)
    2. random = RandomSource.create(worldSeed)
    3. oreRandom = random.fromHashOf("minecraft:ore")
    4. positionalFactory = oreRandom.forkPositional()
    5. at(x, y, z) -> Mth.getSeed(x, y, z) 混合進去

    Java:
    XoroshiroRandomSource.forkPositional():
        return new XoroshiroPositionalRandomFactory(
            this.randomNumberGenerator.nextLong(),  // factorySeedLo
            this.randomNumberGenerator.nextLong()   // factorySeedHi
        );

    XoroshiroPositionalRandomFactory.at(x, y, z):
        long i = Mth.getSeed(x, y, z);
        long j = i ^ this.seedLo;
        long k = i ^ this.seedHi;
        return new XoroshiroRandomSource(j, k);
    """
    print("\n" + "=" * 60)
    print("OreVein 完整種子鏈驗證")
    print("=" * 60)

    # 模擬一個世界種子
    world_seed = 1234567890
    print(f"\n世界種子: {world_seed}")

    # 1. 創建初始隨機源 (模擬 RandomSource.create)
    # Java XoroshiroRandomSource 初始化:
    #   lo = seed ^ 0x6A09E667F3BCC908L (MU = BigInteger.valueOf(-7046029254386353131L))
    #   hi = seed ^ 0xBB67AE8584CAA73BL (MV = BigInteger.valueOf(-4942790177534073029L))
    MU = 0x6A09E667F3BCC908
    MV = 0xBB67AE8584CAA73B

    # 實際上 Java 用的是 upgradeSeedTo128bit
    # public static RandomSource.Seed upgradeSeedTo128bit(long seed):
    #   long lo = seed ^ MU
    #   long hi = mix64(seed ^ MV)
    # mix64(z):
    #   z = (z ^ z >>> 30) * -4658895280553007687L
    #   z = (z ^ z >>> 27) * -7723592293110705685L
    #   return z ^ z >>> 31

    def mix64(z):
        z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & MASK64
        z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & MASK64
        return z ^ (z >> 31)

    lo = world_seed ^ MU
    hi = mix64(world_seed ^ MV)

    print(f"初始 XoroshiroRandomSource: lo=0x{lo:016X}, hi=0x{hi:016X}")

    # 2. fromHashOf("minecraft:ore") - 這會消耗一個 nextLong 並混合字串雜湊
    # Java: fromHashOf(String s) -> forkRaw(GOLDEN_RATIO_64 ^ seed ^ HashCommon.mix(name.hashCode()))
    # 其中 seed = this.randomNumberGenerator.nextLong()

    GOLDEN_RATIO_64 = 0x9E3779B97F4A7C15

    def java_string_hash(s):
        """Java String.hashCode()"""
        h = 0
        for c in s:
            h = (h * 31 + ord(c)) & 0xFFFFFFFF
        # 轉換為有符號 32 位
        if h >= 0x80000000:
            h -= 0x100000000
        return h

    def hash_common_mix(v):
        """HashCommon.mix (from fastutil)"""
        v = ((v ^ (v >> 33)) * 0xFF51AFD7ED558CCD) & MASK64
        v = ((v ^ (v >> 33)) * 0xC4CEB9FE1A85EC53) & MASK64
        return v ^ (v >> 33)

    state = [lo, hi]
    seed_val, state = xoroshiro_next_long(state)

    ore_hash = java_string_hash("minecraft:ore")
    print(f"'minecraft:ore' hashCode: {ore_hash}")

    # forkRaw 實際上是創建新的 XoroshiroRandomSource
    # newSeed = GOLDEN_RATIO_64 ^ seed ^ HashCommon.mix(hashCode)
    mixed = hash_common_mix(ore_hash & MASK64)  # 無符號擴展
    new_seed = GOLDEN_RATIO_64 ^ seed_val ^ mixed

    # 從這個種子創建新的 XoroshiroRandomSource
    ore_lo = new_seed ^ MU
    ore_hi = mix64(new_seed ^ MV)

    print(f"oreRandom: lo=0x{ore_lo:016X}, hi=0x{ore_hi:016X}")

    # 3. forkPositional() - 取兩個 nextLong 作為 factory seed
    ore_state = [ore_lo, ore_hi]
    factory_seed_lo, ore_state = xoroshiro_next_long(ore_state)
    factory_seed_hi, ore_state = xoroshiro_next_long(ore_state)

    print(f"\n工廠種子 (傳給 GLSL):")
    print(f"  factorySeedLo: 0x{factory_seed_lo:016X}")
    print(f"  factorySeedHi: 0x{factory_seed_hi:016X}")

    # 轉換為 uvec2 格式
    factory_lo_uvec2 = long_to_uvec2(factory_seed_lo)
    factory_hi_uvec2 = long_to_uvec2(factory_seed_hi)
    print(
        f"  ORE_VEIN_FACTORY_SEED_LO = uvec2({factory_lo_uvec2[0]}u, {factory_lo_uvec2[1]}u)"
    )
    print(
        f"  ORE_VEIN_FACTORY_SEED_HI = uvec2({factory_hi_uvec2[0]}u, {factory_hi_uvec2[1]}u)"
    )

    # 4. 測試 at(x, y, z)
    test_coords = [
        (0, 64, 0),
        (100, -32, 200),
        (-500, 0, 500),
    ]

    print("\n位置隨機數測試:")
    all_match = True
    for x, y, z in test_coords:
        # Java: at(x, y, z)
        pos_seed = java_mth_get_seed(x, y, z)
        # 注意: Java Mth.getSeed 返回的是有符號 64 位，需要作為有符號數處理

        # Java 的完整 at() - 來源: XoroshiroRandomSource.java 第 119-123 行:
        #   public RandomSource at(int x, int y, int z) {
        #       long i = Mth.getSeed(x, y, z);
        #       long j = i ^ this.seedLo;
        #       return new XoroshiroRandomSource(j, this.seedHi);  // 注意: seedHi 不做 XOR！
        #   }

        # 注意：這裡 i 是有符號的！需要擴展到完整 64 位
        # pos_seed 已經是 Python 有符號數，XOR 時自動處理
        i = pos_seed & MASK64  # 轉為無符號進行 XOR
        j = (i ^ factory_seed_lo) & MASK64
        k = factory_seed_hi  # 修正: seedHi 直接使用，不做 XOR！

        # Java nextFloat
        java_state_pos = [j, k]
        java_float, _ = xoroshiro_next_float(java_state_pos)

        # GLSL 版本 - 關鍵修正：mthGetSeed 返回的是 >> 16 後的結果
        # 但需要保留符號位，GLSL 用 shr64 是無符號右移
        # 所以我們需要確保 GLSL 的 mthGetSeed 也返回正確的 64 位值
        glsl_pos_seed = glsl_mth_get_seed(x, y, z)

        # GLSL 的 mthGetSeed 用 shr64 (邏輯右移)，結果是無符號的
        # 但 Java 的 >> 是算術右移，對負數高位補 1
        # 我們需要確保兩邊一致
        # 方案：比較 GLSL 的無符號結果與 Java 的無符號結果

        glsl_j = glsl_pos_seed ^ factory_seed_lo
        glsl_k = factory_seed_hi  # 修正: seedHi 直接使用，不做 XOR！

        glsl_state_pos = [long_to_uvec2(glsl_j), long_to_uvec2(glsl_k)]
        glsl_float, _ = glsl_xoroshiro_next_float(glsl_state_pos)

        match = abs(java_float - glsl_float) < 1e-10
        all_match = all_match and match
        status = "✓" if match else "✗"

        print(f"\n  at({x}, {y}, {z}):")
        print(f"    Mth.getSeed (Java signed) = {pos_seed}")
        print(f"    Mth.getSeed (as unsigned) = 0x{i:016X}")
        print(f"    GLSL mthGetSeed           = 0x{glsl_pos_seed:016X}")
        print(f"    Java state:  lo=0x{j:016X}, hi=0x{k:016X}")
        print(f"    GLSL state:  lo=0x{glsl_j:016X}, hi=0x{glsl_k:016X}")
        print(f"    Java float:  {java_float:.10f}")
        print(f"    GLSL float:  {glsl_float:.10f} {status}")

        if not match:
            # 顯示差異來源
            print(f"    問題: mthGetSeed 值不同!")
            print(f"      Java i & MASK64: 0x{i:016X}")
            print(f"      GLSL result:     0x{glsl_pos_seed:016X}")

    print(f"\n{'=' * 60}")
    print(f"OreVein 種子鏈測試結果: {'全部通過 ✓' if all_match else '有失敗 ✗'}")

    return all_match


def java_xoroshiro_next_int(state, bound):
    """
    Java XoroshiroRandomSource.nextInt(bound)

    public int nextInt(int bound) {
        long i = Integer.toUnsignedLong(this.nextInt());  // nextInt = (int)(nextLong >>> 32)
        long j = i * bound;
        long k = j & 4294967295L;
        if (k < bound) {
            for (int l = Integer.remainderUnsigned(~bound + 1, bound); k < l; ...) {
                // rejection loop
            }
        }
        return (int)(j >> 32);
    }
    """
    if bound <= 0:
        return 0, state

    # nextInt() = (int)(nextLong() >>> 32)
    long_val, state = xoroshiro_next_long(state)
    i = (long_val >> 32) & 0xFFFFFFFF  # 取高 32 位作為無符號

    # j = i * bound (64 位)
    j = i * bound

    # k = j 的低 32 位
    k = j & 0xFFFFFFFF

    # Rejection sampling
    if k < bound:
        neg_bound = (1 << 32) - bound  # -bound 的無符號表示
        threshold = neg_bound % bound

        while k < threshold:
            long_val, state = xoroshiro_next_long(state)
            i = (long_val >> 32) & 0xFFFFFFFF
            j = i * bound
            k = j & 0xFFFFFFFF

    # 返回 j >> 32
    return (j >> 32) & 0xFFFFFFFF, state


def glsl_mul64_const_v2(a, b):
    """64 位乘以 32 位常數 (用於 nextInt)"""
    a_lo = a[0]
    a_hi = a[1]

    lo_lo = a_lo & 0xFFFF
    lo_hi = (a_lo >> 16) & 0xFFFF
    b_lo = b & 0xFFFF
    b_hi = (b >> 16) & 0xFFFF

    p0 = lo_lo * b_lo
    p1 = lo_lo * b_hi
    p2 = lo_hi * b_lo
    p3 = lo_hi * b_hi

    mid = (p0 >> 16) + (p1 & 0xFFFF) + (p2 & 0xFFFF)
    result_lo = (p0 & 0xFFFF) | ((mid & 0xFFFF) << 16)
    carry = mid >> 16
    result_hi = p3 + (p1 >> 16) + (p2 >> 16) + carry

    result_hi = (result_hi + a_hi * b) & MASK32

    return [result_lo & MASK32, result_hi]


def glsl_xoroshiro_next_int(state, bound):
    """GLSL 版本的 nextInt"""
    if bound <= 0:
        return 0, state

    # nextInt() = (int)(nextLong() >>> 32)，即高 32 位
    result, state = glsl_xoroshiro_next_long(state)
    i = result[1]  # 高 32 位

    # j = i * bound (64 位)
    j = glsl_mul64_const_v2([i, 0], bound)

    # k = j 的低 32 位
    k = j[0]

    # Rejection sampling
    if k < bound:
        neg_bound = (1 << 32) - bound
        threshold = neg_bound % bound

        while k < threshold:
            result, state = glsl_xoroshiro_next_long(state)
            i = result[1]
            j = glsl_mul64_const_v2([i, 0], bound)
            k = j[0]

    # 返回 j >> 32
    return j[1], state


def test_nextint():
    """測試 nextInt 實現"""
    print("\n" + "=" * 60)
    print("nextInt 驗證 (Rejection Sampling)")
    print("=" * 60)

    # 測試種子
    seed_lo = 12345678901234
    seed_hi = 98765432109876

    # 測試不同的 bound 值 (Aquifer 使用 9 和 10)
    bounds = [10, 9, 100, 256, 1000]

    all_match = True
    for bound in bounds:
        java_state = [seed_lo, seed_hi]
        glsl_state = [long_to_uvec2(seed_lo), long_to_uvec2(seed_hi)]

        print(f"\nbound = {bound}:")
        for i in range(5):
            java_result, java_state = java_xoroshiro_next_int(java_state, bound)
            glsl_result, glsl_state = glsl_xoroshiro_next_int(glsl_state, bound)

            match = java_result == glsl_result
            all_match = all_match and match
            status = "✓" if match else "✗"

            print(f"  [{i+1}] Java: {java_result}, GLSL: {glsl_result} {status}")

    print(f"\n{'=' * 60}")
    print(f"nextInt 測試結果: {'全部通過 ✓' if all_match else '有失敗 ✗'}")

    return all_match


if __name__ == "__main__":
    xoro_ok = test_xoroshiro()
    seed_ok = test_mth_get_seed()
    chain_ok = test_orevein_seed_chain()
    nextint_ok = test_nextint()

    print("\n" + "=" * 60)
    print("總結")
    print("=" * 60)
    print(f"Xoroshiro128++: {'✓ 通過' if xoro_ok else '✗ 失敗'}")
    print(f"Mth.getSeed:    {'✓ 通過' if seed_ok else '✗ 失敗'}")
    print(f"OreVein 種子鏈: {'✓ 通過' if chain_ok else '✗ 失敗'}")
    print(f"nextInt:        {'✓ 通過' if nextint_ok else '✗ 失敗'}")
