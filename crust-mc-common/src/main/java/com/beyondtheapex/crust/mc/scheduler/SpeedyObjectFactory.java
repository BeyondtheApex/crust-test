package com.beyondtheapex.crust.mc.scheduler;

import com.ishland.flowsched.scheduler.ObjectFactory;
import org.jctools.queues.MpscUnboundedArrayQueue;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.util.Collections;
import java.util.Queue;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.ConcurrentMap;

/**
 * 高性能 ObjectFactory: MPSC 队列使用 JCTools MpscUnboundedArrayQueue。
 * 借鉴 C2ME 的 TheSpeedyObjectFactory。
 */
public final class SpeedyObjectFactory implements ObjectFactory {

    private static final Logger LOGGER = LoggerFactory.getLogger("SpeedyObjectFactory");
    public static final ObjectFactory INSTANCE;

    static {
        boolean hasUnsafe = false;
        try {
            Class.forName("sun.misc.Unsafe");
            hasUnsafe = true;
        } catch (Throwable ignored) {
        }
        if (hasUnsafe) {
            LOGGER.info("Using SpeedyObjectFactory with JCTools MPSC queues");
        } else {
            LOGGER.info("Using SpeedyObjectFactory (fallback: ConcurrentLinkedQueue)");
        }
        INSTANCE = new SpeedyObjectFactory(hasUnsafe);
    }

    private final boolean hasUnsafe;

    private SpeedyObjectFactory(boolean hasUnsafe) {
        this.hasUnsafe = hasUnsafe;
    }

    @Override
    public <K, V> ConcurrentMap<K, V> createConcurrentHashMap() {
        return new ConcurrentHashMap<>();
    }

    @Override
    public <E> Set<E> createConcurrentSet() {
        return Collections.newSetFromMap(this.createConcurrentHashMap());
    }

    @Override
    public <E> Queue<E> newMPMCQueue() {
        return new ConcurrentLinkedQueue<>();
    }

    @Override
    public <E> Queue<E> newMPSCQueue() {
        return this.hasUnsafe ? new MpscUnboundedArrayQueue<>(1024) : new ConcurrentLinkedQueue<>();
    }
}
