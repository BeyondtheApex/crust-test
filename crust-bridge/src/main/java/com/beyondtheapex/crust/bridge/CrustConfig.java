package com.beyondtheapex.crust.bridge;

/**
 * Crust 全局配置 — 零 MC 依赖。
 * 由加载器适配层设置。
 */
public final class CrustConfig {

    /** 调试模式：启用额外的日志和检查 */
    public static volatile boolean DEBUG = false;

    private CrustConfig() {}
}
