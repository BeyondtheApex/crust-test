/**
 * @file VmaImpl.cpp
 * @brief VMA (Vulkan Memory Allocator) 实现文件
 * 
 * VMA 是 header-only 库，需要在一个 .cpp 文件中定义 VMA_IMPLEMENTATION
 * 来生成实际的函数实现。
 */

// VMA 需要使用 VOLK 加载的函数
#define VK_NO_PROTOTYPES
#ifdef _WIN32
    #define VK_USE_PLATFORM_WIN32_KHR
#elif defined(__linux__)
    #define VK_USE_PLATFORM_XLIB_KHR
#elif defined(__APPLE__)
    #define VK_USE_PLATFORM_METAL_EXT
#endif

// 首先包含 VOLK 来获取 Vulkan 函数指针
#include <volk.h>

// 定义 VMA 实现
#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1

// 现在包含 VMA 头文件
#include <vk_mem_alloc.h>
