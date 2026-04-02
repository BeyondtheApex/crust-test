package com.beyondtheapex.crust.neoforge;

import org.slf4j.Logger;

import com.beyondtheapex.crust.bridge.CrustConfig;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import com.beyondtheapex.crust.bridge.native_bridge.CrustLogging;
import com.beyondtheapex.crust.bridge.native_bridge.CrustBlockRegistry;
import com.mojang.logging.LogUtils;
import net.neoforged.fml.loading.FMLPaths;

import net.minecraft.core.BlockPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.core.registries.Registries;
import net.minecraft.network.chat.Component;
import net.minecraft.world.food.FoodProperties;
import net.minecraft.world.item.BlockItem;
import net.minecraft.world.item.CreativeModeTab;
import net.minecraft.world.item.CreativeModeTabs;
import net.minecraft.world.item.Item;
import net.minecraft.world.level.EmptyBlockGetter;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.LeavesBlock;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.block.state.BlockBehaviour;
import net.minecraft.world.level.material.MapColor;
import net.neoforged.bus.api.IEventBus;
import net.neoforged.bus.api.SubscribeEvent;
import net.neoforged.fml.common.Mod;
import net.neoforged.fml.config.ModConfig;
import net.neoforged.fml.ModContainer;
import net.neoforged.fml.event.lifecycle.FMLCommonSetupEvent;
import net.neoforged.neoforge.common.NeoForge;
import net.neoforged.neoforge.event.BuildCreativeModeTabContentsEvent;
import net.neoforged.neoforge.event.server.ServerStartingEvent;
import net.neoforged.neoforge.registries.DeferredBlock;
import net.neoforged.neoforge.registries.DeferredHolder;
import net.neoforged.neoforge.registries.DeferredItem;
import net.neoforged.neoforge.registries.DeferredRegister;

// The value here should match an entry in the META-INF/neoforge.mods.toml file
@Mod(Crust.MODID)
public class Crust {
    // Define mod id in a common place for everything to reference
    public static final String MODID = "ba_crust";
    // Directly reference a slf4j logger
    public static final Logger LOGGER = LogUtils.getLogger();
    
    // Debug mode flag - set to true for verbose logging during development
    public static final boolean DEBUG = true;
    
    // Create a Deferred Register to hold Blocks which will all be registered under the "ba_crust" namespace
    public static final DeferredRegister.Blocks BLOCKS = DeferredRegister.createBlocks(MODID);
    // Create a Deferred Register to hold Items which will all be registered under the "ba_crust" namespace
    public static final DeferredRegister.Items ITEMS = DeferredRegister.createItems(MODID);
    // Create a Deferred Register to hold CreativeModeTabs which will all be registered under the "ba_crust" namespace
    public static final DeferredRegister<CreativeModeTab> CREATIVE_MODE_TABS = DeferredRegister.create(Registries.CREATIVE_MODE_TAB, MODID);

    // Creates a new Block with the id "ba_crust:example_block", combining the namespace and path
    public static final DeferredBlock<Block> EXAMPLE_BLOCK = BLOCKS.registerSimpleBlock("example_block", BlockBehaviour.Properties.of().mapColor(MapColor.STONE));
    // Creates a new BlockItem with the id "ba_crust:example_block", combining the namespace and path
    public static final DeferredItem<BlockItem> EXAMPLE_BLOCK_ITEM = ITEMS.registerSimpleBlockItem("example_block", EXAMPLE_BLOCK);

    // Creates a new food item with the id "ba_crust:example_id", nutrition 1 and saturation 2
    public static final DeferredItem<Item> EXAMPLE_ITEM = ITEMS.registerSimpleItem("example_item", new Item.Properties().food(new FoodProperties.Builder()
            .alwaysEdible().nutrition(1).saturationModifier(2f).build()));

    // Creates a creative tab with the id "ba_crust:example_tab" for the example item, that is placed after the combat tab
    public static final DeferredHolder<CreativeModeTab, CreativeModeTab> EXAMPLE_TAB = CREATIVE_MODE_TABS.register("example_tab", () -> CreativeModeTab.builder()
            .title(Component.translatable("itemGroup.ba_crust")) //The language key for the title of your CreativeModeTab
            .withTabsBefore(CreativeModeTabs.COMBAT)
            .icon(() -> EXAMPLE_ITEM.get().getDefaultInstance())
            .displayItems((parameters, output) -> {
                output.accept(EXAMPLE_ITEM.get()); // Add the example item to the tab. For your own tabs, this method is preferred over the event
            }).build());

    // The constructor for the mod class is the first code that is run when your mod is loaded.
    // FML will recognize some parameter types like IEventBus or ModContainer and pass them in automatically.
    public Crust(IEventBus modEventBus, ModContainer modContainer) {
        // Register the commonSetup method for modloading
        modEventBus.addListener(this::commonSetup);

        // Register the Deferred Register to the mod event bus so blocks get registered
        BLOCKS.register(modEventBus);
        // Register the Deferred Register to the mod event bus so items get registered
        ITEMS.register(modEventBus);
        // Register the Deferred Register to the mod event bus so tabs get registered
        CREATIVE_MODE_TABS.register(modEventBus);

        // Register ourselves for server and other game events we are interested in.
        // Note that this is necessary if and only if we want *this* class (Crust) to respond directly to events.
        // Do not add this line if there are no @SubscribeEvent-annotated functions in this class, like onServerStarting() below.
        NeoForge.EVENT_BUS.register(this);

        // Register the item to a creative tab
        modEventBus.addListener(this::addCreative);

        // Register our mod's ModConfigSpec so that FML can create and load the config file for us
        modContainer.registerConfig(ModConfig.Type.COMMON, Config.SPEC);
    }

    private void commonSetup(FMLCommonSetupEvent event) {
        // Some common setup code
        LOGGER.info("HELLO FROM COMMON SETUP");

        // === Crust Native Library Loading ===
        LOGGER.info("[Crust] Initializing native library...");
        CrustConfig.DEBUG = DEBUG;
        java.nio.file.Path libPath = FMLPaths.GAMEDIR.get().resolve("native").resolve(NativeLoader.getLibraryFileName());
        if (NativeLoader.initialize(libPath)) {
            LOGGER.info("[Crust] Native library loaded successfully!");
            
            // 探测 MC 版本的网络编码格式并配置 C++ 编解码器
            com.beyondtheapex.crust.mc.native_bridge.CrustNetworkCodec.detectAndConfigureCodecProfile();
            
            // 设置 C++ 核心日志级别为 DEBUG (用于调试光照传播问题)
            if (DEBUG) {
                CrustLogging.setNativeLogLevel(0);  // DEBUG
                LOGGER.info("[Crust] Native log level set to DEBUG");
            }
            
            // 初始化 BlockStateRegistry
            event.enqueueWork(this::initializeBlockStateRegistry);
        } else {
            LOGGER.warn("[Crust] Failed to load native library. Native features will be disabled.");
        }
        // ==========================================

        if (Config.LOG_DIRT_BLOCK.getAsBoolean()) {
            LOGGER.info("DIRT BLOCK >> {}", BuiltInRegistries.BLOCK.getKey(Blocks.DIRT));
        }

        LOGGER.info("{}{}", Config.MAGIC_NUMBER_INTRODUCTION.get(), Config.MAGIC_NUMBER.getAsInt());

        Config.ITEM_STRINGS.get().forEach((item) -> LOGGER.info("ITEM >> {}", item));
    }
    
    /**
     * 初始化 C++ BlockStateRegistry
     * 遍历所有 BlockState，注册它们的属性到 C++ 层
     */
    private void initializeBlockStateRegistry() {
        if (!NativeLoader.isInitialized()) return;
        
        // 获取最大 BlockState ID
        int maxStateId = Block.BLOCK_STATE_REGISTRY.size();
        LOGGER.info("[Crust] Initializing BlockStateRegistry with {} states", maxStateId);
        
        // 初始化 C++ 注册表
        CrustBlockRegistry.initBlockStateRegistry(maxStateId);
        
        // 遍历所有 BlockState 并注册属性
        int emptyCount = 0, tickingCount = 0, fluidCount = 0, mapColorCount = 0;
        
        for (BlockState state : Block.BLOCK_STATE_REGISTRY) {
            int stateId = Block.BLOCK_STATE_REGISTRY.getId(state);
            
            byte flags = CrustBlockRegistry.FLAG_NONE;
            
            // 检查是否为空气
            if (state.isAir()) {
                flags |= CrustBlockRegistry.FLAG_IS_EMPTY;
                emptyCount++;
            }
            
            // 检查是否需要随机刻
            if (state.isRandomlyTicking()) {
                flags |= CrustBlockRegistry.FLAG_IS_RANDOMLY_TICKING;
                tickingCount++;
            }
            
            // 检查是否包含流体
            if (!state.getFluidState().isEmpty()) {
                flags |= CrustBlockRegistry.FLAG_HAS_FLUID;
                fluidCount++;
            }
            
            // 检查是否为树叶
            if (state.getBlock() instanceof LeavesBlock) {
                flags |= CrustBlockRegistry.FLAG_IS_LEAF;
            }
            
            // 检查是否阻挡移动
            if (state.blocksMotion()) {
                flags |= CrustBlockRegistry.FLAG_BLOCKS_MOTION;
            }
            
            // 设置属性
            if (flags != CrustBlockRegistry.FLAG_NONE) {
                CrustBlockRegistry.setBlockFlags((short) stateId, flags);
            }
            
            // 设置光照属性
            // 注意: 即使 opacity == 0，也需要注册透明方块
            // 因为 C++ 端的默认 opacity 是 15（完全不透明）
            int emission = state.getLightEmission();
            int opacity = state.getLightBlock();  // MC 1.21.11: getLightBlock() no longer requires parameters
            // 跳过 stateId=0（空气），C++ 已初始化
            // 对于其他方块，只要有发光或 opacity < 15，就需要注册
            if (stateId != 0 && (emission > 0 || opacity < 15)) {
                CrustBlockRegistry.setBlockLightProperties((short) stateId, (byte) emission, (byte) opacity);
            }
            
            // 设置地图颜色 ID (用于 2D 地图渲染)
            MapColor mapColor = state.getMapColor(EmptyBlockGetter.INSTANCE, BlockPos.ZERO);
            if (mapColor != null && mapColor.id > 0) {
                CrustBlockRegistry.setBlockMapColor((short) stateId, (byte) mapColor.id);
                mapColorCount++;
            }
        }
        
        LOGGER.info("[Crust] BlockStateRegistry initialized: {} empty, {} ticking, {} fluid, {} with mapColor", 
                    emptyCount, tickingCount, fluidCount, mapColorCount);
    }

    // Add the example block item to the building blocks tab
    private void addCreative(BuildCreativeModeTabContentsEvent event) {
        if (event.getTabKey() == CreativeModeTabs.BUILDING_BLOCKS) {
            event.accept(EXAMPLE_BLOCK_ITEM);
        }
    }

    // You can use SubscribeEvent and let the Event Bus discover methods to call
    @SubscribeEvent
    public void onServerStarting(ServerStartingEvent event) {
        // Do something when the server starts
        LOGGER.info("HELLO from server starting");
    }
}
