package com.beyondtheapex.crust.neoforge;

import com.beyondtheapex.crust.asm.CrustClassTransformer;
import com.beyondtheapex.crust.asm.CrustTransformRegistry;
import net.neoforged.neoforgespi.transformation.ClassProcessorProvider;
import net.neoforged.neoforgespi.transformation.ProcessorName;
import net.neoforged.neoforgespi.transformation.SimpleClassProcessor;
import net.neoforged.neoforgespi.transformation.SimpleTransformationContext;
import org.objectweb.asm.tree.ClassNode;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.util.Set;
import java.util.stream.Collectors;

/**
 * NeoForge ClassProcessorProvider — 将 crust-asm 变换注入 FML 变换管线。
 * <p>
 * 此类位于 plugin 源集中，打包为 FMLModType: LIBRARY 的 JAR。
 * FML 将 LIBRARY 类型作为 plugin 加载，在 ClassProcessorProvider 扫描前加入类加载器。
 * <p>
 * 注册方式: META-INF/services/net.neoforged.neoforgespi.transformation.ClassProcessorProvider
 */
public class CrustClassProcessorProvider implements ClassProcessorProvider {

    private static final Logger LOG = LoggerFactory.getLogger(CrustClassProcessorProvider.class);

    @Override
    public void createProcessors(Context context, Collector collector) {
        LOG.info("[Crust] CrustClassProcessorProvider.createProcessors() called");

        var registry = new CrustTransformRegistry();
        registry.registerDefaults();

        LOG.info("[Crust] Registered {} transforms targeting {} classes",
                registry.getAllTransformers().size(),
                registry.getTargetClassNames().size());

        collector.add(new CrustSimpleClassProcessor(registry));
    }

    /**
     * 将所有 Crust transform 包装为单个 SimpleClassProcessor。
     * SimpleClassProcessor 按目标类名分发，且 targets() 覆盖所有注册的目标类。
     */
    static class CrustSimpleClassProcessor extends SimpleClassProcessor {

        private static final Logger LOG = LoggerFactory.getLogger(CrustSimpleClassProcessor.class);
        private final CrustTransformRegistry registry;

        CrustSimpleClassProcessor(CrustTransformRegistry registry) {
            this.registry = registry;
        }

        @Override
        public ProcessorName name() {
            return new ProcessorName("ba_crust", "asm_transforms");
        }

        @Override
        public Set<Target> targets() {
            return registry.getTargetClassNames().stream()
                    .map(internalName -> new Target(internalName.replace('/', '.')))
                    .collect(Collectors.toUnmodifiableSet());
        }

        @Override
        public void transform(ClassNode classNode, SimpleTransformationContext context) {
            String internalName = classNode.name;
            var transformers = registry.getAllTransformers().stream()
                    .filter(t -> t.getTargetClassName().equals(internalName))
                    .toList();

            for (CrustClassTransformer t : transformers) {
                if (!t.isValidated()) {
                    var result = t.validate(classNode);
                    t.setValidationResult(result.passed());
                    if (!result.passed()) {
                        LOG.warn("[Crust] Transform validation failed: {}", result);
                        continue;
                    }
                }
                if (t.isValidationPassed()) {
                    LOG.info("[Crust] Applying transform: {} → {}", t, internalName);
                    t.transform(classNode);
                }
            }
        }
    }
}
