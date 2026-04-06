package com.beyondtheapex.crust.asm;

import com.beyondtheapex.crust.asm.transform.*;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.tree.ClassNode;

import java.util.*;
import java.util.concurrent.ConcurrentHashMap;

/**
 * Crust ASM 变换注册中心。
 * <p>
 * 负责：
 * 1. 注册所有变换
 * 2. 按目标类名分发变换
 * 3. 在变换前自动验证注入点可用性
 * 4. 汇总验证报告
 */
public final class CrustTransformRegistry {

    /** 目标类内部名 → 变换列表 */
    private final Map<String, List<CrustClassTransformer>> transformersByClass =
        new ConcurrentHashMap<>();

    /** 所有已注册的变换（保持注册顺序） */
    private final List<CrustClassTransformer> allTransformers =
        Collections.synchronizedList(new ArrayList<>());

    /** 验证报告缓存 */
    private volatile ValidationReport cachedReport;

    /**
     * 注册一个变换。
     */
    public void register(CrustClassTransformer transformer) {
        allTransformers.add(transformer);
        String target = transformer.getTargetClassName();
        transformersByClass
            .computeIfAbsent(target, k -> Collections.synchronizedList(new ArrayList<>()))
            .add(transformer);
        cachedReport = null; // 使缓存失效
    }

    /**
     * 注册所有默认 Crust 变换。
     * 由加载器适配层调用。
     */
    public void registerDefaults() {
        register(new SectionTransform());
        register(new ChunkAccessTransform());
        register(new ChunkTransform());
        register(new ChunkMapTransform());
        register(new ChunkStatusTransform());
        register(new ServerChunkCacheTransform());
        register(new BiomePacketTransform());
        register(new LightEngineTransform());
        register(new ThreadedLightEngineTransform());
        register(new HeightmapTransform());
    }

    /**
     * 判断是否有针对该类的变换。
     *
     * @param internalName 类的内部名（如 "net/minecraft/..."）
     */
    public boolean hasTransformFor(String internalName) {
        return transformersByClass.containsKey(internalName);
    }

    /**
     * 获取需要变换的所有类名（内部名格式）。
     */
    public Set<String> getTargetClassNames() {
        return Collections.unmodifiableSet(transformersByClass.keySet());
    }

    /**
     * 对原始字节码应用所有匹配的变换。
     *
     * @param internalName 类的内部名
     * @param classBytes   原始字节码
     * @return 变换后的字节码，若无匹配变换则返回原始字节码
     */
    public byte[] applyTransforms(String internalName, byte[] classBytes) {
        List<CrustClassTransformer> transformers = transformersByClass.get(internalName);
        if (transformers == null || transformers.isEmpty()) {
            return classBytes;
        }

        ClassReader reader = new ClassReader(classBytes);
        ClassNode classNode = new ClassNode();
        reader.accept(classNode, 0);

        boolean modified = false;
        for (CrustClassTransformer t : transformers) {
            // 先验证
            if (!t.isValidated()) {
                ValidationResult result = t.validate(classNode);
                t.setValidationResult(result.passed());
            }

            if (t.isValidationPassed()) {
                t.transform(classNode);
                modified = true;
            }
        }

        if (!modified) {
            return classBytes;
        }

        ClassWriter writer = new ClassWriter(ClassWriter.COMPUTE_MAXS);
        classNode.accept(writer);
        return writer.toByteArray();
    }

    /**
     * 验证所有已注册变换的目标可用性。
     * 需要提供一个能读取目标类字节码的函数。
     *
     * @param classProvider 类名(内部名) → 类字节码（可能为 null）
     * @return 验证报告
     */
    public ValidationReport validateAll(java.util.function.Function<String, byte[]> classProvider) {
        if (cachedReport != null) return cachedReport;

        List<ValidationResult> results = new ArrayList<>();
        for (CrustClassTransformer t : allTransformers) {
            byte[] bytes = classProvider.apply(t.getTargetClassName());
            if (bytes == null) {
                results.add(ValidationResult.failure(
                    t.toString(), t.getTargetClassName(),
                    List.of("CLASS_NOT_FOUND"), List.of(),
                    List.of("目标类不存在: " + t.getTargetClassName())
                ));
                t.setValidationResult(false);
                continue;
            }

            ClassReader reader = new ClassReader(bytes);
            ClassNode classNode = new ClassNode();
            reader.accept(classNode, 0);

            ValidationResult result = t.validate(classNode);
            t.setValidationResult(result.passed());
            results.add(result);
        }

        cachedReport = ValidationReport.from(results);
        return cachedReport;
    }

    /** 获取所有已注册变换（不可变视图） */
    public List<CrustClassTransformer> getAllTransformers() {
        return Collections.unmodifiableList(allTransformers);
    }

    /** 已注册变换数量 */
    public int size() {
        return allTransformers.size();
    }
}
