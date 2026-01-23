{ pkgs, lib, config, ... }:

{
  # 1. 启用 C++ 支持
  languages.cplusplus.enable = true;

  # 2. 启用 Java 支持并指定版本
  languages.java = {
    enable = true;
    jdk.package = pkgs.jdk21;  # 强制指定 Java 21
    gradle.enable = true; # 启用 Gradle 工具 (如果需要重新生成 wrapper)
  };

  packages = [
    # --- C++/Vulkan 工具链 ---
    pkgs.cmake
    pkgs.ninja
    pkgs.pkg-config

    # Vulkan 核心 (macOS 使用 MoltenVK)
    pkgs.vulkan-headers
    pkgs.vulkan-loader
    pkgs.vulkan-tools
    pkgs.vulkan-validation-layers
    pkgs.shaderc
    pkgs.moltenvk

    # --- GUI 依賴 (OpenGL + GLFW + ImGui) ---
    pkgs.glfw3
    # imgui - 使用項目內子模塊,不需要系統包
    pkgs.libepoxy  # OpenGL 函数加载器 (替代 glad)
    
    # --- 其他工具 ---
    pkgs.python3  # 用於構建腳本
  ];

  env = {
    # macOS 需要使用 Clang (支持 Objective-C blocks)
    CXX = "${pkgs.clang}/bin/clang++";
    CC = "${pkgs.clang}/bin/clang";
    
    # --- Vulkan 环境变量 (macOS MoltenVK) ---
    VK_ICD_FILENAMES = "${pkgs.moltenvk}/share/vulkan/icd.d/MoltenVK_icd.json";
    VK_LAYER_PATH = "${pkgs.vulkan-validation-layers}/share/vulkan/explicit_layer.d";
    VULKAN_SDK = "${pkgs.vulkan-loader}";  # 指向包含 lib/libvulkan.dylib 的目录
    
    # Vulkan loader 路径 (让 VOLK 能找到)
    DYLD_LIBRARY_PATH = "${pkgs.vulkan-loader}/lib";
    
    # --- Shaderc 静态库路径 (用于测试) ---
    # 注意: shaderc 包有两个版本 - lib (shared) 和 static
    SHADERC_STATIC_LIB = "${pkgs.shaderc.static}/lib/libshaderc_combined.a";
    
    # --- 構建工具環境變量 ---
    # 提示 CMake 使用系統庫而非 vcpkg
    CMAKE_PREFIX_PATH = lib.concatStringsSep ":" [
      "${pkgs.glfw3}"
    ];
    
    # pkg-config 路徑
    PKG_CONFIG_PATH = lib.makeSearchPath "lib/pkgconfig" [
      pkgs.glfw3
      pkgs.libepoxy
    ];
  };
  
  enterShell = ''
    echo "正在进入混合开发环境 (C++/Vulkan + Java 21)..."
    
    echo ""
    echo "=== C++ 工具链 ==="
    echo "CMake: $(cmake --version | head -n 1)"
    echo "Ninja: $(ninja --version)"
    echo "GCC: $(gcc --version | head -n 1)"
    
    echo ""
    echo "=== Java 环境 ==="
    echo "Java: $(java --version | head -n 1)"
    echo "JAVA_HOME: $JAVA_HOME"
    
    echo ""
    echo "=== Vulkan 環境 (MoltenVK) ==="
    echo "Vulkan SDK: $VULKAN_SDK"
    vulkaninfo --summary 2>/dev/null | grep -E "(MoltenVK|Version)" || echo "⚠️  vulkaninfo 失敗 - 請確認 Vulkan 安裝"
    
    echo ""
    echo "🚀 環境就緒! 請查看上方檢查結果"
    echo ""
    echo "📝 構建腳本:"
    echo "   build-gui       - 構建 GUI 項目"
    echo "   build-native    - 構建 Native 庫 (不含測試)"
    echo "   build-test list - 列出可用測試"
    echo "   build-test xxx  - 構建並運行指定測試"
    echo "   build-test all  - 構建並運行所有測試"
    echo ""
  '';
  
  # 自定義腳本
  scripts = {
    build-gui.exec = ''
      echo "🔨 構建 GUI 項目..."
      cd gui
      
      # 如果存在 Makefile 但需要 Ninja，清理重配
      if [ -f build/Makefile ] && [ ! -f build/build.ninja ]; then
        echo "🧹 清理舊構建目錄 (切換到 Ninja)..."
        rm -rf build
      fi
      
      cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
      cmake --build build
      echo "✅ GUI 構建完成: gui/build/bin/crust_gui"
    '';
    
    build-native.exec = ''
      echo "🔨 構建 Native 庫 (不含測試)..."
      cd native
      
      # 如果存在 Makefile 但需要 Ninja，清理重配
      if [ -f build/Makefile ] && [ ! -f build/build.ninja ]; then
        echo "🧹 清理舊構建目錄 (切換到 Ninja)..."
        rm -rf build
      fi
      
      cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=OFF
      cmake --build build
      echo "✅ Native 構建完成: run/native/libcrust_native.dylib"
    '';
    
    build-test.exec = ''
      TEST_NAME="$1"
      
      cd native
      
      # 檢查是否需要重新配置（生成器不匹配或配置變更）
      NEED_RECONFIGURE=false
      if [ ! -f build/build.ninja ]; then
        NEED_RECONFIGURE=true
      fi
      
      # 如果存在 Makefile 但需要 Ninja，清理重配
      if [ -f build/Makefile ] && [ ! -f build/build.ninja ]; then
        echo "🧹 清理舊構建目錄 (切換到 Ninja)..."
        rm -rf build
        NEED_RECONFIGURE=true
      fi
      
      if [ "$NEED_RECONFIGURE" = true ]; then
        echo "🔧 配置測試構建環境..."
        cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=ON -DUSE_VULKAN=ON
      fi
      
      # 從 CMake 獲取測試目標列表
      get_test_targets() {
        cmake --build build --target help 2>/dev/null | grep "_tests" | awk '{print $1}' | sort
      }
      
      if [ -z "$TEST_NAME" ] || [ "$TEST_NAME" = "list" ]; then
        echo "📋 可用測試目標:"
        echo ""
        TESTS=$(get_test_targets)
        if [ -z "$TESTS" ]; then
          echo "   (無測試目標 - 需要先配置 BUILD_TESTS=ON)"
        else
          for t in $TESTS; do
            echo "   $t"
          done
        fi
        echo ""
        echo "用法:"
        echo "   build-test list          - 列出所有測試"
        echo "   build-test <test_name>   - 構建並運行指定測試"
        echo "   build-test all           - 構建並運行所有測試"
        exit 0
      fi
      
      if [ "$TEST_NAME" = "all" ]; then
        echo "🔨 構建所有測試..."
        cmake --build build
        echo ""
        echo "🧪 運行所有測試..."
        cd build/bin
        for test in $(ls -1 *_tests 2>/dev/null); do
          echo ""
          echo "=========================================="
          echo "  $test"
          echo "=========================================="
          ./$test
        done
      else
        # 構建並運行指定測試
        echo "🔨 構建 $TEST_NAME..."
        if cmake --build build --target $TEST_NAME; then
          echo ""
          echo "🧪 運行 $TEST_NAME..."
          ./build/bin/$TEST_NAME
        else
          echo "❌ 構建失敗: $TEST_NAME"
          echo ""
          echo "可用測試:"
          get_test_targets
          exit 1
        fi
      fi
    '';
  };
}