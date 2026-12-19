
#include "render/renderer.hpp"

#define GLFW_INCLUDE_VULKAN
#include "core/window.hpp"

#include <vulkan/vulkan.h>

// Vulkan structs rely on omitted designated fields being zero-initialized.
#if defined(__clang__)
#if __has_warning("-Wmissing-designated-field-initializers")
#pragma clang diagnostic ignored "-Wmissing-designated-field-initializers"
#endif
#elif defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif

#include "flux_shader_blur_frag.hpp"
#include "flux_shader_blur_vert.hpp"
#include "flux_shader_image_frag.hpp"
#include "flux_shader_image_vert.hpp"
#include "flux_shader_rect_frag.hpp"
#include "flux_shader_rect_vert.hpp"
#include "flux_shader_text_frag.hpp"
#include "flux_shader_text_vert.hpp"

#include <cairo.h>
#include <librsvg/rsvg.h>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <png.h>

#include <fontconfig/fontconfig.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace render {

namespace {

constexpr int kMinimumFontSize = 12;
constexpr int kMaximumFontSize = 30;
constexpr int kDefaultFontSize = 18;
constexpr int kFontRasterScale = 1;

constexpr uint32_t kMaximumDescriptorSets = 8192;
constexpr VkDeviceSize kInitialVertexBufferSize = 4U * 1024U * 1024U;
constexpr VkDeviceSize kGlyphBlockSize = 4U * 1024U * 1024U;
constexpr uint32_t kPushConstantBytes = 64;

struct TextPush {
  float viewportX = 0.0F;
  float viewportY = 0.0F;
  float colorR = 0.0F;
  float colorG = 0.0F;
  float colorB = 0.0F;
  float opacity = 0.0F;
};

struct ImagePush {
  float viewportX = 0.0F;
  float viewportY = 0.0F;
  float opacity = 0.0F;
  float circular = 0.0F;
  float tintR = 0.0F;
  float tintG = 0.0F;
  float tintB = 0.0F;
  float themed = 0.0F;
};

struct RectanglePush {
  float viewportX = 0.0F;
  float viewportY = 0.0F;
  float sizeX = 0.0F;
  float sizeY = 0.0F;
  float radius = 0.0F;
  float colorR = 0.0F;
  float colorG = 0.0F;
  float colorB = 0.0F;
  float opacity = 0.0F;
};

struct BlurPush {
  float viewportX = 0.0F;
  float viewportY = 0.0F;
  float texelSizeX = 0.0F;
  float texelSizeY = 0.0F;
  float amount = 0.0F;
};

static_assert(sizeof(TextPush) == 24);
static_assert(sizeof(ImagePush) == 32);
static_assert(sizeof(RectanglePush) == 36);
static_assert(sizeof(BlurPush) == 20);

float srgbToLinear(float value) {
  if (value <= 0.04045F) {
    return value / 12.92F;
  }
  return std::pow((value + 0.055F) / 1.055F, 2.4F);
}

void checkVk(VkResult result, const char *message) {
  if (result != VK_SUCCESS) {
    throw std::runtime_error(message);
  }
}

struct DecodedCodepoint {
  char32_t value;
  std::size_t length;
};

DecodedCodepoint decodeCodepoint(std::string_view text, std::size_t offset) {
  const auto first = static_cast<unsigned char>(text[offset]);
  if (first < 0x80) {
    return {first, 1};
  }

  std::size_t length = 0;
  char32_t value = 0;
  if ((first & 0xE0) == 0xC0) {
    length = 2;
    value = first & 0x1F;
  } else if ((first & 0xF0) == 0xE0) {
    length = 3;
    value = first & 0x0F;
  } else if ((first & 0xF8) == 0xF0) {
    length = 4;
    value = first & 0x07;
  } else {
    return {U'\uFFFD', 1};
  }

  if (offset + length > text.size()) {
    return {U'\uFFFD', 1};
  }
  for (std::size_t index = 1; index < length; ++index) {
    const auto continuation = static_cast<unsigned char>(text[offset + index]);
    if ((continuation & 0xC0) != 0x80) {
      return {U'\uFFFD', 1};
    }
    value = (value << 6) | (continuation & 0x3F);
  }
  if ((length == 2 && value < 0x80) || (length == 3 && value < 0x800) ||
      (length == 4 && value < 0x10000) || value > 0x10FFFF ||
      (value >= 0xD800 && value <= 0xDFFF)) {
    return {U'\uFFFD', 1};
  }
  return {value, length};
}

} // namespace

struct Renderer::Impl {
  struct Texture {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkDescriptorSet descriptor = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
  };

  struct Character {
    Texture texture;
    FT_UInt glyphIndex = 0;
    int width = 0;
    int height = 0;
    float bearingX = 0.0F;
    float bearingY = 0.0F;
    float advance = 0.0F;
  };

  struct ImageTexture {
    Texture texture;
    int width = 0;
    int height = 0;
  };

  struct StagingBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
  };

  struct GlyphBlock {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    VkDeviceSize offset = 0;
    uint32_t memoryType = 0;
  };

  struct RetiredBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
  };

  GLFWwindow *window = nullptr;

  VkInstance instance = VK_NULL_HANDLE;
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
  std::string rendererDescription;
  VkPhysicalDeviceMemoryProperties memoryProperties{};
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  uint32_t queueFamily = 0;

  VkFormat swapchainFormat = VK_FORMAT_UNDEFINED;
  VkColorSpaceKHR swapchainColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  VkSwapchainKHR swapchain = VK_NULL_HANDLE;
  std::vector<VkImage> swapchainImages;
  std::vector<VkImageView> swapchainViews;
  std::vector<VkSemaphore> renderFinishedSemaphores;
  uint32_t swapchainWidth = 0;
  uint32_t swapchainHeight = 0;
  bool swapchainOutOfDate = false;

  VkImage sceneImage = VK_NULL_HANDLE;
  VkDeviceMemory sceneMemory = VK_NULL_HANDLE;
  VkImageView sceneView = VK_NULL_HANDLE;
  VkImageLayout sceneLayout = VK_IMAGE_LAYOUT_UNDEFINED;

  VkImage blurImage = VK_NULL_HANDLE;
  VkDeviceMemory blurMemory = VK_NULL_HANDLE;
  VkImageView blurView = VK_NULL_HANDLE;
  VkImageLayout blurLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkDescriptorSet blurDescriptor = VK_NULL_HANDLE;

  VkCommandPool commandPool = VK_NULL_HANDLE;
  VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
  VkCommandPool uploadPool = VK_NULL_HANDLE;
  VkCommandBuffer uploadCommandBuffer = VK_NULL_HANDLE;
  VkFence frameFence = VK_NULL_HANDLE;
  VkFence uploadFence = VK_NULL_HANDLE;
  VkSemaphore imageAvailableSemaphore = VK_NULL_HANDLE;
  bool uploadActive = false;
  std::vector<StagingBuffer> pendingStaging;

  VkDescriptorSetLayout descriptorSetLayout = VK_NULL_HANDLE;
  VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
  VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
  VkSampler sampler = VK_NULL_HANDLE;
  VkPipeline textPipeline = VK_NULL_HANDLE;
  VkPipeline imagePipeline = VK_NULL_HANDLE;
  VkPipeline rectanglePipeline = VK_NULL_HANDLE;
  VkPipeline blurPipeline = VK_NULL_HANDLE;

  VkBuffer vertexBuffer = VK_NULL_HANDLE;
  VkDeviceMemory vertexBufferMemory = VK_NULL_HANDLE;
  void *vertexBufferMapped = nullptr;
  VkDeviceSize vertexBufferSize = 0;
  uint32_t vertexCursor = 0;
  std::vector<RetiredBuffer> retiredVertexBuffers;

  bool frameActive = false;
  int frameWidth = 0;
  int frameHeight = 0;
  bool sceneHasContent = false;

  std::vector<GlyphBlock> glyphBlocks;

  FT_Library library = nullptr;
  FT_Face face = nullptr;
  int currentFontSize = 0;
  std::string currentFontPath;
  std::string currentFontFamily;
  std::string currentFontStyle;
  std::unordered_map<char32_t, Character> characters;
  std::unordered_map<std::string, ImageTexture> imageTextures;
  std::vector<FontFace> availableFontFaces;
  bool fontFacesDiscovered = false;

  explicit Impl(core::Window &owner) : window(owner.nativeHandle()) {
    try {
      initVulkan();
      loadFont();
      flushUploads();
    } catch (...) {
      cleanup();
      throw;
    }
  }

  ~Impl() { cleanup(); }

  // ---------------------------------------------------------------------
  // Memory helpers
  // ---------------------------------------------------------------------

  uint32_t findMemoryType(uint32_t typeFilter,
                          VkMemoryPropertyFlags properties) const {
    for (uint32_t index = 0; index < memoryProperties.memoryTypeCount;
         ++index) {
      if ((typeFilter & (1U << index)) != 0U &&
          (memoryProperties.memoryTypes[index].propertyFlags & properties) ==
              properties) {
        return index;
      }
    }
    throw std::runtime_error("Failed to find a suitable Vulkan memory type");
  }

  VkDeviceMemory allocateMemory(const VkMemoryRequirements &requirements,
                                VkMemoryPropertyFlags properties,
                                uint32_t *typeIndexOut = nullptr) {
    const uint32_t typeIndex =
        findMemoryType(requirements.memoryTypeBits, properties);
    VkMemoryAllocateInfo allocateInfo{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size,
        .memoryTypeIndex = typeIndex,
    };
    VkDeviceMemory memory = VK_NULL_HANDLE;
    checkVk(vkAllocateMemory(device, &allocateInfo, nullptr, &memory),
            "Failed to allocate Vulkan memory");
    if (typeIndexOut != nullptr) {
      *typeIndexOut = typeIndex;
    }
    return memory;
  }

  std::pair<VkDeviceMemory, VkDeviceSize>
  allocateGlyphMemory(const VkMemoryRequirements &requirements) {
    const VkMemoryPropertyFlags properties =
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    const uint32_t typeIndex =
        findMemoryType(requirements.memoryTypeBits, properties);
    const VkDeviceSize alignment =
        std::max<VkDeviceSize>(requirements.alignment, 1U);

    for (GlyphBlock &block : glyphBlocks) {
      if (((requirements.memoryTypeBits & (1U << block.memoryType)) == 0U)) {
        continue;
      }
      const VkDeviceSize aligned =
          (block.offset + alignment - 1U) / alignment * alignment;
      if (aligned + requirements.size <= block.size) {
        block.offset = aligned + requirements.size;
        return {block.memory, aligned};
      }
    }

    GlyphBlock block;
    block.memoryType = typeIndex;
    block.size = std::max<VkDeviceSize>(
        kGlyphBlockSize,
        ((requirements.size + alignment - 1U) / alignment) * alignment);
    block.offset = 0;
    VkMemoryAllocateInfo allocateInfo{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = block.size,
        .memoryTypeIndex = typeIndex,
    };
    checkVk(vkAllocateMemory(device, &allocateInfo, nullptr, &block.memory),
            "Failed to allocate Vulkan glyph memory");
    const VkDeviceSize aligned = 0;
    block.offset = aligned + requirements.size;
    glyphBlocks.push_back(block);
    return {glyphBlocks.back().memory, aligned};
  }

  // ---------------------------------------------------------------------
  // Initialization
  // ---------------------------------------------------------------------

  bool supportsDeviceExtension(VkPhysicalDevice candidate,
                               const char *name) const {
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(candidate, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> properties(count);
    vkEnumerateDeviceExtensionProperties(candidate, nullptr, &count,
                                         properties.data());
    return std::any_of(properties.begin(), properties.end(),
                       [name](const VkExtensionProperties &property) {
                         return std::strcmp(property.extensionName, name) == 0;
                       });
  }

  void pickPhysicalDevice() {
    uint32_t deviceCount = 0;
    checkVk(vkEnumeratePhysicalDevices(instance, &deviceCount, nullptr),
            "Failed to enumerate Vulkan devices");
    if (deviceCount == 0) {
      throw std::runtime_error("No Vulkan-capable device was found");
    }
    std::vector<VkPhysicalDevice> devices(deviceCount);
    checkVk(vkEnumeratePhysicalDevices(instance, &deviceCount, devices.data()),
            "Failed to enumerate Vulkan devices");

    VkPhysicalDevice bestDevice = VK_NULL_HANDLE;
    uint32_t bestQueueFamily = 0;
    int bestScore = -1;
    for (const VkPhysicalDevice candidate : devices) {
      VkPhysicalDeviceProperties properties{};
      vkGetPhysicalDeviceProperties(candidate, &properties);
      if (properties.apiVersion < VK_API_VERSION_1_4) {
        continue;
      }

      VkPhysicalDeviceVulkan14Features features14{
          .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,
      };
      VkPhysicalDeviceVulkan13Features features13{
          .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
          .pNext = &features14,
      };
      VkPhysicalDeviceFeatures2 features2{
          .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
          .pNext = &features13,
      };
      vkGetPhysicalDeviceFeatures2(candidate, &features2);
      if (features13.dynamicRendering != VK_TRUE) {
        continue;
      }

      uint32_t familyCount = 0;
      vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount,
                                               nullptr);
      std::vector<VkQueueFamilyProperties> families(familyCount);
      vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount,
                                               families.data());
      int selectedFamily = -1;
      for (uint32_t index = 0; index < familyCount; ++index) {
        if ((families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0U) {
          continue;
        }
        VkBool32 presentSupported = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(candidate, index, surface,
                                             &presentSupported);
        if (presentSupported == VK_TRUE) {
          selectedFamily = static_cast<int>(index);
          break;
        }
      }
      if (selectedFamily < 0) {
        continue;
      }

      if (!supportsDeviceExtension(candidate,
                                   VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
        continue;
      }

      uint32_t formatCount = 0;
      uint32_t presentModeCount = 0;
      vkGetPhysicalDeviceSurfaceFormatsKHR(candidate, surface, &formatCount,
                                           nullptr);
      vkGetPhysicalDeviceSurfacePresentModesKHR(candidate, surface,
                                                &presentModeCount, nullptr);
      if (formatCount == 0 || presentModeCount == 0) {
        continue;
      }

      int score = 0;
      if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
        score = 2;
      } else if (properties.deviceType ==
                 VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
        score = 1;
      }
      if (score > bestScore) {
        bestScore = score;
        bestDevice = candidate;
        bestQueueFamily = static_cast<uint32_t>(selectedFamily);
      }
    }
    if (bestDevice == VK_NULL_HANDLE) {
      throw std::runtime_error(
          "Flux requires a Vulkan 1.4 device with swapchain support");
    }
    physicalDevice = bestDevice;
    queueFamily = bestQueueFamily;
    VkPhysicalDeviceProperties selectedProperties{};
    vkGetPhysicalDeviceProperties(physicalDevice, &selectedProperties);
    rendererDescription =
        "Vulkan " +
        std::to_string(VK_API_VERSION_MAJOR(selectedProperties.apiVersion)) +
        "." +
        std::to_string(VK_API_VERSION_MINOR(selectedProperties.apiVersion)) +
        "." +
        std::to_string(VK_API_VERSION_PATCH(selectedProperties.apiVersion)) +
        " · " + selectedProperties.deviceName;
  }

  void chooseSwapchainFormat() {
    uint32_t formatCount = 0;
    checkVk(vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface,
                                                 &formatCount, nullptr),
            "Failed to query Vulkan surface formats");
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    checkVk(vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface,
                                                 &formatCount, formats.data()),
            "Failed to query Vulkan surface formats");
    constexpr VkFormat preferred[] = {
        VK_FORMAT_B8G8R8A8_SRGB,
        VK_FORMAT_R8G8B8A8_SRGB,
        VK_FORMAT_A8B8G8R8_SRGB_PACK32,
    };
    for (const VkFormat candidate : preferred) {
      for (const VkSurfaceFormatKHR &format : formats) {
        if (format.format == candidate &&
            format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
          swapchainFormat = format.format;
          swapchainColorSpace = format.colorSpace;
          return;
        }
      }
    }
    throw std::runtime_error(
        "Vulkan surface does not support an sRGB swapchain format");
  }

  void initVulkan() {
    uint32_t loaderVersion = VK_API_VERSION_1_0;
    if (vkEnumerateInstanceVersion(&loaderVersion) == VK_SUCCESS &&
        loaderVersion < VK_API_VERSION_1_4) {
      throw std::runtime_error("Flux requires a Vulkan 1.4 loader");
    }

    uint32_t extensionCount = 0;
    const char *const *glfwExtensions =
        glfwGetRequiredInstanceExtensions(&extensionCount);
    if (glfwExtensions == nullptr || extensionCount == 0) {
      throw std::runtime_error(
          "GLFW could not provide Vulkan instance extensions");
    }

    VkApplicationInfo applicationInfo{
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "Flux",
        .applicationVersion = VK_MAKE_VERSION(0, 5, 0),
        .pEngineName = "Flux",
        .engineVersion = VK_MAKE_VERSION(0, 5, 0),
        .apiVersion = VK_API_VERSION_1_4,
    };
    VkInstanceCreateInfo instanceInfo{
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &applicationInfo,
        .enabledExtensionCount = extensionCount,
        .ppEnabledExtensionNames = glfwExtensions,
    };
    checkVk(vkCreateInstance(&instanceInfo, nullptr, &instance),
            "Failed to create Vulkan instance");

    checkVk(glfwCreateWindowSurface(instance, window, nullptr, &surface),
            "Failed to create Vulkan window surface");

    pickPhysicalDevice();
    vkGetPhysicalDeviceMemoryProperties(physicalDevice, &memoryProperties);
    chooseSwapchainFormat();

    VkDeviceQueueCreateInfo queueInfo{
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = queueFamily,
        .queueCount = 1,
        .pQueuePriorities = nullptr,
    };
    const float priority = 1.0F;
    queueInfo.pQueuePriorities = &priority;
    const char *deviceExtensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkPhysicalDeviceVulkan14Features features14{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,
    };
    VkPhysicalDeviceVulkan13Features features13{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &features14,
        .dynamicRendering = VK_TRUE,
    };
    VkDeviceCreateInfo deviceInfo{
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = &features13,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queueInfo,
        .enabledExtensionCount = 1,
        .ppEnabledExtensionNames = deviceExtensions,
    };
    checkVk(vkCreateDevice(physicalDevice, &deviceInfo, nullptr, &device),
            "Failed to create Vulkan device");
    vkGetDeviceQueue(device, queueFamily, 0, &queue);

    VkCommandPoolCreateInfo commandPoolInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = queueFamily,
    };
    checkVk(
        vkCreateCommandPool(device, &commandPoolInfo, nullptr, &commandPool),
        "Failed to create Vulkan command pool");
    checkVk(vkCreateCommandPool(device, &commandPoolInfo, nullptr, &uploadPool),
            "Failed to create Vulkan upload command pool");

    VkCommandBufferAllocateInfo commandBufferInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = commandPool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    checkVk(
        vkAllocateCommandBuffers(device, &commandBufferInfo, &commandBuffer),
        "Failed to allocate Vulkan command buffer");
    commandBufferInfo.commandPool = uploadPool;
    checkVk(vkAllocateCommandBuffers(device, &commandBufferInfo,
                                     &uploadCommandBuffer),
            "Failed to allocate Vulkan upload command buffer");

    VkFenceCreateInfo fenceInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    checkVk(vkCreateFence(device, &fenceInfo, nullptr, &frameFence),
            "Failed to create Vulkan frame fence");
    checkVk(vkCreateFence(device, &fenceInfo, nullptr, &uploadFence),
            "Failed to create Vulkan upload fence");
    VkSemaphoreCreateInfo semaphoreInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    checkVk(vkCreateSemaphore(device, &semaphoreInfo, nullptr,
                              &imageAvailableSemaphore),
            "Failed to create Vulkan semaphore");

    createDescriptorResources();
    createPipelines();
    createInitialVertexBuffer();
  }

  void createDescriptorResources() {
    VkDescriptorSetLayoutBinding binding{
        .binding = 0,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = 1,
        .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
    };
    VkDescriptorSetLayoutCreateInfo layoutInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding,
    };
    checkVk(vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr,
                                        &descriptorSetLayout),
            "Failed to create Vulkan descriptor set layout");

    VkDescriptorPoolSize poolSize{
        .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = kMaximumDescriptorSets,
    };
    VkDescriptorPoolCreateInfo poolInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
        .maxSets = kMaximumDescriptorSets,
        .poolSizeCount = 1,
        .pPoolSizes = &poolSize,
    };
    checkVk(vkCreateDescriptorPool(device, &poolInfo, nullptr, &descriptorPool),
            "Failed to create Vulkan descriptor pool");

    VkSamplerCreateInfo samplerInfo{
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .mipLodBias = 0.0F,
        .anisotropyEnable = VK_FALSE,
        .maxAnisotropy = 1.0F,
        .compareEnable = VK_FALSE,
        .compareOp = VK_COMPARE_OP_ALWAYS,
        .minLod = 0.0F,
        .maxLod = VK_LOD_CLAMP_NONE,
        .borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
        .unnormalizedCoordinates = VK_FALSE,
    };
    checkVk(vkCreateSampler(device, &samplerInfo, nullptr, &sampler),
            "Failed to create Vulkan sampler");

    VkPushConstantRange pushRange{
        .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        .offset = 0,
        .size = kPushConstantBytes,
    };
    VkPipelineLayoutCreateInfo pipelineLayoutInfo{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &descriptorSetLayout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &pushRange,
    };
    checkVk(vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr,
                                   &pipelineLayout),
            "Failed to create Vulkan pipeline layout");
  }

  VkShaderModule createShaderModule(const uint32_t *code, std::size_t bytes) {
    VkShaderModuleCreateInfo moduleInfo{
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = bytes,
        .pCode = code,
    };
    VkShaderModule module = VK_NULL_HANDLE;
    checkVk(vkCreateShaderModule(device, &moduleInfo, nullptr, &module),
            "Failed to create Vulkan shader module");
    return module;
  }

  VkPipeline createGraphicsPipeline(const uint32_t *vertexCode,
                                    std::size_t vertexBytes,
                                    const uint32_t *fragmentCode,
                                    std::size_t fragmentBytes, bool blending,
                                    VkBlendFactor sourceColorFactor) {
    VkShaderModule vertexModule = createShaderModule(vertexCode, vertexBytes);
    VkShaderModule fragmentModule =
        createShaderModule(fragmentCode, fragmentBytes);

    VkPipelineShaderStageCreateInfo stages[]{
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = vertexModule,
            .pName = "main",
        },
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = fragmentModule,
            .pName = "main",
        },
    };

    VkVertexInputBindingDescription bindingDescription{
        .binding = 0,
        .stride = 4U * sizeof(float),
        .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
    };
    VkVertexInputAttributeDescription attributeDescription{
        .location = 0,
        .binding = 0,
        .format = VK_FORMAT_R32G32B32A32_SFLOAT,
        .offset = 0,
    };
    VkPipelineVertexInputStateCreateInfo vertexInput{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1,
        .pVertexBindingDescriptions = &bindingDescription,
        .vertexAttributeDescriptionCount = 1,
        .pVertexAttributeDescriptions = &attributeDescription,
    };
    VkPipelineInputAssemblyStateCreateInfo inputAssembly{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        .primitiveRestartEnable = VK_FALSE,
    };
    VkPipelineViewportStateCreateInfo viewportState{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1,
    };
    VkPipelineRasterizationStateCreateInfo rasterizer{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .depthClampEnable = VK_FALSE,
        .rasterizerDiscardEnable = VK_FALSE,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_CLOCKWISE,
        .depthBiasEnable = VK_FALSE,
        .lineWidth = 1.0F,
    };
    VkPipelineMultisampleStateCreateInfo multisampling{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
        .sampleShadingEnable = VK_FALSE,
    };
    VkPipelineColorBlendAttachmentState blendAttachment{
        .blendEnable = blending ? VK_TRUE : VK_FALSE,
        .srcColorBlendFactor =
            blending ? sourceColorFactor : VK_BLEND_FACTOR_ONE,
        .dstColorBlendFactor = blending ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA
                                        : VK_BLEND_FACTOR_ZERO,
        .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor =
            blending ? sourceColorFactor : VK_BLEND_FACTOR_ONE,
        .dstAlphaBlendFactor = blending ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA
                                        : VK_BLEND_FACTOR_ZERO,
        .alphaBlendOp = VK_BLEND_OP_ADD,
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
    };
    VkPipelineColorBlendStateCreateInfo colorBlending{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .logicOpEnable = VK_FALSE,
        .logicOp = VK_LOGIC_OP_COPY,
        .attachmentCount = 1,
        .pAttachments = &blendAttachment,
    };
    const VkDynamicState dynamicStates[] = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
    };
    VkPipelineDynamicStateCreateInfo dynamicState{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2,
        .pDynamicStates = dynamicStates,
    };
    VkPipelineRenderingCreateInfo renderingInfo{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &swapchainFormat,
    };
    VkGraphicsPipelineCreateInfo pipelineInfo{
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &renderingInfo,
        .stageCount = 2,
        .pStages = stages,
        .pVertexInputState = &vertexInput,
        .pInputAssemblyState = &inputAssembly,
        .pViewportState = &viewportState,
        .pRasterizationState = &rasterizer,
        .pMultisampleState = &multisampling,
        .pColorBlendState = &colorBlending,
        .pDynamicState = &dynamicState,
        .layout = pipelineLayout,
    };
    VkPipeline pipeline = VK_NULL_HANDLE;
    const VkResult result = vkCreateGraphicsPipelines(
        device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline);
    vkDestroyShaderModule(device, vertexModule, nullptr);
    vkDestroyShaderModule(device, fragmentModule, nullptr);
    checkVk(result, "Failed to create Vulkan graphics pipeline");
    return pipeline;
  }

  void createPipelines() {
    textPipeline = createGraphicsPipeline(
        flux_shader_text_vert, sizeof(flux_shader_text_vert),
        flux_shader_text_frag, sizeof(flux_shader_text_frag), true,
        VK_BLEND_FACTOR_SRC_ALPHA);
    imagePipeline = createGraphicsPipeline(
        flux_shader_image_vert, sizeof(flux_shader_image_vert),
        flux_shader_image_frag, sizeof(flux_shader_image_frag), true,
        VK_BLEND_FACTOR_ONE);
    rectanglePipeline = createGraphicsPipeline(
        flux_shader_rect_vert, sizeof(flux_shader_rect_vert),
        flux_shader_rect_frag, sizeof(flux_shader_rect_frag), true,
        VK_BLEND_FACTOR_SRC_ALPHA);
    blurPipeline = createGraphicsPipeline(
        flux_shader_blur_vert, sizeof(flux_shader_blur_vert),
        flux_shader_blur_frag, sizeof(flux_shader_blur_frag), false,
        VK_BLEND_FACTOR_ONE);
  }

  void createInitialVertexBuffer() {
    VkBufferCreateInfo bufferInfo{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = kInitialVertexBufferSize,
        .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    checkVk(vkCreateBuffer(device, &bufferInfo, nullptr, &vertexBuffer),
            "Failed to create Vulkan vertex buffer");
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, vertexBuffer, &requirements);
    vertexBufferMemory =
        allocateMemory(requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    checkVk(vkBindBufferMemory(device, vertexBuffer, vertexBufferMemory, 0),
            "Failed to bind Vulkan vertex buffer memory");
    checkVk(vkMapMemory(device, vertexBufferMemory, 0, kInitialVertexBufferSize,
                        0, &vertexBufferMapped),
            "Failed to map Vulkan vertex buffer");
    vertexBufferSize = kInitialVertexBufferSize;
    vertexCursor = 0;
  }

  void growVertexBuffer(std::size_t requiredBytes) {
    VkDeviceSize newSize = vertexBufferSize;
    while (newSize < requiredBytes) {
      newSize *= 2U;
    }
    VkBuffer newBuffer = VK_NULL_HANDLE;
    VkDeviceMemory newMemory = VK_NULL_HANDLE;
    void *newMapped = nullptr;
    VkBufferCreateInfo bufferInfo{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = newSize,
        .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    checkVk(vkCreateBuffer(device, &bufferInfo, nullptr, &newBuffer),
            "Failed to grow Vulkan vertex buffer");
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, newBuffer, &requirements);
    newMemory =
        allocateMemory(requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    checkVk(vkBindBufferMemory(device, newBuffer, newMemory, 0),
            "Failed to bind Vulkan vertex buffer memory");
    checkVk(vkMapMemory(device, newMemory, 0, newSize, 0, &newMapped),
            "Failed to map Vulkan vertex buffer");
    std::memcpy(newMapped, vertexBufferMapped,
                static_cast<std::size_t>(vertexCursor) * 4U * sizeof(float));
    retiredVertexBuffers.push_back({vertexBuffer, vertexBufferMemory});
    vertexBuffer = newBuffer;
    vertexBufferMemory = newMemory;
    vertexBufferMapped = newMapped;
    vertexBufferSize = newSize;
  }

  uint32_t appendQuad(const std::array<float, 24> &vertices) {
    const uint32_t firstVertex = vertexCursor;
    const std::size_t requiredBytes =
        static_cast<std::size_t>(vertexCursor + 6U) * 4U * sizeof(float);
    if (requiredBytes > vertexBufferSize) {
      growVertexBuffer(requiredBytes);
    }
    auto *destination = static_cast<float *>(vertexBufferMapped) +
                        static_cast<std::size_t>(vertexCursor) * 4U;
    std::memcpy(destination, vertices.data(), sizeof(float) * 24U);
    vertexCursor += 6U;
    return firstVertex;
  }

  void drawQuad(uint32_t firstVertex) {
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(commandBuffer, 0, 1, &vertexBuffer, &offset);
    vkCmdDraw(commandBuffer, 6, 1, firstVertex, 0);
  }

  // ---------------------------------------------------------------------
  // Textures and images
  // ---------------------------------------------------------------------

  VkImageView createImageView(VkImage image, VkFormat format,
                              uint32_t mipLevels) {
    VkImageViewCreateInfo viewInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .subresourceRange =
            {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = mipLevels,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
    };
    VkImageView view = VK_NULL_HANDLE;
    checkVk(vkCreateImageView(device, &viewInfo, nullptr, &view),
            "Failed to create Vulkan image view");
    return view;
  }

  VkDescriptorSet allocateTextureDescriptor(VkImageView view) {
    VkDescriptorSetAllocateInfo allocateInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = descriptorPool,
        .descriptorSetCount = 1,
        .pSetLayouts = &descriptorSetLayout,
    };
    VkDescriptorSet descriptor = VK_NULL_HANDLE;
    checkVk(vkAllocateDescriptorSets(device, &allocateInfo, &descriptor),
            "Failed to allocate Vulkan descriptor set");
    writeTextureDescriptor(descriptor, view);
    return descriptor;
  }

  void writeTextureDescriptor(VkDescriptorSet descriptor, VkImageView view) {
    VkDescriptorImageInfo imageInfo{
        .sampler = sampler,
        .imageView = view,
        .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    };
    VkWriteDescriptorSet write{
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = descriptor,
        .dstBinding = 0,
        .dstArrayElement = 0,
        .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .pImageInfo = &imageInfo,
    };
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
  }

  void beginImageBarrier(VkCommandBuffer cmd, VkImage image,
                         VkImageLayout oldLayout, VkImageLayout newLayout,
                         VkImageAspectFlags aspect, uint32_t baseMipLevel,
                         uint32_t levelCount, VkPipelineStageFlags srcStage,
                         VkAccessFlags srcAccess, VkPipelineStageFlags dstStage,
                         VkAccessFlags dstAccess) {
    VkImageMemoryBarrier barrier{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = srcAccess,
        .dstAccessMask = dstAccess,
        .oldLayout = oldLayout,
        .newLayout = newLayout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange =
            {
                .aspectMask = aspect,
                .baseMipLevel = baseMipLevel,
                .levelCount = levelCount,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
    };
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1,
                         &barrier);
  }

  void ensureUploadRecording() {
    if (uploadActive) {
      return;
    }
    VkCommandBufferBeginInfo beginInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    checkVk(vkBeginCommandBuffer(uploadCommandBuffer, &beginInfo),
            "Failed to begin Vulkan upload command buffer");
    uploadActive = true;
  }

  void flushUploads() {
    if (!uploadActive) {
      return;
    }
    checkVk(vkEndCommandBuffer(uploadCommandBuffer),
            "Failed to end Vulkan upload command buffer");
    uploadActive = false;
    VkSubmitInfo submitInfo{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &uploadCommandBuffer,
    };
    checkVk(vkResetFences(device, 1, &uploadFence),
            "Failed to reset Vulkan upload fence");
    checkVk(vkQueueSubmit(queue, 1, &submitInfo, uploadFence),
            "Failed to submit Vulkan texture uploads");
    checkVk(vkWaitForFences(device, 1, &uploadFence, VK_TRUE, UINT64_MAX),
            "Failed while waiting for Vulkan texture uploads");
    for (StagingBuffer &staging : pendingStaging) {
      vkDestroyBuffer(device, staging.buffer, nullptr);
      vkFreeMemory(device, staging.memory, nullptr);
    }
    pendingStaging.clear();
    checkVk(vkResetCommandPool(device, uploadPool, 0),
            "Failed to reset Vulkan upload command pool");
  }

  VkBuffer createStagingBuffer(const void *data, std::size_t bytes) {
    VkBufferCreateInfo bufferInfo{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = bytes,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VkBuffer buffer = VK_NULL_HANDLE;
    checkVk(vkCreateBuffer(device, &bufferInfo, nullptr, &buffer),
            "Failed to create Vulkan staging buffer");
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, buffer, &requirements);
    VkDeviceMemory memory =
        allocateMemory(requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    checkVk(vkBindBufferMemory(device, buffer, memory, 0),
            "Failed to bind Vulkan staging buffer memory");
    void *mapped = nullptr;
    checkVk(vkMapMemory(device, memory, 0, bytes, 0, &mapped),
            "Failed to map Vulkan staging buffer");
    std::memcpy(mapped, data, bytes);
    vkUnmapMemory(device, memory);
    pendingStaging.push_back({buffer, memory});
    return buffer;
  }

  Texture createTexture(int width, int height, VkFormat format,
                        const void *pixels, std::size_t pixelBytes,
                        bool generateMips, bool useGlyphPool) {
    Texture texture;
    uint32_t mipLevels = 1;
    if (generateMips) {
      uint32_t largest = static_cast<uint32_t>(std::max(width, height));
      while (largest > 1U) {
        largest >>= 1U;
        ++mipLevels;
      }
    }

    VkImageUsageFlags usage =
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (generateMips) {
      usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    VkImageCreateInfo imageInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                   1U},
        .mipLevels = mipLevels,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    checkVk(vkCreateImage(device, &imageInfo, nullptr, &texture.image),
            "Failed to create Vulkan texture image");
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, texture.image, &requirements);
    if (useGlyphPool) {
      const auto [memory, offset] = allocateGlyphMemory(requirements);
      checkVk(vkBindImageMemory(device, texture.image, memory, offset),
              "Failed to bind Vulkan glyph image memory");
    } else {
      texture.memory =
          allocateMemory(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      checkVk(vkBindImageMemory(device, texture.image, texture.memory, 0),
              "Failed to bind Vulkan texture image memory");
    }
    texture.view = createImageView(texture.image, format, mipLevels);

    VkBuffer staging = createStagingBuffer(pixels, pixelBytes);
    ensureUploadRecording();

    beginImageBarrier(
        uploadCommandBuffer, texture.image, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 0,
        mipLevels, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkBufferImageCopy copy{};
    copy.bufferOffset = 0;
    copy.bufferRowLength = 0;
    copy.bufferImageHeight = 0;
    copy.imageSubresource = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    copy.imageOffset = {0, 0, 0};
    copy.imageExtent = {static_cast<uint32_t>(width),
                        static_cast<uint32_t>(height), 1U};
    vkCmdCopyBufferToImage(uploadCommandBuffer, staging, texture.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

    if (mipLevels == 1U) {
      beginImageBarrier(
          uploadCommandBuffer, texture.image,
          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
          0, 1, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    } else {
      beginImageBarrier(
          uploadCommandBuffer, texture.image,
          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 0,
          mipLevels, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_ACCESS_TRANSFER_READ_BIT);
      for (uint32_t level = 1; level < mipLevels; ++level) {
        beginImageBarrier(
            uploadCommandBuffer, texture.image,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
            level, 1, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        const int32_t sourceWidth = std::max(1, width >> (level - 1));
        const int32_t sourceHeight = std::max(1, height >> (level - 1));
        const int32_t targetWidth = std::max(1, width >> level);
        const int32_t targetHeight = std::max(1, height >> level);
        VkImageBlit blit{};
        blit.srcSubresource = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .mipLevel = level - 1U,
            .baseArrayLayer = 0,
            .layerCount = 1,
        };
        blit.srcOffsets[0] = {0, 0, 0};
        blit.srcOffsets[1] = {sourceWidth, sourceHeight, 1};
        blit.dstSubresource = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .mipLevel = level,
            .baseArrayLayer = 0,
            .layerCount = 1,
        };
        blit.dstOffsets[0] = {0, 0, 0};
        blit.dstOffsets[1] = {targetWidth, targetHeight, 1};
        vkCmdBlitImage(uploadCommandBuffer, texture.image,
                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, texture.image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                       VK_FILTER_LINEAR);
        beginImageBarrier(
            uploadCommandBuffer, texture.image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
            level, 1, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT);
      }
      beginImageBarrier(
          uploadCommandBuffer, texture.image,
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
          0, mipLevels, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }

    texture.descriptor = allocateTextureDescriptor(texture.view);
    return texture;
  }

  void destroyTexture(Texture &texture) {
    if (texture.descriptor != VK_NULL_HANDLE &&
        descriptorPool != VK_NULL_HANDLE) {
      vkFreeDescriptorSets(device, descriptorPool, 1, &texture.descriptor);
      texture.descriptor = VK_NULL_HANDLE;
    }
    if (texture.view != VK_NULL_HANDLE) {
      vkDestroyImageView(device, texture.view, nullptr);
      texture.view = VK_NULL_HANDLE;
    }
    if (texture.image != VK_NULL_HANDLE) {
      vkDestroyImage(device, texture.image, nullptr);
      texture.image = VK_NULL_HANDLE;
    }
    if (texture.memory != VK_NULL_HANDLE) {
      vkFreeMemory(device, texture.memory, nullptr);
      texture.memory = VK_NULL_HANDLE;
    }
  }

  // ---------------------------------------------------------------------
  // Swapchain and render targets
  // ---------------------------------------------------------------------

  void createImageResource(uint32_t width, uint32_t height, VkFormat format,
                           VkImageUsageFlags usage, VkImage &image,
                           VkDeviceMemory &memory, VkImageView &view) {
    VkImageCreateInfo imageInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {width, height, 1U},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    checkVk(vkCreateImage(device, &imageInfo, nullptr, &image),
            "Failed to create Vulkan render image");
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, image, &requirements);
    memory = allocateMemory(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    checkVk(vkBindImageMemory(device, image, memory, 0),
            "Failed to bind Vulkan render image memory");
    view = createImageView(image, format, 1);
  }

  void destroySwapchainResources() {
    if (device != VK_NULL_HANDLE) {
      vkDeviceWaitIdle(device);
      for (VkSemaphore semaphore : renderFinishedSemaphores) {
        vkDestroySemaphore(device, semaphore, nullptr);
      }
      renderFinishedSemaphores.clear();
      for (VkImageView view : swapchainViews) {
        vkDestroyImageView(device, view, nullptr);
      }
      swapchainViews.clear();
      swapchainImages.clear();
      if (swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(device, swapchain, nullptr);
        swapchain = VK_NULL_HANDLE;
      }
      if (sceneView != VK_NULL_HANDLE) {
        vkDestroyImageView(device, sceneView, nullptr);
        sceneView = VK_NULL_HANDLE;
      }
      if (sceneImage != VK_NULL_HANDLE) {
        vkDestroyImage(device, sceneImage, nullptr);
        sceneImage = VK_NULL_HANDLE;
      }
      if (sceneMemory != VK_NULL_HANDLE) {
        vkFreeMemory(device, sceneMemory, nullptr);
        sceneMemory = VK_NULL_HANDLE;
      }
      if (blurView != VK_NULL_HANDLE) {
        vkDestroyImageView(device, blurView, nullptr);
        blurView = VK_NULL_HANDLE;
      }
      if (blurImage != VK_NULL_HANDLE) {
        vkDestroyImage(device, blurImage, nullptr);
        blurImage = VK_NULL_HANDLE;
      }
      if (blurMemory != VK_NULL_HANDLE) {
        vkFreeMemory(device, blurMemory, nullptr);
        blurMemory = VK_NULL_HANDLE;
      }
    }
    sceneLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    blurLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    swapchainWidth = 0;
    swapchainHeight = 0;
    swapchainOutOfDate = false;
  }

  void createSwapchainResources(int requestedWidth, int requestedHeight) {
    VkSurfaceCapabilitiesKHR capabilities{};
    checkVk(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice, surface,
                                                      &capabilities),
            "Failed to query Vulkan surface capabilities");

    uint32_t width = static_cast<uint32_t>(std::clamp(
        requestedWidth, static_cast<int>(capabilities.minImageExtent.width),
        static_cast<int>(capabilities.maxImageExtent.width)));
    uint32_t height = static_cast<uint32_t>(std::clamp(
        requestedHeight, static_cast<int>(capabilities.minImageExtent.height),
        static_cast<int>(capabilities.maxImageExtent.height)));
    width = std::max(width, 1U);
    height = std::max(height, 1U);
    if (capabilities.currentExtent.width !=
            std::numeric_limits<uint32_t>::max() &&
        capabilities.currentExtent.height !=
            std::numeric_limits<uint32_t>::max()) {
      width = capabilities.currentExtent.width;
      height = capabilities.currentExtent.height;
    }
    if ((capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ==
        0U) {
      throw std::runtime_error(
          "Vulkan swapchain does not support transfer destination usage");
    }

    uint32_t imageCount = capabilities.minImageCount + 1U;
    if (capabilities.maxImageCount > 0 &&
        imageCount > capabilities.maxImageCount) {
      imageCount = capabilities.maxImageCount;
    }
    VkCompositeAlphaFlagBitsKHR compositeAlpha =
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if ((capabilities.supportedCompositeAlpha &
         VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) == 0U) {
      if ((capabilities.supportedCompositeAlpha &
           VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) != 0U) {
        compositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
      } else if ((capabilities.supportedCompositeAlpha &
                  VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR) != 0U) {
        compositeAlpha = VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;
      } else {
        compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
      }
    }

    VkSwapchainCreateInfoKHR swapchainInfo{
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = surface,
        .minImageCount = imageCount,
        .imageFormat = swapchainFormat,
        .imageColorSpace = swapchainColorSpace,
        .imageExtent = {width, height},
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = capabilities.currentTransform,
        .compositeAlpha = compositeAlpha,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR,
        .clipped = VK_TRUE,
        .oldSwapchain = VK_NULL_HANDLE,
    };
    checkVk(vkCreateSwapchainKHR(device, &swapchainInfo, nullptr, &swapchain),
            "Failed to create Vulkan swapchain");

    uint32_t actualImageCount = 0;
    vkGetSwapchainImagesKHR(device, swapchain, &actualImageCount, nullptr);
    swapchainImages.resize(actualImageCount);
    vkGetSwapchainImagesKHR(device, swapchain, &actualImageCount,
                            swapchainImages.data());
    swapchainViews.reserve(actualImageCount);
    renderFinishedSemaphores.reserve(actualImageCount);
    VkSemaphoreCreateInfo semaphoreInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (const VkImage image : swapchainImages) {
      swapchainViews.push_back(createImageView(image, swapchainFormat, 1));
      VkSemaphore semaphore = VK_NULL_HANDLE;
      checkVk(vkCreateSemaphore(device, &semaphoreInfo, nullptr, &semaphore),
              "Failed to create Vulkan semaphore");
      renderFinishedSemaphores.push_back(semaphore);
    }

    createImageResource(width, height, swapchainFormat,
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                            VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                        sceneImage, sceneMemory, sceneView);
    sceneLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    createImageResource(width, height, swapchainFormat,
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                            VK_IMAGE_USAGE_SAMPLED_BIT,
                        blurImage, blurMemory, blurView);
    blurLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (blurDescriptor == VK_NULL_HANDLE) {
      blurDescriptor = allocateTextureDescriptor(blurView);
    } else {
      writeTextureDescriptor(blurDescriptor, blurView);
    }

    swapchainWidth = width;
    swapchainHeight = height;
    swapchainOutOfDate = false;
  }

  void ensureSwapchainSize(int width, int height) {
    if (swapchain != VK_NULL_HANDLE && !swapchainOutOfDate &&
        width == static_cast<int>(swapchainWidth) &&
        height == static_cast<int>(swapchainHeight)) {
      return;
    }
    destroySwapchainResources();
    createSwapchainResources(width, height);
  }

  // ---------------------------------------------------------------------
  // Frame recording
  // ---------------------------------------------------------------------

  void beginFrame(int width, int height) {
    if (frameActive) {
      return;
    }
    ensureSwapchainSize(width, height);
    checkVk(vkResetCommandPool(device, commandPool, 0),
            "Failed to reset Vulkan frame command pool");
    VkCommandBufferBeginInfo beginInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    checkVk(vkBeginCommandBuffer(commandBuffer, &beginInfo),
            "Failed to begin Vulkan frame command buffer");
    frameActive = true;
    frameWidth = static_cast<int>(swapchainWidth);
    frameHeight = static_cast<int>(swapchainHeight);
    vertexCursor = 0;
    sceneHasContent = false;
  }

  void beginRenderPass(bool clear, const VkRect2D *scissor) {
    if (sceneLayout == VK_IMAGE_LAYOUT_UNDEFINED) {
      clear = true;
    }
    VkPipelineStageFlags sourceStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    VkAccessFlags sourceAccess = 0;
    if (sceneLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
      sourceStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
      sourceAccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    } else if (sceneLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
      sourceStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
      sourceAccess = VK_ACCESS_TRANSFER_READ_BIT;
    } else if (sceneLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
      sourceStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
      sourceAccess = VK_ACCESS_TRANSFER_WRITE_BIT;
    }
    beginImageBarrier(commandBuffer, sceneImage, sceneLayout,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, sourceStage,
                      sourceAccess,
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    sceneLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkClearValue clearValue{};
    clearValue.color.float32[0] = srgbToLinear(0.10F);
    clearValue.color.float32[1] = srgbToLinear(0.12F);
    clearValue.color.float32[2] = srgbToLinear(0.16F);
    clearValue.color.float32[3] = 1.0F;
    VkRenderingAttachmentInfo attachment{
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = sceneView,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp =
            clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue = clearValue,
    };
    VkRenderingInfo renderingInfo{
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = {{0, 0},
                       {static_cast<uint32_t>(frameWidth),
                        static_cast<uint32_t>(frameHeight)}},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment,
    };
    vkCmdBeginRendering(commandBuffer, &renderingInfo);
    VkViewport viewport{
        .x = 0.0F,
        .y = 0.0F,
        .width = static_cast<float>(frameWidth),
        .height = static_cast<float>(frameHeight),
        .minDepth = 0.0F,
        .maxDepth = 1.0F,
    };
    vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    const VkRect2D fullScissor{
        .offset = {0, 0},
        .extent = {static_cast<uint32_t>(frameWidth),
                   static_cast<uint32_t>(frameHeight)},
    };
    const VkRect2D activeScissor = scissor != nullptr ? *scissor : fullScissor;
    vkCmdSetScissor(commandBuffer, 0, 1, &activeScissor);
    sceneHasContent = true;
  }

  void endRenderPass() { vkCmdEndRendering(commandBuffer); }

  void drawRectangles(std::span<const RectItem> rectangles) {
    if (rectangles.empty()) {
      return;
    }
    vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                      rectanglePipeline);
    for (const RectItem &rectangle : rectangles) {
      if (rectangle.width <= 0.0F || rectangle.height <= 0.0F) {
        continue;
      }
      const RectanglePush push{
          .viewportX = static_cast<float>(frameWidth),
          .viewportY = static_cast<float>(frameHeight),
          .sizeX = rectangle.width,
          .sizeY = rectangle.height,
          .radius = rectangle.radius,
          .colorR = rectangle.color[0],
          .colorG = rectangle.color[1],
          .colorB = rectangle.color[2],
          .opacity = std::clamp(rectangle.opacity, 0.0F, 1.0F),
      };
      vkCmdPushConstants(commandBuffer, pipelineLayout,
                         VK_SHADER_STAGE_VERTEX_BIT |
                             VK_SHADER_STAGE_FRAGMENT_BIT,
                         0, sizeof(push), &push);
      const std::array<float, 24> vertices{
          rectangle.x,
          rectangle.y,
          0.0F,
          0.0F,
          rectangle.x,
          rectangle.y + rectangle.height,
          0.0F,
          rectangle.height,
          rectangle.x + rectangle.width,
          rectangle.y + rectangle.height,
          rectangle.width,
          rectangle.height,
          rectangle.x,
          rectangle.y,
          0.0F,
          0.0F,
          rectangle.x + rectangle.width,
          rectangle.y + rectangle.height,
          rectangle.width,
          rectangle.height,
          rectangle.x + rectangle.width,
          rectangle.y,
          rectangle.width,
          0.0F,
      };
      drawQuad(appendQuad(vertices));
    }
  }

  void drawImages(std::span<const ImageItem> images) {
    if (images.empty()) {
      return;
    }
    vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                      imagePipeline);
    for (const ImageItem &item : images) {
      if (item.width <= 0.0F || item.height <= 0.0F || item.opacity <= 0.0F) {
        continue;
      }
      auto texture = imageTextures.find(item.path);
      if (texture == imageTextures.end()) {
        texture =
            imageTextures.emplace(item.path, loadImageTexture(item.path)).first;
      }
      const VkDescriptorSet descriptor = texture->second.texture.descriptor;
      vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              pipelineLayout, 0, 1, &descriptor, 0, nullptr);
      const ImagePush push{
          .viewportX = static_cast<float>(frameWidth),
          .viewportY = static_cast<float>(frameHeight),
          .opacity = std::clamp(item.opacity, 0.0F, 1.0F),
          .circular = item.circular ? 1.0F : 0.0F,
          .tintR = item.tint[0],
          .tintG = item.tint[1],
          .tintB = item.tint[2],
          .themed = item.themed ? 1.0F : 0.0F,
      };
      vkCmdPushConstants(commandBuffer, pipelineLayout,
                         VK_SHADER_STAGE_VERTEX_BIT |
                             VK_SHADER_STAGE_FRAGMENT_BIT,
                         0, sizeof(push), &push);
      const std::array<float, 24> vertices{
          item.x,
          item.y,
          0.0F,
          0.0F,
          item.x,
          item.y + item.height,
          0.0F,
          1.0F,
          item.x + item.width,
          item.y + item.height,
          1.0F,
          1.0F,
          item.x,
          item.y,
          0.0F,
          0.0F,
          item.x + item.width,
          item.y + item.height,
          1.0F,
          1.0F,
          item.x + item.width,
          item.y,
          1.0F,
          0.0F,
      };
      drawQuad(appendQuad(vertices));
    }
  }

  void drawText(std::span<const TextItem> text) {
    if (text.empty()) {
      return;
    }
    vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                      textPipeline);
    for (const TextItem &item : text) {
      float cursorX = item.x;
      FT_UInt previousGlyph = 0;
      const TextPush push{
          .viewportX = static_cast<float>(frameWidth),
          .viewportY = static_cast<float>(frameHeight),
          .colorR = item.color[0],
          .colorG = item.color[1],
          .colorB = item.color[2],
          .opacity = std::clamp(item.opacity, 0.0F, 1.0F),
      };
      vkCmdPushConstants(commandBuffer, pipelineLayout,
                         VK_SHADER_STAGE_VERTEX_BIT |
                             VK_SHADER_STAGE_FRAGMENT_BIT,
                         0, sizeof(push), &push);
      for (std::size_t offset = 0; offset < item.text.size();) {
        const DecodedCodepoint decoded = decodeCodepoint(item.text, offset);
        const Character &character = characterForCodepoint(decoded.value);
        offset += decoded.length;
        cursorX += kerning(previousGlyph, character.glyphIndex);
        const float x =
            std::round(cursorX + static_cast<float>(character.bearingX));
        const float y =
            std::round(item.baseline - static_cast<float>(character.bearingY));
        const float rasterScale = static_cast<float>(kFontRasterScale);
        const float glyphWidth =
            static_cast<float>(character.width) / rasterScale;
        const float glyphHeight =
            static_cast<float>(character.height) / rasterScale;
        if (character.texture.image != VK_NULL_HANDLE) {
          const VkDescriptorSet descriptor = character.texture.descriptor;
          vkCmdBindDescriptorSets(
              commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0,
              1, &descriptor, 0, nullptr);
          const std::array<float, 24> vertices{
              x,
              y,
              0.0F,
              0.0F,
              x,
              y + glyphHeight,
              0.0F,
              1.0F,
              x + glyphWidth,
              y + glyphHeight,
              1.0F,
              1.0F,
              x,
              y,
              0.0F,
              0.0F,
              x + glyphWidth,
              y + glyphHeight,
              1.0F,
              1.0F,
              x + glyphWidth,
              y,
              1.0F,
              0.0F,
          };
          drawQuad(appendQuad(vertices));
        }
        cursorX += character.advance;
        previousGlyph = character.glyphIndex;
      }
    }
  }

  void drawScene(int width, int height, std::span<const RectItem> rectangles,
                 std::span<const TextItem> text,
                 std::span<const ImageItem> images) {
    if (width <= 0 || height <= 0) {
      return;
    }
    if (!frameActive) {
      beginFrame(width, height);
    }
    beginRenderPass(true, nullptr);
    drawRectangles(rectangles);
    drawImages(images);
    drawText(text);
    endRenderPass();
  }

  void drawOverlayItems(int width, int height,
                        std::span<const RectItem> rectangles,
                        std::span<const TextItem> text,
                        std::span<const ImageItem> images,
                        const VkRect2D *scissor) {
    if (width <= 0 || height <= 0) {
      return;
    }
    if (!frameActive) {
      beginFrame(width, height);
    }
    beginRenderPass(false, scissor);
    drawRectangles(rectangles);
    drawImages(images);
    drawText(text);
    endRenderPass();
  }

  void blurScene(int width, int height, float amount) {
    if (width <= 0 || height <= 0 || amount <= 0.0F || !frameActive ||
        blurImage == VK_NULL_HANDLE) {
      return;
    }
    // The scene is currently a color attachment. Copy it into the blur
    // texture, then blend a blurred fullscreen quad back over the scene.
    if (sceneLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
      beginImageBarrier(
          commandBuffer, sceneImage, sceneLayout,
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1,
          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_ACCESS_TRANSFER_READ_BIT);
      sceneLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    }

    VkPipelineStageFlags blurSourceStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    VkAccessFlags blurSourceAccess = 0;
    if (blurLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
      blurSourceStage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      blurSourceAccess = VK_ACCESS_SHADER_READ_BIT;
    }
    beginImageBarrier(commandBuffer, blurImage, blurLayout,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, blurSourceStage,
                      blurSourceAccess, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_TRANSFER_WRITE_BIT);
    blurLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

    VkImageCopy copy{};
    copy.srcSubresource = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    copy.dstSubresource = copy.srcSubresource;
    copy.extent = {static_cast<uint32_t>(frameWidth),
                   static_cast<uint32_t>(frameHeight), 1U};
    vkCmdCopyImage(commandBuffer, sceneImage,
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, blurImage,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    beginImageBarrier(
        commandBuffer, blurImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 0,
        1, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    blurLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    beginRenderPass(false, nullptr);
    vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                      blurPipeline);
    const VkDescriptorSet descriptor = blurDescriptor;
    vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            pipelineLayout, 0, 1, &descriptor, 0, nullptr);
    const BlurPush push{
        .viewportX = static_cast<float>(frameWidth),
        .viewportY = static_cast<float>(frameHeight),
        .texelSizeX = 1.0F / static_cast<float>(frameWidth),
        .texelSizeY = 1.0F / static_cast<float>(frameHeight),
        .amount = std::clamp(amount, 0.0F, 1.0F),
    };
    vkCmdPushConstants(commandBuffer, pipelineLayout,
                       VK_SHADER_STAGE_VERTEX_BIT |
                           VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(push), &push);
    const float widthF = static_cast<float>(frameWidth);
    const float heightF = static_cast<float>(frameHeight);
    const std::array<float, 24> vertices{
        0.0F,   0.0F,    0.0F, 0.0F, 0.0F,   heightF, 0.0F, 1.0F,
        widthF, heightF, 1.0F, 1.0F, 0.0F,   0.0F,    0.0F, 0.0F,
        widthF, heightF, 1.0F, 1.0F, widthF, 0.0F,    1.0F, 0.0F,
    };
    drawQuad(appendQuad(vertices));
    endRenderPass();
  }

  void presentFrame() {
    if (!frameActive) {
      return;
    }
    flushUploads();
    if (sceneLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
      beginImageBarrier(
          commandBuffer, sceneImage, sceneLayout,
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1,
          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_ACCESS_TRANSFER_READ_BIT);
      sceneLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    }

    uint32_t imageIndex = 0;
    const VkResult acquireResult = vkAcquireNextImageKHR(
        device, swapchain, UINT64_MAX, imageAvailableSemaphore, VK_NULL_HANDLE,
        &imageIndex);
    if (acquireResult == VK_ERROR_OUT_OF_DATE_KHR) {
      checkVk(vkEndCommandBuffer(commandBuffer),
              "Failed to end Vulkan command buffer");
      frameActive = false;
      swapchainOutOfDate = true;
      return;
    }
    if (acquireResult != VK_SUCCESS && acquireResult != VK_SUBOPTIMAL_KHR) {
      throw std::runtime_error("Failed to acquire Vulkan swapchain image");
    }
    const bool acquireSuboptimal = acquireResult == VK_SUBOPTIMAL_KHR;

    beginImageBarrier(
        commandBuffer, swapchainImages[imageIndex], VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT);
    VkImageCopy copy{};
    copy.srcSubresource = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    copy.dstSubresource = copy.srcSubresource;
    copy.extent = {swapchainWidth, swapchainHeight, 1U};
    vkCmdCopyImage(commandBuffer, sceneImage,
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   swapchainImages[imageIndex],
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    beginImageBarrier(
        commandBuffer, swapchainImages[imageIndex],
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
    checkVk(vkEndCommandBuffer(commandBuffer),
            "Failed to end Vulkan frame command buffer");

    VkSemaphore signalSemaphore = renderFinishedSemaphores[imageIndex];
    VkSubmitInfo submitInfo{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &imageAvailableSemaphore,
        .pWaitDstStageMask = nullptr,
        .commandBufferCount = 1,
        .pCommandBuffers = &commandBuffer,
        .signalSemaphoreCount = 1,
        .pSignalSemaphores = &signalSemaphore,
    };
    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    submitInfo.pWaitDstStageMask = &waitStage;
    checkVk(vkResetFences(device, 1, &frameFence),
            "Failed to reset Vulkan frame fence");
    checkVk(vkQueueSubmit(queue, 1, &submitInfo, frameFence),
            "Failed to submit Vulkan frame");

    VkPresentInfoKHR presentInfo{
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &signalSemaphore,
        .swapchainCount = 1,
        .pSwapchains = &swapchain,
        .pImageIndices = &imageIndex,
    };
    const VkResult presentResult = vkQueuePresentKHR(queue, &presentInfo);
    if (presentResult == VK_ERROR_OUT_OF_DATE_KHR ||
        presentResult == VK_SUBOPTIMAL_KHR || acquireSuboptimal) {
      swapchainOutOfDate = true;
    } else if (presentResult != VK_SUCCESS) {
      throw std::runtime_error("Failed to present Vulkan swapchain image");
    }
    checkVk(vkWaitForFences(device, 1, &frameFence, VK_TRUE, UINT64_MAX),
            "Failed while waiting for Vulkan frame");
    for (RetiredBuffer &retired : retiredVertexBuffers) {
      vkDestroyBuffer(device, retired.buffer, nullptr);
      vkFreeMemory(device, retired.memory, nullptr);
    }
    retiredVertexBuffers.clear();
    frameActive = false;
  }

  // ---------------------------------------------------------------------
  // Font and image loading
  // ---------------------------------------------------------------------

  static std::string systemFontPath() {
    if (FcInit() == 0) {
      return {};
    }

    FcPattern *pattern = FcPatternCreate();
    if (pattern == nullptr) {
      return {};
    }
    FcPatternAddString(pattern, FC_FAMILY,
                       reinterpret_cast<const FcChar8 *>("sans-serif"));
    FcConfigSubstitute(nullptr, pattern, FcMatchPattern);
    FcDefaultSubstitute(pattern);

    FcResult result = FcResultNoMatch;
    FcPattern *match = FcFontMatch(nullptr, pattern, &result);
    std::string path;
    if (match != nullptr) {
      FcChar8 *file = nullptr;
      if (FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch) {
        path = reinterpret_cast<const char *>(file);
      }
      FcPatternDestroy(match);
    }
    FcPatternDestroy(pattern);
    return path;
  }

  void loadFont() {
    if (FT_Init_FreeType(&library) != 0) {
      throw std::runtime_error("Failed to initialize FreeType");
    }

    const std::string path = systemFontPath();
    if (path.empty() || FT_New_Face(library, path.c_str(), 0, &face) != 0) {
      throw std::runtime_error("Could not load a system font; install "
                               "fontconfig and a font package");
    }

    currentFontPath = path;
    currentFontFamily =
        face->family_name != nullptr ? face->family_name : "Unknown";
    currentFontStyle =
        face->style_name != nullptr ? face->style_name : "Regular";
    setFontSize(kDefaultFontSize);
  }

  Character rasterizeCharacter(char32_t codepoint) {
    FT_ULong loadedCodepoint = static_cast<FT_ULong>(codepoint);
    constexpr FT_Int32 loadFlags = FT_LOAD_RENDER | FT_LOAD_TARGET_LIGHT;
    if (FT_Load_Char(face, loadedCodepoint, loadFlags) != 0) {
      loadedCodepoint = static_cast<FT_ULong>(U'?');
      if (FT_Load_Char(face, loadedCodepoint, loadFlags) != 0) {
        return {};
      }
    }

    const FT_Bitmap &bitmap = face->glyph->bitmap;
    Character character{
        .glyphIndex = FT_Get_Char_Index(face, loadedCodepoint),
        .width = static_cast<int>(bitmap.width),
        .height = static_cast<int>(bitmap.rows),
        .bearingX = static_cast<float>(face->glyph->bitmap_left) /
                    static_cast<float>(kFontRasterScale),
        .bearingY = static_cast<float>(face->glyph->bitmap_top) /
                    static_cast<float>(kFontRasterScale),
        .advance = static_cast<float>(face->glyph->advance.x) /
                   (64.0F * static_cast<float>(kFontRasterScale)),
    };

    if (bitmap.width <= 0 || bitmap.rows <= 0) {
      return character;
    }

    std::vector<unsigned char> pixels(static_cast<std::size_t>(bitmap.width) *
                                      bitmap.rows);
    const int pitch = bitmap.pitch >= 0 ? bitmap.pitch : -bitmap.pitch;
    for (int row = 0; row < static_cast<int>(bitmap.rows); ++row) {
      const int sourceRow =
          bitmap.pitch >= 0 ? row : static_cast<int>(bitmap.rows) - 1 - row;
      const unsigned char *source =
          bitmap.buffer + static_cast<std::ptrdiff_t>(sourceRow) * pitch;
      unsigned char *destination =
          pixels.data() + static_cast<std::size_t>(row) * bitmap.width;
      for (int column = 0; column < static_cast<int>(bitmap.width); ++column) {
        if (bitmap.pixel_mode == FT_PIXEL_MODE_GRAY) {
          const unsigned int sample = source[column];
          const unsigned int levels =
              std::max(2U, static_cast<unsigned int>(bitmap.num_grays));
          destination[column] = static_cast<unsigned char>(
              std::min(255U, sample * 255U / (levels - 1U)));
        } else if (bitmap.pixel_mode == FT_PIXEL_MODE_MONO) {
          const unsigned char mask =
              static_cast<unsigned char>(0x80U >> (column % 8));
          destination[column] = (source[column / 8] & mask) != 0 ? 255 : 0;
        } else if (bitmap.pixel_mode == FT_PIXEL_MODE_BGRA) {
          destination[column] = source[column * 4 + 3];
        } else {
          return {};
        }
      }
    }

    character.texture =
        createTexture(character.width, character.height, VK_FORMAT_R8_UNORM,
                      pixels.data(), pixels.size(), false, true);
    return character;
  }

  void clearCharacters() {
    flushUploads();
    for (auto &[codepoint, character] : characters) {
      static_cast<void>(codepoint);
      destroyTexture(character.texture);
    }
    characters.clear();
    for (GlyphBlock &block : glyphBlocks) {
      vkFreeMemory(device, block.memory, nullptr);
    }
    glyphBlocks.clear();
  }

  void loadBasicCharacters() {
    for (char32_t codepoint = 0; codepoint < 128; ++codepoint) {
      characters.emplace(codepoint, rasterizeCharacter(codepoint));
    }
  }

  Character &characterForCodepoint(char32_t codepoint) {
    const auto found = characters.find(codepoint);
    if (found != characters.end()) {
      return found->second;
    }
    return characters.emplace(codepoint, rasterizeCharacter(codepoint))
        .first->second;
  }

  ImageTexture loadImageTexture(const std::string &path) {
    int imageWidth = 0;
    int imageHeight = 0;
    std::vector<unsigned char> pixels;
    if (std::filesystem::path(path).extension() == ".svg") {
      GError *error = nullptr;
      RsvgHandle *handle = rsvg_handle_new_from_file(path.c_str(), &error);
      if (handle == nullptr) {
        const std::string detail =
            error != nullptr ? error->message : "unknown error";
        if (error != nullptr)
          g_error_free(error);
        throw std::runtime_error("Could not read SVG asset '" + path +
                                 "': " + detail);
      }

      double intrinsicWidth = 0.0;
      double intrinsicHeight = 0.0;
      if (!rsvg_handle_get_intrinsic_size_in_pixels(handle, &intrinsicWidth,
                                                    &intrinsicHeight)) {
        intrinsicWidth = 128.0;
        intrinsicHeight = 128.0;
      }
      if (!std::isfinite(intrinsicWidth) || !std::isfinite(intrinsicHeight) ||
          intrinsicWidth <= 0.0 || intrinsicHeight <= 0.0 ||
          intrinsicWidth > 4096.0 || intrinsicHeight > 4096.0) {
        g_object_unref(handle);
        throw std::runtime_error("SVG asset has invalid dimensions: " + path);
      }

      constexpr double kMaximumRasterExtent = 512.0;
      const double rasterFactor =
          std::min(1.0, kMaximumRasterExtent /
                            std::max(intrinsicWidth, intrinsicHeight));
      imageWidth = std::max(
          1, static_cast<int>(std::ceil(intrinsicWidth * rasterFactor)));
      imageHeight = std::max(
          1, static_cast<int>(std::ceil(intrinsicHeight * rasterFactor)));
      cairo_surface_t *cairoSurface = cairo_image_surface_create(
          CAIRO_FORMAT_ARGB32, imageWidth, imageHeight);
      if (cairo_surface_status(cairoSurface) != CAIRO_STATUS_SUCCESS) {
        const std::string detail =
            cairo_status_to_string(cairo_surface_status(cairoSurface));
        cairo_surface_destroy(cairoSurface);
        g_object_unref(handle);
        throw std::runtime_error("Could not allocate SVG surface for '" + path +
                                 "': " + detail);
      }
      cairo_t *context = cairo_create(cairoSurface);
      const RsvgRectangle viewport{0.0, 0.0, static_cast<double>(imageWidth),
                                   static_cast<double>(imageHeight)};
      const gboolean rendered =
          rsvg_handle_render_document(handle, context, &viewport, &error);
      const cairo_status_t contextStatus = cairo_status(context);
      cairo_destroy(context);
      g_object_unref(handle);
      if (!rendered || contextStatus != CAIRO_STATUS_SUCCESS) {
        std::string detail = error != nullptr
                                 ? error->message
                                 : cairo_status_to_string(contextStatus);
        if (error != nullptr)
          g_error_free(error);
        cairo_surface_destroy(cairoSurface);
        throw std::runtime_error("Could not render SVG asset '" + path +
                                 "': " + detail);
      }
      if (error != nullptr)
        g_error_free(error);

      cairo_surface_flush(cairoSurface);
      const auto *source = reinterpret_cast<const std::uint32_t *>(
          cairo_image_surface_get_data(cairoSurface));
      const int stride = cairo_image_surface_get_stride(cairoSurface) /
                         static_cast<int>(sizeof(std::uint32_t));
      pixels.resize(static_cast<std::size_t>(imageWidth) * imageHeight * 4U);
      for (int y = 0; y < imageHeight; ++y) {
        for (int x = 0; x < imageWidth; ++x) {
          const std::uint32_t argb = source[y * stride + x];
          const std::size_t offset =
              (static_cast<std::size_t>(y) * imageWidth + x) * 4U;
          pixels[offset] = static_cast<unsigned char>((argb >> 16U) & 0xFFU);
          pixels[offset + 1U] =
              static_cast<unsigned char>((argb >> 8U) & 0xFFU);
          pixels[offset + 2U] = static_cast<unsigned char>(argb & 0xFFU);
          pixels[offset + 3U] =
              static_cast<unsigned char>((argb >> 24U) & 0xFFU);
        }
      }
      cairo_surface_destroy(cairoSurface);
    } else {
      struct ImageGuard {
        png_image image{};
        ~ImageGuard() { png_image_free(&image); }
      };
      ImageGuard guard;
      png_image &pngImage = guard.image;
      pngImage.version = PNG_IMAGE_VERSION;
      if (png_image_begin_read_from_file(&pngImage, path.c_str()) == 0) {
        const std::string detail = pngImage.message;
        throw std::runtime_error("Could not read image asset '" + path +
                                 "': " + detail);
      }
      if (pngImage.width == 0 || pngImage.height == 0 ||
          pngImage.width > 4096 || pngImage.height > 4096) {
        throw std::runtime_error("Image asset has invalid dimensions: " + path);
      }
      imageWidth = static_cast<int>(pngImage.width);
      imageHeight = static_cast<int>(pngImage.height);
      pngImage.format = PNG_FORMAT_RGBA;
      pixels.resize(static_cast<std::size_t>(PNG_IMAGE_SIZE(pngImage)));
      if (png_image_finish_read(&pngImage, nullptr, pixels.data(), 0,
                                nullptr) == 0) {
        const std::string detail = pngImage.message;
        throw std::runtime_error("Could not decode image asset '" + path +
                                 "': " + detail);
      }
      for (std::size_t offset = 0; offset + 3U < pixels.size(); offset += 4U) {
        const unsigned int alpha = pixels[offset + 3U];
        for (std::size_t channel = 0; channel < 3U; ++channel) {
          pixels[offset + channel] = static_cast<unsigned char>(
              (static_cast<unsigned int>(pixels[offset + channel]) * alpha +
               127U) /
              255U);
        }
      }
    }

    ImageTexture result;
    result.width = imageWidth;
    result.height = imageHeight;
    result.texture =
        createTexture(imageWidth, imageHeight, VK_FORMAT_R8G8B8A8_UNORM,
                      pixels.data(), pixels.size(), true, false);
    return result;
  }

  void setFontSize(int size) {
    if (size < kMinimumFontSize || size > kMaximumFontSize) {
      throw std::invalid_argument("Font size must be between 12 and 30 pixels");
    }
    if (size == currentFontSize) {
      return;
    }
    if (FT_Set_Pixel_Sizes(
            face, 0, static_cast<FT_UInt>(size * kFontRasterScale)) != 0) {
      throw std::runtime_error("Failed to set the font size");
    }
    clearCharacters();
    loadBasicCharacters();
    currentFontSize = size;
  }

  void setFontFace(const std::string &path) {
    if (path == currentFontPath) {
      return;
    }
    FT_Face newFace = nullptr;
    if (FT_New_Face(library, path.c_str(), 0, &newFace) != 0) {
      throw std::runtime_error("Could not load font face: " + path);
    }
    if (FT_Set_Pixel_Sizes(
            newFace, 0,
            static_cast<FT_UInt>(currentFontSize * kFontRasterScale)) != 0) {
      FT_Done_Face(newFace);
      throw std::runtime_error("Could not set the selected font size");
    }

    FT_Face oldFace = face;
    face = newFace;
    currentFontPath = path;
    currentFontFamily =
        face->family_name != nullptr ? face->family_name : "Unknown";
    currentFontStyle =
        face->style_name != nullptr ? face->style_name : "Regular";
    clearCharacters();
    loadBasicCharacters();
    FT_Done_Face(oldFace);
  }

  std::vector<FontFace> fontFaces() {
    if (fontFacesDiscovered) {
      return availableFontFaces;
    }

    std::set<std::string> seenPaths;
    availableFontFaces.clear();
    if (FcInit() != 0) {
      FcPattern *pattern = FcPatternCreate();
      FcObjectSet *objects =
          FcObjectSetBuild(FC_FILE, FC_FAMILY, FC_STYLE, nullptr);
      FcFontSet *fontSet = pattern != nullptr && objects != nullptr
                               ? FcFontList(nullptr, pattern, objects)
                               : nullptr;
      if (fontSet != nullptr) {
        for (int index = 0; index < fontSet->nfont; ++index) {
          FcPattern *font = fontSet->fonts[index];
          FcChar8 *file = nullptr;
          FcChar8 *family = nullptr;
          FcChar8 *style = nullptr;
          if (FcPatternGetString(font, FC_FILE, 0, &file) != FcResultMatch ||
              FcPatternGetString(font, FC_FAMILY, 0, &family) !=
                  FcResultMatch) {
            continue;
          }
          const std::string path = reinterpret_cast<const char *>(file);
          const std::string extension =
              std::filesystem::path(path).extension().string();
          if (extension != ".ttf" && extension != ".otf" &&
              extension != ".ttc" && extension != ".TTF" &&
              extension != ".OTF" && extension != ".TTC") {
            continue;
          }
          if (!seenPaths.insert(path).second) {
            continue;
          }
          const std::string styleName =
              FcPatternGetString(font, FC_STYLE, 0, &style) == FcResultMatch
                  ? reinterpret_cast<const char *>(style)
                  : "Regular";
          availableFontFaces.push_back(
              {path, reinterpret_cast<const char *>(family), styleName});
        }
        FcFontSetDestroy(fontSet);
      }
      if (objects != nullptr) {
        FcObjectSetDestroy(objects);
      }
      if (pattern != nullptr) {
        FcPatternDestroy(pattern);
      }
    }
    if (!currentFontPath.empty() && seenPaths.insert(currentFontPath).second) {
      availableFontFaces.push_back(
          {currentFontPath, currentFontFamily, currentFontStyle});
    }
    std::sort(availableFontFaces.begin(), availableFontFaces.end(),
              [](const FontFace &left, const FontFace &right) {
                if (left.family != right.family) {
                  return left.family < right.family;
                }
                if (left.style != right.style) {
                  return left.style < right.style;
                }
                return left.path < right.path;
              });
    fontFacesDiscovered = true;
    return availableFontFaces;
  }

  float measureText(std::string_view text) {
    float width = 0.0F;
    FT_UInt previousGlyph = 0;
    for (std::size_t offset = 0; offset < text.size();) {
      const DecodedCodepoint decoded = decodeCodepoint(text, offset);
      const Character &character = characterForCodepoint(decoded.value);
      width += kerning(previousGlyph, character.glyphIndex) + character.advance;
      previousGlyph = character.glyphIndex;
      offset += decoded.length;
    }
    return width;
  }

  float baselineForCenter(float centerY) const {
    const float scale = 64.0F * static_cast<float>(kFontRasterScale);
    const float ascender =
        static_cast<float>(face->size->metrics.ascender) / scale;
    const float descender =
        static_cast<float>(face->size->metrics.descender) / scale;
    return centerY + (ascender + descender) * 0.5F;
  }

  float kerning(FT_UInt previousGlyph, FT_UInt currentGlyph) const {
    if (previousGlyph == 0 || currentGlyph == 0 || !FT_HAS_KERNING(face)) {
      return 0.0F;
    }
    FT_Vector adjustment{};
    if (FT_Get_Kerning(face, previousGlyph, currentGlyph, FT_KERNING_DEFAULT,
                       &adjustment) != 0) {
      return 0.0F;
    }
    return static_cast<float>(adjustment.x) /
           (64.0F * static_cast<float>(kFontRasterScale));
  }

  // ---------------------------------------------------------------------
  // Shutdown
  // ---------------------------------------------------------------------

  void cleanup() {
    if (device != VK_NULL_HANDLE) {
      vkDeviceWaitIdle(device);
    }
    if (frameActive && commandBuffer != VK_NULL_HANDLE) {
      vkEndCommandBuffer(commandBuffer);
      frameActive = false;
    }
    if (uploadActive && uploadCommandBuffer != VK_NULL_HANDLE) {
      vkEndCommandBuffer(uploadCommandBuffer);
      uploadActive = false;
    }

    if (device != VK_NULL_HANDLE) {
      for (auto &[codepoint, character] : characters) {
        static_cast<void>(codepoint);
        destroyTexture(character.texture);
      }
      characters.clear();
      for (GlyphBlock &block : glyphBlocks) {
        vkFreeMemory(device, block.memory, nullptr);
      }
      glyphBlocks.clear();

      for (auto &[path, image] : imageTextures) {
        static_cast<void>(path);
        destroyTexture(image.texture);
      }
      imageTextures.clear();

      for (StagingBuffer &staging : pendingStaging) {
        vkDestroyBuffer(device, staging.buffer, nullptr);
        vkFreeMemory(device, staging.memory, nullptr);
      }
      pendingStaging.clear();

      for (RetiredBuffer &retired : retiredVertexBuffers) {
        vkDestroyBuffer(device, retired.buffer, nullptr);
        vkFreeMemory(device, retired.memory, nullptr);
      }
      retiredVertexBuffers.clear();

      if (vertexBuffer != VK_NULL_HANDLE) {
        if (vertexBufferMapped != nullptr) {
          vkUnmapMemory(device, vertexBufferMemory);
          vertexBufferMapped = nullptr;
        }
        vkDestroyBuffer(device, vertexBuffer, nullptr);
        vertexBuffer = VK_NULL_HANDLE;
      }
      if (vertexBufferMemory != VK_NULL_HANDLE) {
        vkFreeMemory(device, vertexBufferMemory, nullptr);
        vertexBufferMemory = VK_NULL_HANDLE;
      }

      if (textPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(device, textPipeline, nullptr);
        textPipeline = VK_NULL_HANDLE;
      }
      if (imagePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(device, imagePipeline, nullptr);
        imagePipeline = VK_NULL_HANDLE;
      }
      if (rectanglePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(device, rectanglePipeline, nullptr);
        rectanglePipeline = VK_NULL_HANDLE;
      }
      if (blurPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(device, blurPipeline, nullptr);
        blurPipeline = VK_NULL_HANDLE;
      }
      if (blurDescriptor != VK_NULL_HANDLE &&
          descriptorPool != VK_NULL_HANDLE) {
        vkFreeDescriptorSets(device, descriptorPool, 1, &blurDescriptor);
        blurDescriptor = VK_NULL_HANDLE;
      }
      if (descriptorPool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device, descriptorPool, nullptr);
        descriptorPool = VK_NULL_HANDLE;
      }
      if (sampler != VK_NULL_HANDLE) {
        vkDestroySampler(device, sampler, nullptr);
        sampler = VK_NULL_HANDLE;
      }
      if (descriptorSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device, descriptorSetLayout, nullptr);
        descriptorSetLayout = VK_NULL_HANDLE;
      }
      if (pipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
        pipelineLayout = VK_NULL_HANDLE;
      }

      destroySwapchainResources();

      if (commandPool != VK_NULL_HANDLE) {
        vkDestroyCommandPool(device, commandPool, nullptr);
        commandPool = VK_NULL_HANDLE;
        commandBuffer = VK_NULL_HANDLE;
      }
      if (uploadPool != VK_NULL_HANDLE) {
        vkDestroyCommandPool(device, uploadPool, nullptr);
        uploadPool = VK_NULL_HANDLE;
        uploadCommandBuffer = VK_NULL_HANDLE;
      }
      if (frameFence != VK_NULL_HANDLE) {
        vkDestroyFence(device, frameFence, nullptr);
        frameFence = VK_NULL_HANDLE;
      }
      if (uploadFence != VK_NULL_HANDLE) {
        vkDestroyFence(device, uploadFence, nullptr);
        uploadFence = VK_NULL_HANDLE;
      }
      if (imageAvailableSemaphore != VK_NULL_HANDLE) {
        vkDestroySemaphore(device, imageAvailableSemaphore, nullptr);
        imageAvailableSemaphore = VK_NULL_HANDLE;
      }
    }

    if (surface != VK_NULL_HANDLE && instance != VK_NULL_HANDLE) {
      vkDestroySurfaceKHR(instance, surface, nullptr);
      surface = VK_NULL_HANDLE;
    }
    if (device != VK_NULL_HANDLE) {
      vkDestroyDevice(device, nullptr);
      device = VK_NULL_HANDLE;
    }
    if (instance != VK_NULL_HANDLE) {
      vkDestroyInstance(instance, nullptr);
      instance = VK_NULL_HANDLE;
    }
    if (face != nullptr) {
      FT_Done_Face(face);
      face = nullptr;
    }
    if (library != nullptr) {
      FT_Done_FreeType(library);
      library = nullptr;
    }
  }
};

Renderer::Renderer(core::Window &window)
    : impl_(std::make_unique<Impl>(window)) {}

Renderer::~Renderer() = default;

int Renderer::fontSize() const { return impl_->currentFontSize; }

float Renderer::baselineForCenter(float centerY) const {
  return impl_->baselineForCenter(centerY);
}

void Renderer::setFontSize(int size) { impl_->setFontSize(size); }

std::string Renderer::fontFacePath() const { return impl_->currentFontPath; }

std::string Renderer::fontFamily() const { return impl_->currentFontFamily; }

std::string Renderer::fontStyle() const { return impl_->currentFontStyle; }

std::string Renderer::rendererInfo() const {
  return impl_->rendererDescription;
}

std::vector<FontFace> Renderer::fontFaces() const { return impl_->fontFaces(); }

void Renderer::setFontFace(const std::string &path) {
  impl_->setFontFace(path);
}

void Renderer::useSystemFont() {
  const std::string path = Impl::systemFontPath();
  if (!path.empty()) {
    impl_->setFontFace(path);
  }
}

float Renderer::measureText(std::string_view text) const {
  return impl_->measureText(text);
}

void Renderer::draw(int width, int height, std::span<const RectItem> rectangles,
                    std::span<const TextItem> text,
                    std::span<const ImageItem> images) const {
  impl_->drawScene(width, height, rectangles, text, images);
}

void Renderer::drawClipped(int width, int height, const ClipRect &clip,
                           std::span<const RectItem> rectangles,
                           std::span<const TextItem> text,
                           std::span<const ImageItem> images) const {
  if (width <= 0 || height <= 0 || clip.width <= 0.0F || clip.height <= 0.0F) {
    return;
  }

  const int left = std::clamp(static_cast<int>(std::floor(clip.x)), 0, width);
  const int right =
      std::clamp(static_cast<int>(std::ceil(clip.x + clip.width)), left, width);
  const int top = std::clamp(static_cast<int>(std::floor(clip.y)), 0, height);
  const int bottom = std::clamp(
      static_cast<int>(std::ceil(clip.y + clip.height)), top, height);
  if (left == right || top == bottom) {
    return;
  }
  const VkRect2D scissor{
      .offset = {left, top},
      .extent = {static_cast<uint32_t>(right - left),
                 static_cast<uint32_t>(bottom - top)},
  };
  impl_->drawOverlayItems(width, height, rectangles, text, images, &scissor);
}

void Renderer::blurCurrentFramebuffer(int width, int height,
                                      float amount) const {
  impl_->blurScene(width, height, amount);
}

void Renderer::drawOverlay(int width, int height,
                           std::span<const RectItem> rectangles,
                           std::span<const TextItem> text,
                           std::span<const ImageItem> images) const {
  impl_->drawOverlayItems(width, height, rectangles, text, images, nullptr);
}

void Renderer::present() const { impl_->presentFrame(); }

} // namespace render
