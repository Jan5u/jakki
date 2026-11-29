#include "video.hpp"

#ifdef SDL_PLATFORM_WIN32
#include <windows.h>
#include <d3d11.h>
extern "C" {
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/hwcontext_d3d12va.h>
}
#endif

Video::Video() {
    m_wakeupEventType = SDL_RegisterEvents(1);
}

Uint32 Video::GetWakeupEventType() const {
    return m_wakeupEventType;
}

Video::~Video() {
    releaseDecoder();
#ifdef SDL_PLATFORM_WIN32
    DestroyD3D12VideoContext(d3d12_context);
    d3d12_context = nullptr;
#endif
}

SDL_Texture *Video::GetTexture() const {
    return m_texture;
}

int Video::GetTextureWidth() const {
    return static_cast<int>(m_textureWidth * (m_visibleUvRight - m_visibleUvLeft));
}

int Video::GetTextureHeight() const {
    return static_cast<int>(m_textureHeight * (m_visibleUvBottom - m_visibleUvTop));
}

float Video::GetVisibleUvLeft() const {
    return m_visibleUvLeft;
}

float Video::GetVisibleUvTop() const {
    return m_visibleUvTop;
}

float Video::GetVisibleUvRight() const {
    return m_visibleUvRight;
}

float Video::GetVisibleUvBottom() const {
    return m_visibleUvBottom;
}

void Video::releaseDecoder() {
    destroyTextureCache();
    if (m_frame) {
        av_frame_free(&m_frame);
    }
    if (m_packet) {
        av_packet_free(&m_packet);
    }
    if (m_codecContext) {
        avcodec_free_context(&m_codecContext);
    }
    if (m_formatContext) {
        avformat_close_input(&m_formatContext);
    }
    if (m_parser) {
        av_parser_close(m_parser);
    }
    m_videoStreamIndex = -1;
}

void Video::destroyTextureCache() {
    for (auto &entry : m_textureCache) {
        if (entry.texture) {
            SDL_DestroyTexture(entry.texture);
        }
    }
    m_textureCache.clear();
#ifdef SDL_PLATFORM_WIN32
    for (auto &entry : m_d3d12TextureCache) {
        if (entry.texture) {
            SDL_DestroyTexture(entry.texture);
        }
    }
    m_d3d12TextureCache.clear();
#endif
    if (m_softwareTexture) {
        SDL_DestroyTexture(m_softwareTexture);
        m_softwareTexture = nullptr;
        m_softwareWidth = 0;
        m_softwareHeight = 0;
        m_softwareFormat = AV_PIX_FMT_NONE;
        m_softwareColorspace = SDL_COLORSPACE_SRGB;
    }
    m_texture = nullptr;
}

bool Video::ensureDecoder(SDL_Renderer *renderer) {
    if (m_codecContext) {
        return true;
    }
    (void)renderer;
#ifdef SDL_PLATFORM_WIN32
    if (!d3d12_context && !vulkan_context) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Neither D3D12 nor Vulkan video context is ready");
        return false;
    }
#else
    if (!vulkan_context) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Vulkan video context is not ready");
        return false;
    }
#endif
    m_codecContext = OpenVideoStream(m_formatContext, m_videoStreamIndex);
    if (!m_codecContext) {
        releaseDecoder();
        return false;
    }
    m_packet = av_packet_alloc();
    m_frame = av_frame_alloc();
    if (!m_packet || !m_frame) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Failed to allocate FFmpeg packet or frame");
        releaseDecoder();
        return false;
    }
    m_parser = av_parser_init(AV_CODEC_ID_H264);
    if (!m_parser) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Failed to create H.264 parser");
        releaseDecoder();
        return false;
    }
    return true;
}

static SDL_PixelFormat GetTextureFormat(enum AVPixelFormat format)
{
    switch (format) {
    case AV_PIX_FMT_RGB8:
        return SDL_PIXELFORMAT_RGB332;
    case AV_PIX_FMT_RGB444:
        return SDL_PIXELFORMAT_XRGB4444;
    case AV_PIX_FMT_RGB555:
        return SDL_PIXELFORMAT_XRGB1555;
    case AV_PIX_FMT_BGR555:
        return SDL_PIXELFORMAT_XBGR1555;
    case AV_PIX_FMT_RGB565:
        return SDL_PIXELFORMAT_RGB565;
    case AV_PIX_FMT_BGR565:
        return SDL_PIXELFORMAT_BGR565;
    case AV_PIX_FMT_RGB24:
        return SDL_PIXELFORMAT_RGB24;
    case AV_PIX_FMT_BGR24:
        return SDL_PIXELFORMAT_BGR24;
    case AV_PIX_FMT_0RGB32:
        return SDL_PIXELFORMAT_XRGB8888;
    case AV_PIX_FMT_0BGR32:
        return SDL_PIXELFORMAT_XBGR8888;
    case AV_PIX_FMT_NE(RGB0, 0BGR):
        return SDL_PIXELFORMAT_RGBX8888;
    case AV_PIX_FMT_NE(BGR0, 0RGB):
        return SDL_PIXELFORMAT_BGRX8888;
    case AV_PIX_FMT_RGB32:
        return SDL_PIXELFORMAT_ARGB8888;
    case AV_PIX_FMT_RGB32_1:
        return SDL_PIXELFORMAT_RGBA8888;
    case AV_PIX_FMT_BGR32:
        return SDL_PIXELFORMAT_ABGR8888;
    case AV_PIX_FMT_BGR32_1:
        return SDL_PIXELFORMAT_BGRA8888;
    case AV_PIX_FMT_YUV420P:
        return SDL_PIXELFORMAT_IYUV;
    case AV_PIX_FMT_YUYV422:
        return SDL_PIXELFORMAT_YUY2;
    case AV_PIX_FMT_UYVY422:
        return SDL_PIXELFORMAT_UYVY;
    case AV_PIX_FMT_NV12:
        return SDL_PIXELFORMAT_NV12;
    case AV_PIX_FMT_NV21:
        return SDL_PIXELFORMAT_NV21;
    case AV_PIX_FMT_P010:
        return SDL_PIXELFORMAT_P010;
    default:
        return SDL_PIXELFORMAT_UNKNOWN;
    }
}

void Video::SetupVulkanRenderProperties(VulkanVideoContext *context, SDL_PropertiesID props) {
    SDL_SetPointerProperty(props, SDL_PROP_RENDERER_CREATE_VULKAN_INSTANCE_POINTER, context->instance);
    SDL_SetNumberProperty(props, SDL_PROP_RENDERER_CREATE_VULKAN_SURFACE_NUMBER, (Sint64)context->surface);
    SDL_SetPointerProperty(props, SDL_PROP_RENDERER_CREATE_VULKAN_PHYSICAL_DEVICE_POINTER, context->physicalDevice);
    SDL_SetPointerProperty(props, SDL_PROP_RENDERER_CREATE_VULKAN_DEVICE_POINTER, context->device);
    SDL_SetNumberProperty(props, SDL_PROP_RENDERER_CREATE_VULKAN_PRESENT_QUEUE_FAMILY_INDEX_NUMBER, context->presentQueueFamilyIndex);
    SDL_SetNumberProperty(props, SDL_PROP_RENDERER_CREATE_VULKAN_GRAPHICS_QUEUE_FAMILY_INDEX_NUMBER, context->graphicsQueueFamilyIndex);
}

static void initDeviceFeatures(VulkanDeviceFeatures *features) {
    features->device_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features->device_features.pNext = &features->device_features_1_1;
    features->device_features_1_1.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    features->device_features_1_1.pNext = &features->device_features_1_2;
    features->device_features_1_2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    features->device_features_1_2.pNext = &features->device_features_1_3;
    features->device_features_1_3.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    features->device_features_1_3.pNext = &features->desc_buf_features;
    features->desc_buf_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT;
    features->desc_buf_features.pNext = &features->atomic_float_features;
    features->atomic_float_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT;
    features->atomic_float_features.pNext = &features->coop_matrix_features;
    features->coop_matrix_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR;
    features->coop_matrix_features.pNext = NULL;
}

static int addQueueFamily(VkDeviceQueueCreateInfo **pQueueCreateInfos, uint32_t *pQueueCreateInfoCount, uint32_t queueFamilyIndex, uint32_t queueCount) {
    VkDeviceQueueCreateInfo *queueCreateInfo;
    VkDeviceQueueCreateInfo *queueCreateInfos = *pQueueCreateInfos;
    uint32_t queueCreateInfoCount = *pQueueCreateInfoCount;
    float *queuePriorities;

    if (queueCount == 0) {
        return 0;
    }

    for (uint32_t i = 0; i < queueCreateInfoCount; ++i) {
        if (queueCreateInfos[i].queueFamilyIndex == queueFamilyIndex) {
            return 0;
        }
    }

    queueCreateInfos = (VkDeviceQueueCreateInfo *)SDL_realloc(queueCreateInfos, (queueCreateInfoCount + 1) * sizeof(*queueCreateInfos));
    if (!queueCreateInfos) {
        return -1;
    }

    queuePriorities = (float *)SDL_malloc(queueCount * sizeof(*queuePriorities));
    if (!queuePriorities) {
        return -1;
    }

    for (uint32_t i = 0; i < queueCount; ++i) {
        queuePriorities[i] = 1.0f / queueCount;
    }

    queueCreateInfo = &queueCreateInfos[queueCreateInfoCount++];
    SDL_zerop(queueCreateInfo);
    queueCreateInfo->sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueCreateInfo->queueFamilyIndex = queueFamilyIndex;
    queueCreateInfo->queueCount = queueCount;
    queueCreateInfo->pQueuePriorities = queuePriorities;

    *pQueueCreateInfos = queueCreateInfos;
    *pQueueCreateInfoCount = queueCreateInfoCount;
    return 0;
}

static int selectQueueFamily(VkQueueFamilyProperties *queueFamiliesProperties, uint32_t queueFamiliesCount, VkQueueFlags flags, int *queueCount) {
    uint32_t queueFamilyIndex;
    uint32_t selectedQueueFamilyIndex = queueFamiliesCount;
    uint32_t min_score = ~0u;

    for (queueFamilyIndex = 0; queueFamilyIndex < queueFamiliesCount; ++queueFamilyIndex) {
        VkQueueFlags current_flags = queueFamiliesProperties[queueFamilyIndex].queueFlags;
        if (current_flags & flags) {
            uint32_t score = av_popcount(current_flags) + queueFamiliesProperties[queueFamilyIndex].timestampValidBits;
            if (score < min_score) {
                selectedQueueFamilyIndex = queueFamilyIndex;
                min_score = score;
            }
        }
    }

    if (selectedQueueFamilyIndex != queueFamiliesCount) {
        VkQueueFamilyProperties *selectedQueueFamily = &queueFamiliesProperties[selectedQueueFamilyIndex];
        *queueCount = (int)selectedQueueFamily->queueCount;
        ++selectedQueueFamily->timestampValidBits;
        return (int)selectedQueueFamilyIndex;
    } else {
        *queueCount = 0;
        return -1;
    }
}

static const char *getVulkanResultString(VkResult result) {
    switch ((int)result) {
#define RESULT_CASE(x)                                                                                                                               \
    case x:                                                                                                                                          \
        return #x
        RESULT_CASE(VK_SUCCESS);
        RESULT_CASE(VK_NOT_READY);
        RESULT_CASE(VK_TIMEOUT);
        RESULT_CASE(VK_EVENT_SET);
        RESULT_CASE(VK_EVENT_RESET);
        RESULT_CASE(VK_INCOMPLETE);
        RESULT_CASE(VK_ERROR_OUT_OF_HOST_MEMORY);
        RESULT_CASE(VK_ERROR_OUT_OF_DEVICE_MEMORY);
        RESULT_CASE(VK_ERROR_INITIALIZATION_FAILED);
        RESULT_CASE(VK_ERROR_DEVICE_LOST);
        RESULT_CASE(VK_ERROR_MEMORY_MAP_FAILED);
        RESULT_CASE(VK_ERROR_LAYER_NOT_PRESENT);
        RESULT_CASE(VK_ERROR_EXTENSION_NOT_PRESENT);
        RESULT_CASE(VK_ERROR_FEATURE_NOT_PRESENT);
        RESULT_CASE(VK_ERROR_INCOMPATIBLE_DRIVER);
        RESULT_CASE(VK_ERROR_TOO_MANY_OBJECTS);
        RESULT_CASE(VK_ERROR_FORMAT_NOT_SUPPORTED);
        RESULT_CASE(VK_ERROR_FRAGMENTED_POOL);
        RESULT_CASE(VK_ERROR_SURFACE_LOST_KHR);
        RESULT_CASE(VK_ERROR_NATIVE_WINDOW_IN_USE_KHR);
        RESULT_CASE(VK_SUBOPTIMAL_KHR);
        RESULT_CASE(VK_ERROR_OUT_OF_DATE_KHR);
        RESULT_CASE(VK_ERROR_INCOMPATIBLE_DISPLAY_KHR);
        RESULT_CASE(VK_ERROR_VALIDATION_FAILED_EXT);
        RESULT_CASE(VK_ERROR_OUT_OF_POOL_MEMORY_KHR);
        RESULT_CASE(VK_ERROR_INVALID_SHADER_NV);
#undef RESULT_CASE
    default:
        break;
    }
    return (result < 0) ? "VK_ERROR_<Unknown>" : "VK_<Unknown>";
}

static int createInstance(VulkanVideoContext *context) {
    static const char *optional_extensions[] = {VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
    VkApplicationInfo appInfo;
    SDL_zero(appInfo);
    VkInstanceCreateInfo instanceCreateInfo;
    SDL_zero(instanceCreateInfo);
    VkResult result;
    char const *const *instanceExtensions = SDL_Vulkan_GetInstanceExtensions(&instanceCreateInfo.enabledExtensionCount);

    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.apiVersion = VK_API_VERSION_1_3;
    instanceCreateInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instanceCreateInfo.pApplicationInfo = &appInfo;

    const char **instanceExtensionsCopy =
        (const char **)SDL_calloc(instanceCreateInfo.enabledExtensionCount + SDL_arraysize(optional_extensions), sizeof(const char *));
    for (uint32_t i = 0; i < instanceCreateInfo.enabledExtensionCount; i++) {
        instanceExtensionsCopy[i] = instanceExtensions[i];
    }

    {
        uint32_t extensionCount;
        if (vkEnumerateInstanceExtensionProperties(NULL, &extensionCount, NULL) == VK_SUCCESS && extensionCount > 0) {
            VkExtensionProperties *extensionProperties = (VkExtensionProperties *)SDL_calloc(extensionCount, sizeof(VkExtensionProperties));
            if (vkEnumerateInstanceExtensionProperties(NULL, &extensionCount, extensionProperties) == VK_SUCCESS) {
                for (uint32_t i = 0; i < SDL_arraysize(optional_extensions); ++i) {
                    for (uint32_t j = 0; j < extensionCount; ++j) {
                        if (SDL_strcmp(extensionProperties[j].extensionName, optional_extensions[i]) == 0) {
                            instanceExtensionsCopy[instanceCreateInfo.enabledExtensionCount++] = optional_extensions[i];
                            break;
                        }
                    }
                }
            }
            SDL_free(extensionProperties);
        }
    }
    instanceCreateInfo.ppEnabledExtensionNames = instanceExtensionsCopy;

    context->instanceExtensions = instanceExtensionsCopy;
    context->instanceExtensionsCount = instanceCreateInfo.enabledExtensionCount;

    result = vkCreateInstance(&instanceCreateInfo, NULL, &context->instance);
    if (result != VK_SUCCESS) {
        context->instance = VK_NULL_HANDLE;
        return SDL_SetError("vkCreateInstance(): %s", getVulkanResultString(result));
    }
    return 0;
}

static int createSurface(VulkanVideoContext *context, SDL_Window *window) {
    if (!SDL_Vulkan_CreateSurface(window, context->instance, NULL, &context->surface)) {
        context->surface = VK_NULL_HANDLE;
        return -1;
    }
    return 0;
}

static void copyDeviceFeatures(VulkanDeviceFeatures *supported_features, VulkanDeviceFeatures *requested_features) {
#define COPY_OPTIONAL_FEATURE(X) requested_features->X = supported_features->X
    COPY_OPTIONAL_FEATURE(device_features.features.shaderImageGatherExtended);
    COPY_OPTIONAL_FEATURE(device_features.features.shaderStorageImageReadWithoutFormat);
    COPY_OPTIONAL_FEATURE(device_features.features.shaderStorageImageWriteWithoutFormat);
    COPY_OPTIONAL_FEATURE(device_features.features.fragmentStoresAndAtomics);
    COPY_OPTIONAL_FEATURE(device_features.features.vertexPipelineStoresAndAtomics);
    COPY_OPTIONAL_FEATURE(device_features.features.shaderInt64);
    COPY_OPTIONAL_FEATURE(device_features.features.shaderInt16);
    COPY_OPTIONAL_FEATURE(device_features.features.shaderFloat64);
    COPY_OPTIONAL_FEATURE(device_features_1_1.samplerYcbcrConversion);
    COPY_OPTIONAL_FEATURE(device_features_1_1.storagePushConstant16);
    COPY_OPTIONAL_FEATURE(device_features_1_2.bufferDeviceAddress);
    COPY_OPTIONAL_FEATURE(device_features_1_2.hostQueryReset);
    COPY_OPTIONAL_FEATURE(device_features_1_2.storagePushConstant8);
    COPY_OPTIONAL_FEATURE(device_features_1_2.shaderInt8);
    COPY_OPTIONAL_FEATURE(device_features_1_2.storageBuffer8BitAccess);
    COPY_OPTIONAL_FEATURE(device_features_1_2.uniformAndStorageBuffer8BitAccess);
    COPY_OPTIONAL_FEATURE(device_features_1_2.shaderFloat16);
    COPY_OPTIONAL_FEATURE(device_features_1_2.shaderSharedInt64Atomics);
    COPY_OPTIONAL_FEATURE(device_features_1_2.vulkanMemoryModel);
    COPY_OPTIONAL_FEATURE(device_features_1_2.vulkanMemoryModelDeviceScope);
    COPY_OPTIONAL_FEATURE(device_features_1_2.hostQueryReset);
    COPY_OPTIONAL_FEATURE(device_features_1_3.dynamicRendering);
    COPY_OPTIONAL_FEATURE(device_features_1_3.maintenance4);
    COPY_OPTIONAL_FEATURE(device_features_1_3.synchronization2);
    COPY_OPTIONAL_FEATURE(device_features_1_3.computeFullSubgroups);
    COPY_OPTIONAL_FEATURE(device_features_1_3.shaderZeroInitializeWorkgroupMemory);
    COPY_OPTIONAL_FEATURE(desc_buf_features.descriptorBuffer);
    COPY_OPTIONAL_FEATURE(desc_buf_features.descriptorBufferPushDescriptors);
    COPY_OPTIONAL_FEATURE(atomic_float_features.shaderBufferFloat32Atomics);
    COPY_OPTIONAL_FEATURE(atomic_float_features.shaderBufferFloat32AtomicAdd);
    COPY_OPTIONAL_FEATURE(coop_matrix_features.cooperativeMatrix);
#undef COPY_OPTIONAL_FEATURE
    requested_features->device_features_1_2.timelineSemaphore = 1;
}

static int findPhysicalDevice(VulkanVideoContext *context) {
    uint32_t physicalDeviceCount = 0;
    VkPhysicalDevice *physicalDevices;
    VkQueueFamilyProperties *queueFamiliesProperties = NULL;
    uint32_t queueFamiliesPropertiesAllocatedSize = 0;
    VkExtensionProperties *deviceExtensions = NULL;
    uint32_t deviceExtensionsAllocatedSize = 0;
    uint32_t physicalDeviceIndex;
    VkResult result;

    result = vkEnumeratePhysicalDevices(context->instance, &physicalDeviceCount, NULL);
    if (result != VK_SUCCESS) {
        return SDL_SetError("vkEnumeratePhysicalDevices(): %s", getVulkanResultString(result));
    }
    if (physicalDeviceCount == 0) {
        return SDL_SetError("vkEnumeratePhysicalDevices(): no physical devices");
    }
    physicalDevices = (VkPhysicalDevice *)SDL_malloc(sizeof(VkPhysicalDevice) * physicalDeviceCount);
    if (!physicalDevices) {
        return -1;
    }
    result = vkEnumeratePhysicalDevices(context->instance, &physicalDeviceCount, physicalDevices);
    if (result != VK_SUCCESS) {
        SDL_free(physicalDevices);
        return SDL_SetError("vkEnumeratePhysicalDevices(): %s", getVulkanResultString(result));
    }
    context->physicalDevice = NULL;
    for (physicalDeviceIndex = 0; physicalDeviceIndex < physicalDeviceCount; physicalDeviceIndex++) {
        uint32_t queueFamiliesCount = 0;
        uint32_t queueFamilyIndex;
        uint32_t deviceExtensionCount = 0;
        bool hasSwapchainExtension = false;
        uint32_t i;

        VkPhysicalDevice physicalDevice = physicalDevices[physicalDeviceIndex];
        vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &queueFamiliesCount, NULL);
        if (queueFamiliesCount == 0) {
            continue;
        }
        if (queueFamiliesPropertiesAllocatedSize < queueFamiliesCount) {
            SDL_free(queueFamiliesProperties);
            queueFamiliesPropertiesAllocatedSize = queueFamiliesCount;
            queueFamiliesProperties = (VkQueueFamilyProperties *)SDL_malloc(sizeof(VkQueueFamilyProperties) * queueFamiliesPropertiesAllocatedSize);
            if (!queueFamiliesProperties) {
                SDL_free(physicalDevices);
                SDL_free(deviceExtensions);
                return -1;
            }
        }
        vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &queueFamiliesCount, queueFamiliesProperties);

        for (queueFamilyIndex = 0; queueFamilyIndex < queueFamiliesCount; queueFamilyIndex++) {
            queueFamiliesProperties[queueFamilyIndex].timestampValidBits = 0;
        }
        context->presentQueueFamilyIndex = -1;
        context->graphicsQueueFamilyIndex = -1;
        for (queueFamilyIndex = 0; queueFamilyIndex < queueFamiliesCount; queueFamilyIndex++) {
            VkBool32 supported = 0;

            if (queueFamiliesProperties[queueFamilyIndex].queueCount == 0) {
                continue;
            }

            if (queueFamiliesProperties[queueFamilyIndex].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
                context->graphicsQueueFamilyIndex = queueFamilyIndex;
            }

            result = vkGetPhysicalDeviceSurfaceSupportKHR(physicalDevice, queueFamilyIndex, context->surface, &supported);
            if (result == VK_SUCCESS) {
                if (supported) {
                    context->presentQueueFamilyIndex = queueFamilyIndex;
                    if (queueFamiliesProperties[queueFamilyIndex].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
                        break;
                    }
                }
            }
        }
        if (context->presentQueueFamilyIndex < 0 || context->graphicsQueueFamilyIndex < 0) {
            continue;
        }

        context->presentQueueCount = queueFamiliesProperties[context->presentQueueFamilyIndex].queueCount;
        ++queueFamiliesProperties[context->presentQueueFamilyIndex].timestampValidBits;
        context->graphicsQueueCount = queueFamiliesProperties[context->graphicsQueueFamilyIndex].queueCount;
        ++queueFamiliesProperties[context->graphicsQueueFamilyIndex].timestampValidBits;

        context->transferQueueFamilyIndex =
            selectQueueFamily(queueFamiliesProperties, queueFamiliesCount, VK_QUEUE_TRANSFER_BIT, &context->transferQueueCount);
        context->computeQueueFamilyIndex =
            selectQueueFamily(queueFamiliesProperties, queueFamiliesCount, VK_QUEUE_COMPUTE_BIT, &context->computeQueueCount);
        context->decodeQueueFamilyIndex =
            selectQueueFamily(queueFamiliesProperties, queueFamiliesCount, VK_QUEUE_VIDEO_DECODE_BIT_KHR, &context->decodeQueueCount);
        if (context->transferQueueFamilyIndex < 0) {
            context->transferQueueFamilyIndex =
                selectQueueFamily(queueFamiliesProperties, queueFamiliesCount, VK_QUEUE_COMPUTE_BIT, &context->transferQueueCount);
            if (context->transferQueueFamilyIndex < 0) {
                context->transferQueueFamilyIndex =
                    selectQueueFamily(queueFamiliesProperties, queueFamiliesCount, VK_QUEUE_GRAPHICS_BIT, &context->transferQueueCount);
            }
        }

        if (context->transferQueueFamilyIndex < 0 || context->computeQueueFamilyIndex < 0) {
            continue;
        }

        result = vkEnumerateDeviceExtensionProperties(physicalDevice, NULL, &deviceExtensionCount, NULL);
        if (result != VK_SUCCESS) {
            SDL_free(physicalDevices);
            SDL_free(queueFamiliesProperties);
            SDL_free(deviceExtensions);
            return SDL_SetError("vkEnumerateDeviceExtensionProperties(): %s", getVulkanResultString(result));
        }
        if (deviceExtensionCount == 0) {
            continue;
        }
        if (deviceExtensionsAllocatedSize < deviceExtensionCount) {
            SDL_free(deviceExtensions);
            deviceExtensionsAllocatedSize = deviceExtensionCount;
            deviceExtensions = (VkExtensionProperties *)SDL_malloc(sizeof(VkExtensionProperties) * deviceExtensionsAllocatedSize);
            if (!deviceExtensions) {
                SDL_free(physicalDevices);
                SDL_free(queueFamiliesProperties);
                return -1;
            }
        }
        result = vkEnumerateDeviceExtensionProperties(physicalDevice, NULL, &deviceExtensionCount, deviceExtensions);
        if (result != VK_SUCCESS) {
            SDL_free(physicalDevices);
            SDL_free(queueFamiliesProperties);
            SDL_free(deviceExtensions);
            return SDL_SetError("vkEnumerateDeviceExtensionProperties(): %s", getVulkanResultString(result));
        }
        for (i = 0; i < deviceExtensionCount; i++) {
            if (SDL_strcmp(deviceExtensions[i].extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0) {
                hasSwapchainExtension = true;
                break;
            }
        }
        if (!hasSwapchainExtension) {
            continue;
        }
        context->physicalDevice = physicalDevice;
        break;
    }
    SDL_free(physicalDevices);
    SDL_free(queueFamiliesProperties);
    SDL_free(deviceExtensions);
    if (!context->physicalDevice) {
        return SDL_SetError("Vulkan: no viable physical devices found");
    }
    return 0;
}

static int createDevice(VulkanVideoContext *context) {
    static const char *const deviceExtensionNames[] = {
        VK_KHR_SWAPCHAIN_EXTENSION_NAME,
        VK_KHR_SAMPLER_YCBCR_CONVERSION_EXTENSION_NAME,
        VK_KHR_MAINTENANCE1_EXTENSION_NAME,
        VK_KHR_BIND_MEMORY_2_EXTENSION_NAME,
        VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
    };
    static const char *optional_extensions[] = {
        VK_KHR_VIDEO_QUEUE_EXTENSION_NAME,
        VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME,
        VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME,
        VK_KHR_VIDEO_DECODE_H265_EXTENSION_NAME,
        VK_KHR_VIDEO_DECODE_AV1_EXTENSION_NAME,
        VK_KHR_VIDEO_DECODE_VP9_EXTENSION_NAME,
        VK_KHR_VIDEO_MAINTENANCE_1_EXTENSION_NAME
    };
    VkDeviceCreateInfo deviceCreateInfo;
    VkDeviceQueueCreateInfo *queueCreateInfos = NULL;
    uint32_t queueCreateInfoCount = 0;
    VulkanDeviceFeatures supported_features;
    const char **deviceExtensionsCopy = NULL;
    VkResult result = VK_ERROR_UNKNOWN;

    if (addQueueFamily(&queueCreateInfos, &queueCreateInfoCount, context->presentQueueFamilyIndex, context->presentQueueCount) < 0 ||
        addQueueFamily(&queueCreateInfos, &queueCreateInfoCount, context->graphicsQueueFamilyIndex, context->graphicsQueueCount) < 0 ||
        addQueueFamily(&queueCreateInfos, &queueCreateInfoCount, context->transferQueueFamilyIndex, context->transferQueueCount) < 0 ||
        addQueueFamily(&queueCreateInfos, &queueCreateInfoCount, context->computeQueueFamilyIndex, context->computeQueueCount) < 0 ||
        addQueueFamily(&queueCreateInfos, &queueCreateInfoCount, context->decodeQueueFamilyIndex, context->decodeQueueCount) < 0) {
        goto done;
    }

    initDeviceFeatures(&supported_features);
    initDeviceFeatures(&context->features);
    vkGetPhysicalDeviceFeatures2(context->physicalDevice, &supported_features.device_features);
    copyDeviceFeatures(&supported_features, &context->features);

    SDL_zero(deviceCreateInfo);
    deviceCreateInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    deviceCreateInfo.queueCreateInfoCount = queueCreateInfoCount;
    deviceCreateInfo.pQueueCreateInfos = queueCreateInfos;
    deviceCreateInfo.pEnabledFeatures = NULL;
    deviceCreateInfo.enabledExtensionCount = SDL_arraysize(deviceExtensionNames);
    deviceCreateInfo.pNext = &context->features.device_features;

    deviceExtensionsCopy =
        (const char **)SDL_calloc(deviceCreateInfo.enabledExtensionCount + SDL_arraysize(optional_extensions), sizeof(const char *));
    for (uint32_t i = 0; i < deviceCreateInfo.enabledExtensionCount; i++) {
        deviceExtensionsCopy[i] = deviceExtensionNames[i];
    }

    {
        uint32_t extensionCount;
        if (vkEnumerateDeviceExtensionProperties(context->physicalDevice, NULL, &extensionCount, NULL) == VK_SUCCESS && extensionCount > 0) {
            VkExtensionProperties *extensionProperties = (VkExtensionProperties *)SDL_calloc(extensionCount, sizeof(VkExtensionProperties));
            if (vkEnumerateDeviceExtensionProperties(context->physicalDevice, NULL, &extensionCount, extensionProperties) == VK_SUCCESS) {
                for (uint32_t i = 0; i < SDL_arraysize(optional_extensions); ++i) {
                    for (uint32_t j = 0; j < extensionCount; ++j) {
                        if (SDL_strcmp(extensionProperties[j].extensionName, optional_extensions[i]) == 0) {
                            deviceExtensionsCopy[deviceCreateInfo.enabledExtensionCount++] = optional_extensions[i];
                            break;
                        }
                    }
                }
            }
            SDL_free(extensionProperties);
        }
    }
    deviceCreateInfo.ppEnabledExtensionNames = deviceExtensionsCopy;

    context->deviceExtensions = deviceExtensionsCopy;
    context->deviceExtensionsCount = deviceCreateInfo.enabledExtensionCount;

    result = vkCreateDevice(context->physicalDevice, &deviceCreateInfo, NULL, &context->device);
    if (result != VK_SUCCESS) {
        SDL_SetError("vkCreateDevice(): %s", getVulkanResultString(result));
        goto done;
    }

    vkGetDeviceQueue(context->device, context->graphicsQueueFamilyIndex, 0, &context->graphicsQueue);

    VkCommandPoolCreateInfo commandPoolCreateInfo;
    SDL_zero(commandPoolCreateInfo);
    commandPoolCreateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    commandPoolCreateInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    commandPoolCreateInfo.queueFamilyIndex = context->graphicsQueueFamilyIndex;
    result = vkCreateCommandPool(context->device, &commandPoolCreateInfo, NULL, &context->commandPool);
    if (result != VK_SUCCESS) {
        SDL_SetError("vkCreateCommandPool(): %s", getVulkanResultString(result));
        goto done;
    }

done:
    for (uint32_t i = 0; i < queueCreateInfoCount; ++i) {
        SDL_free((void *)queueCreateInfos[i].pQueuePriorities);
    }
    SDL_free(queueCreateInfos);

    if (result != VK_SUCCESS) {
        return -1;
    }
    return 0;
}

void DestroyVulkanVideoContext(VulkanVideoContext *context) {
    if (context) {
        if (context->device) {
            vkDeviceWaitIdle(context->device);
        }
        SDL_free(context->instanceExtensions);
        SDL_free(context->deviceExtensions);
        if (context->commandBuffers) {
            vkFreeCommandBuffers(context->device, context->commandPool, context->commandBufferCount, context->commandBuffers);
            SDL_free(context->commandBuffers);
            context->commandBuffers = NULL;
        }
        if (context->commandPool) {
            vkDestroyCommandPool(context->device, context->commandPool, NULL);
            context->commandPool = VK_NULL_HANDLE;
        }
        if (context->device) {
            vkDestroyDevice(context->device, NULL);
        }
        if (context->surface) {
            vkDestroySurfaceKHR(context->instance, context->surface, NULL);
        }
        if (context->instance) {
            vkDestroyInstance(context->instance, NULL);
        }
        SDL_free(context);
    }
}

VulkanVideoContext *Video::CreateVulkanVideoContext(SDL_Window *window) {
    VulkanVideoContext *context = (VulkanVideoContext *)SDL_calloc(1, sizeof(*context));
    if (!context) {
        return NULL;
    }
    if (createInstance(context) < 0 || createSurface(context, window) < 0 || findPhysicalDevice(context) < 0 ||
        createDevice(context) < 0) {
        DestroyVulkanVideoContext(context);
        return NULL;
    }
    return context;
}

#ifdef SDL_PLATFORM_WIN32
D3D12VideoContext *Video::CreateD3D12VideoContext(SDL_Renderer *renderer) {
    if (!renderer) {
        SDL_SetError("A renderer is required to create a D3D12 video context");
        return nullptr;
    }

    const SDL_PropertiesID props = SDL_GetRendererProperties(renderer);
    auto *device = reinterpret_cast<ID3D12Device *>(SDL_GetPointerProperty(props, SDL_PROP_RENDERER_D3D12_DEVICE_POINTER, nullptr));
    auto *queue = reinterpret_cast<ID3D12CommandQueue *>(SDL_GetPointerProperty(props, SDL_PROP_RENDERER_D3D12_COMMAND_QUEUE_POINTER, nullptr));
    if (!device || !queue) {
        SDL_SetError("The renderer doesn't expose a D3D12 device and command queue");
        return nullptr;
    }

    auto *context = reinterpret_cast<D3D12VideoContext *>(SDL_calloc(1, sizeof(D3D12VideoContext)));
    if (!context) {
        return nullptr;
    }

    device->AddRef();
    queue->AddRef();
    context->device = device;
    context->commandQueue = queue;
    return context;
}

void DestroyD3D12VideoContext(D3D12VideoContext *context) {
    if (!context) {
        return;
    }

    if (context->fenceEvent) {
        CloseHandle(reinterpret_cast<HANDLE>(context->fenceEvent));
    }
    if (context->fence) {
        context->fence->Release();
    }
    if (context->commandList) {
        context->commandList->Release();
    }
    if (context->commandAllocator) {
        context->commandAllocator->Release();
    }
    if (context->commandQueue) {
        context->commandQueue->Release();
    }
    if (context->device) {
        context->device->Release();
    }
    SDL_free(context);
}

static bool EnsureD3D12CommandResources(D3D12VideoContext *context) {
    if (context->commandAllocator && context->commandList && context->fence && context->fenceEvent) {
        return true;
    }

    if (!context->commandAllocator &&
        FAILED(context->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&context->commandAllocator)))) {
        return false;
    }
    if (!context->commandList &&
        FAILED(context->device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, context->commandAllocator, nullptr,
                                                 IID_PPV_ARGS(&context->commandList)))) {
        return false;
    }
    context->commandList->Close();
    if (!context->fence &&
        FAILED(context->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&context->fence)))) {
        return false;
    }
    if (!context->fenceEvent) {
        context->fenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    }
    return context->fenceEvent != nullptr;
}

static bool ExecuteD3D12Barrier(D3D12VideoContext *context, ID3D12Resource *resource,
                                D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after,
                                ID3D12Fence *waitFence = nullptr, uint64_t waitValue = 0) {
    if (!EnsureD3D12CommandResources(context)) {
        return false;
    }

    if (waitFence && waitValue > waitFence->GetCompletedValue()) {
        context->commandQueue->Wait(waitFence, waitValue);
    }

    context->commandAllocator->Reset();
    context->commandList->Reset(context->commandAllocator, nullptr);

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    context->commandList->ResourceBarrier(1, &barrier);
    context->commandList->Close();

    ID3D12CommandList *commandLists[] = {context->commandList};
    context->commandQueue->ExecuteCommandLists(1, commandLists);

    const uint64_t value = ++context->fenceValue;
    context->commandQueue->Signal(context->fence, value);
    if (context->fence->GetCompletedValue() < value) {
        context->fence->SetEventOnCompletion(value, reinterpret_cast<HANDLE>(context->fenceEvent));
        WaitForSingleObject(reinterpret_cast<HANDLE>(context->fenceEvent), INFINITE);
    }
    return true;
}
#endif // SDL_PLATFORM_WIN32

static SDL_Colorspace GetFrameColorspace(AVFrame *frame)
{
    SDL_Colorspace colorspace = SDL_COLORSPACE_SRGB;

    if (frame && frame->colorspace != AVCOL_SPC_RGB) {
        if (frame->colorspace != AVCOL_SPC_UNSPECIFIED) {
#ifdef DEBUG_COLORSPACE
            SDL_Log("Frame colorspace: range: %d, primaries: %d, trc: %d, colorspace: %d, chroma_location: %d", frame->color_range, frame->color_primaries, frame->color_trc, frame->colorspace, frame->chroma_location);
#endif
            colorspace = (SDL_Colorspace)SDL_DEFINE_COLORSPACE(SDL_COLOR_TYPE_YCBCR,
                                               frame->color_range,
                                               frame->color_primaries,
                                               frame->color_trc,
                                               frame->colorspace,
                                               frame->chroma_location);
        }
    }
    return colorspace;
}

static SDL_PropertiesID CreateVideoTextureProperties(AVFrame *frame, SDL_PixelFormat format, int access)
{
    AVFrameSideData *pSideData;
    SDL_PropertiesID props;
    int width = frame->width;
    int height = frame->height;
    SDL_Colorspace colorspace = GetFrameColorspace(frame);

    /* ITU-R BT.2408-6 recommends using an SDR white point of 203 nits, which is more likely for game content */
    static const float k_flSDRWhitePoint = 203.0f;
    float flMaxLuminance = k_flSDRWhitePoint;

    if (frame->hw_frames_ctx) {
        AVHWFramesContext *frames = (AVHWFramesContext *)(frame->hw_frames_ctx->data);

        width = frames->width;
        height = frames->height;
        if (format == SDL_PIXELFORMAT_UNKNOWN) {
            format = GetTextureFormat(frames->sw_format);
        }
    } else {
        if (format == SDL_PIXELFORMAT_UNKNOWN) {
            format = GetTextureFormat((AVPixelFormat)frame->format);
        }
    }

    props = SDL_CreateProperties();
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER, colorspace);
    pSideData = av_frame_get_side_data(frame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
    if (pSideData) {
        AVMasteringDisplayMetadata *pMasteringDisplayMetadata = (AVMasteringDisplayMetadata *)pSideData->data;
        flMaxLuminance = (float)pMasteringDisplayMetadata->max_luminance.num / pMasteringDisplayMetadata->max_luminance.den;
    } else if (SDL_COLORSPACETRANSFER(colorspace) == SDL_TRANSFER_CHARACTERISTICS_PQ) {
        /* The official definition is 10000, but PQ game content is often mastered for 400 or 1000 nits */
        flMaxLuminance = 1000.0f;
    }
    if (flMaxLuminance > k_flSDRWhitePoint) {
        SDL_SetFloatProperty(props, SDL_PROP_TEXTURE_CREATE_SDR_WHITE_POINT_FLOAT, k_flSDRWhitePoint);
        SDL_SetFloatProperty(props, SDL_PROP_TEXTURE_CREATE_HDR_HEADROOM_FLOAT, flMaxLuminance / k_flSDRWhitePoint);
    }
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, format);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, access);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, width);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, height);

    return props;
}

static void UpdateFrameTextureGeometry(AVFrame *frame, AVCodecContext *codecContext,
                                       int &textureWidth, int &textureHeight,
                                       float &left, float &top, float &right, float &bottom) {
    if (textureWidth <= 0 || textureHeight <= 0) {
        AVHWFramesContext *frames = frame->hw_frames_ctx ? (AVHWFramesContext *)frame->hw_frames_ctx->data : nullptr;
        if (frames) {
            textureWidth = frames->width;
            textureHeight = frames->height;
        } else {
            textureWidth = frame->width;
            textureHeight = frame->height;
        }
    }

    if (frame->hw_frames_ctx && frame->width > 0 && frame->height > 0) {
        left = static_cast<float>(frame->crop_left) / frame->width;
        top = static_cast<float>(frame->crop_top) / frame->height;
        right = 1.0f - static_cast<float>(frame->crop_right) / frame->width;
        bottom = 1.0f - static_cast<float>(frame->crop_bottom) / frame->height;
    } else {
        left = top = 0.0f;
        right = bottom = 1.0f;
    }

    const int displayWidth = (codecContext && codecContext->width > 0) ? codecContext->width : frame->width;
    const int displayHeight = (codecContext && codecContext->height > 0) ? codecContext->height : frame->height;
    if (textureWidth > 0 && displayWidth > 0 && displayWidth < textureWidth) {
        const float visibleRight = static_cast<float>(displayWidth) / static_cast<float>(textureWidth);
        if (visibleRight < right) {
            right = visibleRight;
        }
    }
    if (textureHeight > 0 && displayHeight > 0 && displayHeight < textureHeight) {
        const float visibleBottom = static_cast<float>(displayHeight) / static_cast<float>(textureHeight);
        if (visibleBottom < bottom) {
            bottom = visibleBottom;
        }
    }
}

static SDL_Texture *CreateVulkanVideoTexturePixFmtVulkan(VulkanVideoContext *context, AVFrame *frame, SDL_Renderer *renderer, SDL_PropertiesID props)
{
    AVHWFramesContext *frames = (AVHWFramesContext *)(frame->hw_frames_ctx->data);
    AVVulkanFramesContext *vk = (AVVulkanFramesContext *)(frames->hwctx);
    AVVkFrame *pVkFrame = (AVVkFrame *)frame->data[0];
    Uint32 format;

    switch (vk->format[0]) {
    case VK_FORMAT_G8B8G8R8_422_UNORM:
        format = SDL_PIXELFORMAT_YUY2;
        break;
    case VK_FORMAT_B8G8R8G8_422_UNORM:
        format = SDL_PIXELFORMAT_UYVY;
        break;
    case VK_FORMAT_G8_B8_R8_3PLANE_420_UNORM:
        format = SDL_PIXELFORMAT_IYUV;
        break;
    case VK_FORMAT_G8_B8R8_2PLANE_420_UNORM:
        format = SDL_PIXELFORMAT_NV12;
        break;
    case VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16:
        format = SDL_PIXELFORMAT_P010;
        break;
    default:
        format = SDL_PIXELFORMAT_UNKNOWN;
        break;
    }
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, format);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_VULKAN_TEXTURE_NUMBER, (Sint64)pVkFrame->img[0]);
    return SDL_CreateTextureWithProperties(renderer, props);
}

SDL_Texture *CreateVulkanVideoTexture(VulkanVideoContext *context, AVFrame *frame, SDL_Renderer *renderer, SDL_PropertiesID props)
{
    if (frame->format == AV_PIX_FMT_VULKAN) {
        return CreateVulkanVideoTexturePixFmtVulkan(context, frame, renderer, props);
    } else {
        SDL_SetError("Unknown hardware frame format");
        return NULL;
    }
}

bool Video::GetTextureForVulkanFrame(AVFrame *frame, SDL_Texture **texture) {
    SDL_PropertiesID props;
    float textureWidth = 0.0f;
    float textureHeight = 0.0f;
    AVVkFrame *pVkFrame = (AVVkFrame *)frame->data[0];
    VkImage image = pVkFrame->img[0];
    SDL_Colorspace colorspace = GetFrameColorspace(frame);

    m_texture = nullptr;
    for (auto &entry : m_textureCache) {
        if (entry.image != image) {
            continue;
        }
        if (entry.colorspace != colorspace) {
            SDL_DestroyTexture(entry.texture);
            entry.texture = nullptr;
        } else {
            m_texture = entry.texture;
        }
        break;
    }

    if (!m_texture) {
        props = CreateVideoTextureProperties(frame, SDL_PIXELFORMAT_UNKNOWN, SDL_TEXTUREACCESS_STATIC);
        m_texture = CreateVulkanVideoTexture(vulkan_context, frame, renderer, props);
        SDL_DestroyProperties(props);
        if (!m_texture) {
            return false;
        }

        bool cached = false;
        for (auto &entry : m_textureCache) {
            if (entry.image == image) {
                entry.texture = m_texture;
                entry.colorspace = colorspace;
                cached = true;
                break;
            }
        }
        if (!cached) {
            m_textureCache.push_back({image, m_texture, colorspace});
        }
    }

    if (SDL_GetTextureSize(m_texture, &textureWidth, &textureHeight)) {
        m_textureWidth = static_cast<int>(textureWidth);
        m_textureHeight = static_cast<int>(textureHeight);
    }

    UpdateFrameTextureGeometry(frame, m_codecContext, m_textureWidth, m_textureHeight,
                               m_visibleUvLeft, m_visibleUvTop, m_visibleUvRight, m_visibleUvBottom);
    return true;
}

#ifdef SDL_PLATFORM_WIN32
static SDL_Texture *CreateD3D12VideoTexture(AVFrame *frame, SDL_Renderer *renderer, SDL_PropertiesID props) {
    auto *frames = reinterpret_cast<AVHWFramesContext *>(frame->hw_frames_ctx->data);
    auto *d3d12Frame = reinterpret_cast<AVD3D12VAFrame *>(frame->data[0]);
    if (!d3d12Frame || !d3d12Frame->texture) {
        SDL_SetError("The D3D12VA frame doesn't contain a texture");
        return nullptr;
    }

    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, GetTextureFormat(frames->sw_format));
    SDL_SetPointerProperty(props, SDL_PROP_TEXTURE_CREATE_D3D12_TEXTURE_POINTER, d3d12Frame->texture);
    return SDL_CreateTextureWithProperties(renderer, props);
}

bool Video::GetTextureForD3D12Frame(AVFrame *frame, SDL_Texture **texture) {
    (void)texture;
    auto *d3d12Frame = reinterpret_cast<AVD3D12VAFrame *>(frame->data[0]);
    ID3D12Resource *resource = d3d12Frame ? d3d12Frame->texture : nullptr;
    if (!resource) {
        return false;
    }
    if (d3d12Frame->flags & AV_D3D12VA_FRAME_FLAG_TEXTURE_ARRAY) {
        SDL_SetError("SDL's D3D12 renderer can't sample texture-array frames");
        return false;
    }

    const SDL_Colorspace colorspace = GetFrameColorspace(frame);
    float textureWidth = 0.0f;
    float textureHeight = 0.0f;

    m_texture = nullptr;
    if (!m_willRenderFrames) {
        m_textureWidth = 0;
        m_textureHeight = 0;
        UpdateFrameTextureGeometry(frame, m_codecContext, m_textureWidth, m_textureHeight,
                                   m_visibleUvLeft, m_visibleUvTop, m_visibleUvRight, m_visibleUvBottom);
        return true;
    }
    for (auto &entry : m_d3d12TextureCache) {
        if (entry.resource != resource) {
            continue;
        }
        if (entry.colorspace != colorspace) {
            SDL_DestroyTexture(entry.texture);
            entry.texture = nullptr;
            entry.needsRestore = false;
        } else {
            m_texture = entry.texture;
        }
        break;
    }

    if (!m_texture) {
        const SDL_PropertiesID props = CreateVideoTextureProperties(frame, SDL_PIXELFORMAT_UNKNOWN, SDL_TEXTUREACCESS_STATIC);
        m_texture = CreateD3D12VideoTexture(frame, renderer, props);
        SDL_DestroyProperties(props);
        if (!m_texture) {
            return false;
        }

        bool cached = false;
        for (auto &entry : m_d3d12TextureCache) {
            if (entry.resource == resource) {
                entry.texture = m_texture;
                entry.colorspace = colorspace;
                entry.needsRestore = false;
                cached = true;
                break;
            }
        }
        if (!cached) {
            m_d3d12TextureCache.push_back({resource, m_texture, colorspace});
        }
    }

    if (SDL_GetTextureSize(m_texture, &textureWidth, &textureHeight)) {
        m_textureWidth = static_cast<int>(textureWidth);
        m_textureHeight = static_cast<int>(textureHeight);
    }
    UpdateFrameTextureGeometry(frame, m_codecContext, m_textureWidth, m_textureHeight,
                               m_visibleUvLeft, m_visibleUvTop, m_visibleUvRight, m_visibleUvBottom);
    return true;
}
#endif // SDL_PLATFORM_WIN32

bool Video::GetTextureForSoftwareFrame(AVFrame *frame) {
    const auto avFormat = static_cast<AVPixelFormat>(frame->format);
    const SDL_PixelFormat format = GetTextureFormat(avFormat);
    if (format == SDL_PIXELFORMAT_UNKNOWN || frame->width <= 0 || frame->height <= 0) {
        SDL_SetError("Unsupported software video frame format: %s", av_get_pix_fmt_name(avFormat));
        return false;
    }

    const SDL_Colorspace colorspace = GetFrameColorspace(frame);
    if (!m_softwareTexture ||
        m_softwareWidth != frame->width ||
        m_softwareHeight != frame->height ||
        m_softwareFormat != avFormat ||
        m_softwareColorspace != colorspace) {
        if (m_softwareTexture) {
            SDL_DestroyTexture(m_softwareTexture);
            m_softwareTexture = nullptr;
        }

        const SDL_PropertiesID props = CreateVideoTextureProperties(frame, format, SDL_TEXTUREACCESS_STREAMING);
        m_softwareTexture = SDL_CreateTextureWithProperties(renderer, props);
        SDL_DestroyProperties(props);
        if (!m_softwareTexture) {
            return false;
        }
        m_softwareWidth = frame->width;
        m_softwareHeight = frame->height;
        m_softwareFormat = avFormat;
        m_softwareColorspace = colorspace;
    }

    bool updated = false;
    switch (avFormat) {
    case AV_PIX_FMT_YUV420P:
        updated = SDL_UpdateYUVTexture(m_softwareTexture, nullptr,
                                       frame->data[0], frame->linesize[0],
                                       frame->data[1], frame->linesize[1],
                                       frame->data[2], frame->linesize[2]);
        break;
    case AV_PIX_FMT_NV12:
    case AV_PIX_FMT_NV21:
    case AV_PIX_FMT_P010:
        updated = SDL_UpdateNVTexture(m_softwareTexture, nullptr,
                                      frame->data[0], frame->linesize[0],
                                      frame->data[1], frame->linesize[1]);
        break;
    case AV_PIX_FMT_YUYV422:
    case AV_PIX_FMT_UYVY422:
        updated = SDL_UpdateTexture(m_softwareTexture, nullptr, frame->data[0], frame->linesize[0]);
        break;
    default:
        break;
    }
    if (!updated) {
        if (!SDL_GetError()[0]) {
            SDL_SetError("Can't upload software video frame format: %s", av_get_pix_fmt_name(avFormat));
        }
        return false;
    }

    m_texture = m_softwareTexture;
    m_textureWidth = frame->width;
    m_textureHeight = frame->height;
    UpdateFrameTextureGeometry(frame, m_codecContext, m_textureWidth, m_textureHeight,
                               m_visibleUvLeft, m_visibleUvTop, m_visibleUvRight, m_visibleUvBottom);
    return true;
}

static bool SupportedPixelFormat(enum AVPixelFormat format, bool hasVulkan, bool hasD3D12)
{
    if (format == AV_PIX_FMT_VULKAN) {
        return hasVulkan;
    }
#ifdef SDL_PLATFORM_WIN32
    if (format == AV_PIX_FMT_D3D12) {
        return hasD3D12;
    }
#else
    (void)hasD3D12;
#endif

    return GetTextureFormat(format) != SDL_PIXELFORMAT_UNKNOWN;
}

static enum AVPixelFormat GetSupportedPixelFormat(AVCodecContext *s, const enum AVPixelFormat *pix_fmts)
{
    const enum AVPixelFormat *p;
    auto *video = static_cast<Video *>(s->opaque);
    const bool hasVulkan = video && video->vulkan_context != nullptr;
#ifdef SDL_PLATFORM_WIN32
    const bool hasD3D12 = video && video->d3d12_context != nullptr;
#else
    const bool hasD3D12 = false;
#endif

    for (p = pix_fmts; *p != AV_PIX_FMT_NONE; p++) {
        const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get(*p);

        if (!(desc->flags & AV_PIX_FMT_FLAG_HWACCEL)) {
            /* Software formats are uploaded through SDL textures. */
            break;
        }

        if (SupportedPixelFormat(*p, hasVulkan, hasD3D12)) {
            /* We support this format */
            break;
        }
    }

    if (*p == AV_PIX_FMT_NONE) {
        SDL_Log("Couldn't find a supported pixel format:");
        for (p = pix_fmts; *p != AV_PIX_FMT_NONE; p++) {
            SDL_Log("    %s", av_get_pix_fmt_name(*p));
        }
    }

    return *p;
}

#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(59, 34, 100)
static void AddQueueFamily(AVVulkanDeviceContext *ctx, int idx, int num, VkQueueFlagBits flags)
{
    AVVulkanDeviceQueueFamily *entry = &ctx->qf[ctx->nb_qf++];
    entry->idx = idx;
    entry->num = num;
    entry->flags = flags;
}
#endif /* LIBAVUTIL_VERSION_INT */

#ifdef SDL_PLATFORM_WIN32
static void ReleaseD3D12ExternalDevice(AVHWDeviceContext *hwDevice) {
    auto *context = reinterpret_cast<AVD3D12VADeviceContext *>(hwDevice->hwctx);
    if (context->device) {
        context->device->Release();
        context->device = nullptr;
    }
}
#endif

void SetupVulkanDeviceContextData(VulkanVideoContext *context, AVVulkanDeviceContext *ctx)
{
    ctx->get_proc_addr = vkGetInstanceProcAddr;
    ctx->inst = context->instance;
    ctx->phys_dev = context->physicalDevice;
    ctx->act_dev = context->device;
    ctx->device_features = context->features.device_features;
    ctx->enabled_inst_extensions = context->instanceExtensions;
    ctx->nb_enabled_inst_extensions = context->instanceExtensionsCount;
    ctx->enabled_dev_extensions = context->deviceExtensions;
    ctx->nb_enabled_dev_extensions = context->deviceExtensionsCount;
    AddQueueFamily(ctx, context->graphicsQueueFamilyIndex, context->graphicsQueueCount, VK_QUEUE_GRAPHICS_BIT);
    AddQueueFamily(ctx, context->transferQueueFamilyIndex, context->transferQueueCount, VK_QUEUE_TRANSFER_BIT);
    AddQueueFamily(ctx, context->computeQueueFamilyIndex, context->computeQueueCount, VK_QUEUE_COMPUTE_BIT);
    AddQueueFamily(ctx, context->decodeQueueFamilyIndex, context->decodeQueueCount, VK_QUEUE_VIDEO_DECODE_BIT_KHR);
}

AVCodecContext *Video::OpenVideoStream(AVFormatContext *ic, int stream) { 
    AVCodecContext *context;
    const AVCodecHWConfig *config;
    int i;
    int result;

    context = avcodec_alloc_context3(NULL);
    if (!context) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "avcodec_alloc_context3 failed");
        return NULL;
    }
    context->opaque = this;

    const bool hasVulkan = vulkan_context != nullptr;
#ifdef SDL_PLATFORM_WIN32
    const bool hasD3D12 = d3d12_context != nullptr;
#else
    const bool hasD3D12 = false;
#endif

    decoder = avcodec_find_decoder(AV_CODEC_ID_H264);

    i = 0;
    while (!context->hw_device_ctx &&
           (config = avcodec_get_hw_config(decoder, i++)) != NULL) {
#if 0
        SDL_Log("Found %s hardware acceleration with pixel format %s", av_hwdevice_get_type_name(config->device_type), av_get_pix_fmt_name(config->pix_fmt));
#endif

        if (!(config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) ||
            !SupportedPixelFormat(config->pix_fmt, hasVulkan, hasD3D12)) {
            continue;
        }

#ifdef SDL_PLATFORM_WIN32
        if (config->device_type == AV_HWDEVICE_TYPE_D3D12VA) {
            if (!d3d12_context) {
                continue;
            }
            context->hw_device_ctx = av_hwdevice_ctx_alloc(config->device_type);
            if (!context->hw_device_ctx) {
                continue;
            }

            auto *hwDevice = reinterpret_cast<AVHWDeviceContext *>(context->hw_device_ctx->data);
            auto *device_context = reinterpret_cast<AVD3D12VADeviceContext *>(hwDevice->hwctx);
            d3d12_context->device->AddRef();
            device_context->device = d3d12_context->device;
            hwDevice->free = ReleaseD3D12ExternalDevice;

            result = av_hwdevice_ctx_init(context->hw_device_ctx);
            if (result < 0) {
                SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Couldn't create %s hardware device context: %s", av_hwdevice_get_type_name(config->device_type), av_err2str(result));
                av_buffer_unref(&context->hw_device_ctx);
                continue;
            }
            SDL_Log("Using %s hardware acceleration with pixel format %s", av_hwdevice_get_type_name(config->device_type), av_get_pix_fmt_name(config->pix_fmt));
        } else
#endif
        if (vulkan_context && config->device_type == AV_HWDEVICE_TYPE_VULKAN) {
            context->hw_device_ctx = av_hwdevice_ctx_alloc(config->device_type);
            if (!context->hw_device_ctx) {
                continue;
            }

            auto *device_context = reinterpret_cast<AVVulkanDeviceContext *>(((AVHWDeviceContext *)context->hw_device_ctx->data)->hwctx);
            SetupVulkanDeviceContextData(vulkan_context, device_context);

            result = av_hwdevice_ctx_init(context->hw_device_ctx);
            if (result < 0) {
                SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Couldn't create %s hardware device context: %s", av_hwdevice_get_type_name(config->device_type), av_err2str(result));
                av_buffer_unref(&context->hw_device_ctx);
                continue;
            }
            SDL_Log("Using %s hardware acceleration with pixel format %s", av_hwdevice_get_type_name(config->device_type), av_get_pix_fmt_name(config->pix_fmt));
        } else {
            continue;
        }
    }

    context->get_format = GetSupportedPixelFormat;

    result = avcodec_open2(context, decoder, NULL);
    if (result < 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Couldn't open codec %s: %s", avcodec_get_name(context->codec_id), av_err2str(result));
        avcodec_free_context(&context);
        return NULL;
    }

    return context;
}

bool Video::decodeLoop(bool willRender) {
    if (!m_screenshareActive.load()) {
        return false;
    }

    if (!ensureDecoder(renderer))
        return false;

    m_willRenderFrames = willRender;

    bool displayed = false;

    auto drainFrames = [this, &displayed]() {
        while (true) {
            int ret = avcodec_receive_frame(m_codecContext, m_frame);

            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
                break;
            }

            if (ret < 0) {
                SDL_LogError(
                    SDL_LOG_CATEGORY_APPLICATION,
                    "avcodec_receive_frame failed: %s",
                    av_err2str(ret));
                break;
            }

            if (m_frame->colorspace == AVCOL_SPC_UNSPECIFIED) {
                m_frame->colorspace = AVCOL_SPC_BT709;
            }

            if (m_frame->color_range == AVCOL_RANGE_UNSPECIFIED) {
                m_frame->color_range = AVCOL_RANGE_MPEG;
            }

            if (DisplayVideoTexture(m_frame)) {
                decoded = true;
                displayed = true;
            }
        }
    };

    while (true) {
        std::vector<uint8_t> packetData;
        {
            std::lock_guard lock(queueMutex);

            if (packetQueue.empty())
                break;

            packetData = std::move(packetQueue.front());
            packetQueue.pop();
        }

        uint8_t *data = packetData.data();
        int dataSize = static_cast<int>(packetData.size());

        while (dataSize > 0) {
            av_packet_unref(m_packet);
            int consumed = av_parser_parse2(
                m_parser,
                m_codecContext,
                &m_packet->data,
                &m_packet->size,
                data,
                dataSize,
                AV_NOPTS_VALUE,
                AV_NOPTS_VALUE,
                0
            );

            if (consumed < 0) {
                SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Parser error");
                break;
            }

            data += consumed;
            dataSize -= consumed;

            if (m_packet->size == 0)
                continue;

#ifdef SDL_PLATFORM_WIN32
            PrepareD3D12FramesForDecode();
#endif

            int ret = avcodec_send_packet(m_codecContext, m_packet);

            if (ret == AVERROR(EAGAIN)) {
                drainFrames();
                ret = avcodec_send_packet(m_codecContext, m_packet);
            }
            if (ret < 0) {
                SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,"avcodec_send_packet failed: %s", av_err2str(ret));
            }
            av_packet_unref(m_packet);
            drainFrames();
        }
    }

    return displayed;
}

bool Video::DisplayVideoTexture(AVFrame *frame) {
    if (!GetTextureForFrame(frame, &m_texture)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Couldn't get texture for frame: %s", SDL_GetError());
        return false;
    }

    if (BeginFrameRendering(frame) < 0) {
        return false;
    }

    return FinishFrameRendering(frame) == 0;
}

#ifdef SDL_PLATFORM_WIN32
void Video::PrepareD3D12FramesForDecode() {
    if (!d3d12_context) {
        return;
    }

    for (auto &entry : m_d3d12TextureCache) {
        if (!entry.needsRestore || !entry.resource) {
            continue;
        }
        ExecuteD3D12Barrier(d3d12_context, entry.resource,
                            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                            D3D12_RESOURCE_STATE_COMMON);
        if (entry.texture) {
            if (m_texture == entry.texture) {
                m_texture = nullptr;
            }
            SDL_DestroyTexture(entry.texture);
            entry.texture = nullptr;
        }
        entry.needsRestore = false;
    }
}

int Video::BeginD3D12FrameRendering(D3D12VideoContext *context, AVFrame *frame, SDL_Renderer *renderer) {
    (void)renderer;
    if (!context || !m_willRenderFrames) {
        return 0;
    }

    auto *d3d12Frame = reinterpret_cast<AVD3D12VAFrame *>(frame->data[0]);
    if (!d3d12Frame || !d3d12Frame->texture) {
        return -1;
    }

    if (!ExecuteD3D12Barrier(context, d3d12Frame->texture,
                             D3D12_RESOURCE_STATE_COMMON,
                             D3D12_RESOURCE_STATE_COPY_DEST,
                             d3d12Frame->sync_ctx.fence,
                             d3d12Frame->sync_ctx.fence_value)) {
        return -1;
    }

    for (auto &entry : m_d3d12TextureCache) {
        if (entry.resource == d3d12Frame->texture) {
            entry.needsRestore = true;
            break;
        }
    }
    return 0;
}
#endif // SDL_PLATFORM_WIN32

bool Video::GetTextureForFrame(AVFrame *frame, SDL_Texture **texture)
{
#ifdef SDL_PLATFORM_WIN32
    if (frame->format == AV_PIX_FMT_D3D12 && d3d12_context) {
        return GetTextureForD3D12Frame(frame, texture);
    }
#endif
    if (frame->format == AV_PIX_FMT_VULKAN) {
        return GetTextureForVulkanFrame(frame, texture);
    }
    return GetTextureForSoftwareFrame(frame);
}

int Video::BeginFrameRendering(AVFrame *frame)
{
    if (frame->format == AV_PIX_FMT_VULKAN) {
        return BeginVulkanFrameRendering(vulkan_context, frame, renderer);
    }
#ifdef SDL_PLATFORM_WIN32
    if (frame->format == AV_PIX_FMT_D3D12) {
        return BeginD3D12FrameRendering(d3d12_context, frame, renderer);
    }
#endif
    return 0;
}

int Video::BeginVulkanFrameRendering(VulkanVideoContext *context, AVFrame *frame, SDL_Renderer *renderer)
{
    AVHWFramesContext *frames = (AVHWFramesContext *)(frame->hw_frames_ctx->data);
    AVVulkanFramesContext *vk = (AVVulkanFramesContext *)(frames->hwctx);
    AVVkFrame *pVkFrame = (AVVkFrame *)frame->data[0];

    if (CreateCommandBuffers(context, renderer) < 0) {
        return -1;
    }

    vk->lock_frame(frames, pVkFrame);

    VkTimelineSemaphoreSubmitInfo timeline;
    SDL_zero(timeline);
    timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    timeline.waitSemaphoreValueCount = 1;
    timeline.pWaitSemaphoreValues = pVkFrame->sem_value;

    VkPipelineStageFlags pipelineStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    VkSubmitInfo submitInfo;
    SDL_zero(submitInfo);
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.waitSemaphoreCount = 1;
    submitInfo.pWaitSemaphores = pVkFrame->sem;
    submitInfo.pWaitDstStageMask = &pipelineStageMask;
    submitInfo.pNext = &timeline;

    if (pVkFrame->layout[0] != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        VkCommandBuffer commandBuffer = context->commandBuffers[context->commandBufferIndex];

        VkCommandBufferBeginInfo beginInfo;
        SDL_zero(beginInfo);
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = 0;
        vkBeginCommandBuffer(commandBuffer, &beginInfo);

        VkImageMemoryBarrier2 barrier;
        SDL_zero(barrier);
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        barrier.srcAccessMask = VK_ACCESS_2_NONE;
        barrier.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        barrier.oldLayout = pVkFrame->layout[0];
        barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.image = pVkFrame->img[0];
        barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        barrier.subresourceRange.levelCount = 1;
        barrier.subresourceRange.layerCount = 1;
        barrier.srcQueueFamilyIndex = pVkFrame->queue_family[0];
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;

        VkDependencyInfo dep;
        SDL_zero(dep);
        dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dep.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(commandBuffer, &dep);

        vkEndCommandBuffer(commandBuffer);

        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &context->commandBuffers[context->commandBufferIndex];

        pVkFrame->layout[0] = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        pVkFrame->queue_family[0] = VK_QUEUE_FAMILY_IGNORED;
    }

    VkResult result = vkQueueSubmit(context->graphicsQueue, 1, &submitInfo, 0);
    if (result != VK_SUCCESS) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION , "vkQueueSubmit(): %s", getVulkanResultString(result));
    }

    return 0;
}

int Video::CreateCommandBuffers(VulkanVideoContext *context, SDL_Renderer *renderer)
{
    uint32_t commandBufferCount = (uint32_t)SDL_GetNumberProperty(SDL_GetRendererProperties(renderer), SDL_PROP_RENDERER_VULKAN_SWAPCHAIN_IMAGE_COUNT_NUMBER, 1);

    if (commandBufferCount > context->commandBufferCount) {
        uint32_t needed = (commandBufferCount - context->commandBufferCount);
        VkCommandBuffer *commandBuffers = (VkCommandBuffer *)SDL_realloc(context->commandBuffers, commandBufferCount * sizeof(*commandBuffers));
        if (!commandBuffers) {
            return -1;
        }
        context->commandBuffers = commandBuffers;

        VkCommandBufferAllocateInfo commandBufferAllocateInfo;
        SDL_zero(commandBufferAllocateInfo);
        commandBufferAllocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        commandBufferAllocateInfo.commandPool = context->commandPool;
        commandBufferAllocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commandBufferAllocateInfo.commandBufferCount = needed;
        VkResult result = vkAllocateCommandBuffers(context->device, &commandBufferAllocateInfo, &context->commandBuffers[context->commandBufferCount]);
        if (result != VK_SUCCESS) {
            SDL_SetError("vkAllocateCommandBuffers(): %s", getVulkanResultString(result));
            return -1;
        }

        context->commandBufferCount = commandBufferCount;
    }
    return 0;
}

int Video::FinishFrameRendering(AVFrame *frame) {
    if (frame->format == AV_PIX_FMT_VULKAN) {
        return FinishVulkanFrameRendering(vulkan_context, frame, renderer);
    }
    return 0;
}

int Video::FinishVulkanFrameRendering(VulkanVideoContext *context, AVFrame *frame, SDL_Renderer *renderer) {
    AVHWFramesContext *frames = (AVHWFramesContext *)(frame->hw_frames_ctx->data);
    AVVulkanFramesContext *vk = (AVVulkanFramesContext *)(frames->hwctx);
    AVVkFrame *pVkFrame = (AVVkFrame *)frame->data[0];

    ++pVkFrame->sem_value[0];

    VkTimelineSemaphoreSubmitInfo timeline;
    SDL_zero(timeline);
    timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    timeline.signalSemaphoreValueCount = 1;
    timeline.pSignalSemaphoreValues = pVkFrame->sem_value;

    VkSubmitInfo submitInfo;
    SDL_zero(submitInfo);
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.signalSemaphoreCount = 1;
    submitInfo.pSignalSemaphores = pVkFrame->sem;
    submitInfo.pNext = &timeline;

    VkResult result = vkQueueSubmit(context->graphicsQueue, 1, &submitInfo, 0);
    if (result != VK_SUCCESS) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "vkQueueSubmit(): %s", getVulkanResultString(result));
    }

    vk->unlock_frame(frames, pVkFrame);

    context->commandBufferIndex = (context->commandBufferIndex + 1) % context->commandBufferCount;

    return 0;
}

void Video::setScreenshareActive(bool active) {
    m_screenshareActive.store(active);
    std::lock_guard lock(queueMutex);
    std::queue<std::vector<uint8_t>> empty;
    packetQueue.swap(empty);
}

void Video::receiveEncodedPacket(const std::vector<uint8_t> &packet) {
    if (!m_screenshareActive.load()) {
        return;
    }

    {
        std::lock_guard lock(queueMutex);
        packetQueue.push(std::move(packet));
    }

    SDL_Event event;
    SDL_zero(event);
    event.type = m_wakeupEventType;
    event.common.timestamp = 0;
    SDL_PushEvent(&event);
}

void Video::startScreenShare(const char *encoderName, int width, int height) {
#ifndef _WIN32
    auto encoder = CreateEncoder(Backend::Vulkan);
    if (encoder) {
        encoder->init(encoderName, width, height);
    }
#endif
}
