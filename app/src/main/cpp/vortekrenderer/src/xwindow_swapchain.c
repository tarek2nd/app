#include "xwindow_swapchain.h"
#include "vulkan_helper.h"
#include "time_utils.h"

typedef struct AcquireNextImageRequest {
    RingBuffer* responseRing;
    VkContext* context;
    XWindowSwapchain* swapchain;
    uint64_t timeout;
    VkSemaphore signalSemaphore;
    VkFence fence;
} AcquireNextImageRequest;

typedef struct SetIdleImageRequest {
    XWindowSwapchain* swapchain;
    uint8_t imageIndex;
    uint16_t maxFramerate;
} SetIdleImageRequest;

const VkPresentModeKHR supportedPresentModes[4] = {
    VK_PRESENT_MODE_IMMEDIATE_KHR,
    VK_PRESENT_MODE_MAILBOX_KHR,
    VK_PRESENT_MODE_FIFO_KHR,
    VK_PRESENT_MODE_FIFO_RELAXED_KHR
};

void getWindowSize(JMethods* jmethods, int windowId, short* outSize) {
    outSize[0] = (*jmethods->env)->CallShortMethod(jmethods->env, jmethods->obj, jmethods->getWindowWidth, windowId);
    outSize[1] = (*jmethods->env)->CallShortMethod(jmethods->env, jmethods->obj, jmethods->getWindowHeight, windowId);
}

static AHardwareBuffer* getWindowHardwareBuffer(JMethods* jmethods, int windowId, jboolean useHALPixelFormatBGRA8888) {
    jlong hardwareBufferPtr = (*jmethods->env)->CallLongMethod(jmethods->env, jmethods->obj, jmethods->getWindowHardwareBuffer, windowId, useHALPixelFormatBGRA8888);
    return (AHardwareBuffer*)hardwareBufferPtr;
}

static VkResult createWindowImage(XWindowSwapchain* swapchain, VkFormat imageFormat, VkImageUsageFlags imageUsage) {
    jboolean useHALPixelFormatBGRA8888 = imageFormat == VK_FORMAT_B8G8R8A8_UNORM || imageFormat == VK_FORMAT_B8G8R8A8_SRGB;
    AHardwareBuffer* hardwareBuffer = getWindowHardwareBuffer(swapchain->jmethods, swapchain->windowId, useHALPixelFormatBGRA8888);
    if (!hardwareBuffer) {
        println("swapchain: no Android HardwareBuffer for window=%d format=0x%x", swapchain->windowId, imageFormat);
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    AHardwareBuffer_Desc ahbDesc = {0};
    AHardwareBuffer_describe(hardwareBuffer, &ahbDesc);
    swapchain->imageSize[0] = ahbDesc.width;
    swapchain->imageSize[1] = ahbDesc.height;
    println("swapchain: window AHardwareBuffer window=%d size=%ux%u layers=%u format=0x%x usage=0x%llx stride=%u",
            swapchain->windowId, ahbDesc.width, ahbDesc.height, ahbDesc.layers, ahbDesc.format,
            (unsigned long long)ahbDesc.usage, ahbDesc.stride);

    VkResult result;
    BITMASK_UNSET(imageUsage, VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    BITMASK_SET(imageUsage, VK_IMAGE_USAGE_TRANSFER_DST_BIT);

    VkAndroidHardwareBufferFormatPropertiesANDROID ahbFormatProperties = {0};
    ahbFormatProperties.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID;
    VkAndroidHardwareBufferPropertiesANDROID ahbProperties = {0};
    ahbProperties.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID;
    ahbProperties.pNext = &ahbFormatProperties;
    if (!vulkanWrapper.vkGetAndroidHardwareBufferPropertiesANDROID) {
        println("swapchain: vkGetAndroidHardwareBufferPropertiesANDROID is unavailable");
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    result = vulkanWrapper.vkGetAndroidHardwareBufferPropertiesANDROID(swapchain->device, hardwareBuffer, &ahbProperties);
    if (result != VK_SUCCESS) {
        println("swapchain: vkGetAndroidHardwareBufferPropertiesANDROID failed result=%d (%s)",
                result, vortekVkResultString(result));
        return result;
    }
    println("swapchain: AHardwareBuffer Vulkan properties allocationSize=%llu memoryTypeBits=0x%x",
            (unsigned long long)ahbProperties.allocationSize, ahbProperties.memoryTypeBits);
    println("swapchain: AHardwareBuffer format properties format=0x%x externalFormat=%llu features=0x%x",
            ahbFormatProperties.format, (unsigned long long)ahbFormatProperties.externalFormat,
            ahbFormatProperties.formatFeatures);

    VkFormat vulkanImageFormat;
    if (ahbFormatProperties.externalFormat != 0) {
        vulkanImageFormat = VK_FORMAT_UNDEFINED;
        println("swapchain: creating external-format image externalFormat=%llu",
                (unsigned long long)ahbFormatProperties.externalFormat);
    }
    else if (ahbFormatProperties.format != VK_FORMAT_UNDEFINED) {
        vulkanImageFormat = ahbFormatProperties.format;
        if (vulkanImageFormat != imageFormat) {
            println("swapchain: requested format 0x%x differs from AHardwareBuffer format 0x%x; using AHardwareBuffer format",
                    imageFormat, vulkanImageFormat);
        }
    }
    else {
        println("swapchain: AHardwareBuffer returned neither a Vulkan format nor an external format");
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    }

    VkExternalFormatANDROID externalFormatAndroid = {0};
    externalFormatAndroid.sType = VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID;
    externalFormatAndroid.externalFormat = ahbFormatProperties.externalFormat;

    VkExternalMemoryImageCreateInfo externalMemoryImageInfo = {0};
    externalMemoryImageInfo.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    externalMemoryImageInfo.pNext = ahbFormatProperties.externalFormat != 0 ? &externalFormatAndroid : NULL;
    externalMemoryImageInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;

    VkImageCreateInfo imageInfo = {0};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.pNext = &externalMemoryImageInfo;
    imageInfo.flags = 0;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = vulkanImageFormat;
    imageInfo.extent.width = swapchain->imageSize[0];
    imageInfo.extent.height = swapchain->imageSize[1];
    imageInfo.extent.depth = 1;
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = swapchain->presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR
                      ? imageUsage
                      : VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    result = vulkanWrapper.vkCreateImage(swapchain->device, &imageInfo, NULL, &swapchain->windowImage);
    if (result != VK_SUCCESS) {
        println("swapchain: vkCreateImage(window) failed result=%d (%s) format=0x%x externalFormat=%llu usage=0x%x size=%ux%u",
                result, vortekVkResultString(result), imageInfo.format,
                (unsigned long long)ahbFormatProperties.externalFormat, imageInfo.usage,
                imageInfo.extent.width, imageInfo.extent.height);
        return result;
    }

    VkImportAndroidHardwareBufferInfoANDROID memoryImportInfo = {0};
    memoryImportInfo.sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID;
    memoryImportInfo.buffer = hardwareBuffer;

    VkMemoryDedicatedAllocateInfo memoryDedicatedInfo = {0};
    memoryDedicatedInfo.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    memoryDedicatedInfo.pNext = &memoryImportInfo;
    memoryDedicatedInfo.image = swapchain->windowImage;
    memoryDedicatedInfo.buffer = VK_NULL_HANDLE;

    VkMemoryAllocateInfo memoryInfo = {0};
    memoryInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    memoryInfo.pNext = &memoryDedicatedInfo;
    memoryInfo.allocationSize = ahbProperties.allocationSize;
    memoryInfo.memoryTypeIndex = getMemoryTypeIndex(ahbProperties.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if ((ahbProperties.memoryTypeBits & (1u << memoryInfo.memoryTypeIndex)) == 0 ||
        (getMemoryPropertyFlags(memoryInfo.memoryTypeIndex) & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0) {
        println("swapchain: no compatible device-local memory type bits=0x%x selected=%u flags=0x%x",
                ahbProperties.memoryTypeBits, memoryInfo.memoryTypeIndex,
                getMemoryPropertyFlags(memoryInfo.memoryTypeIndex));
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }

    result = vulkanWrapper.vkAllocateMemory(swapchain->device, &memoryInfo, NULL, &swapchain->windowMemory);
    if (result != VK_SUCCESS) {
        println("swapchain: vkAllocateMemory(window AHardwareBuffer) failed result=%d (%s) size=%llu type=%u",
                result, vortekVkResultString(result), (unsigned long long)memoryInfo.allocationSize,
                memoryInfo.memoryTypeIndex);
        return result;
    }

    result = vulkanWrapper.vkBindImageMemory(swapchain->device, swapchain->windowImage, swapchain->windowMemory, 0);
    if (result != VK_SUCCESS) {
        println("swapchain: vkBindImageMemory(window AHardwareBuffer) failed result=%d (%s)",
                result, vortekVkResultString(result));
    }
    return result;
}

static VkResult createOffscreenImage(XWindowSwapchain* swapchain, XWindowSwapchain_Image* swapchainImage, VkFormat imageFormat, VkImageUsageFlags imageUsage) {
    BITMASK_UNSET(imageUsage, VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    BITMASK_SET(imageUsage, VK_IMAGE_USAGE_TRANSFER_SRC_BIT);

    VkImageCreateInfo imageInfo = {0};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.flags = VK_IMAGE_CREATE_ALIAS_BIT;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = imageFormat;
    imageInfo.extent.width = swapchain->imageSize[0];
    imageInfo.extent.height = swapchain->imageSize[1];
    imageInfo.extent.depth = 1;
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = imageUsage;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkResult result;
    result = vulkanWrapper.vkCreateImage(swapchain->device, &imageInfo, NULL, &swapchainImage->image);
    if (result != VK_SUCCESS) {
        println("swapchain: vkCreateImage(offscreen) failed result=%d (%s) format=0x%x usage=0x%x size=%ux%u",
                result, vortekVkResultString(result), imageInfo.format, imageInfo.usage,
                imageInfo.extent.width, imageInfo.extent.height);
        return result;
    }

    VkMemoryRequirements memReqs;
    vulkanWrapper.vkGetImageMemoryRequirements(swapchain->device, swapchainImage->image, &memReqs);

    VkMemoryAllocateInfo memoryInfo = {0};
    memoryInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    memoryInfo.allocationSize = memReqs.size;
    memoryInfo.memoryTypeIndex = getMemoryTypeIndex(memReqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if ((memReqs.memoryTypeBits & (1u << memoryInfo.memoryTypeIndex)) == 0 ||
        (getMemoryPropertyFlags(memoryInfo.memoryTypeIndex) & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0) {
        println("swapchain: no compatible offscreen memory type bits=0x%x selected=%u flags=0x%x",
                memReqs.memoryTypeBits, memoryInfo.memoryTypeIndex,
                getMemoryPropertyFlags(memoryInfo.memoryTypeIndex));
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }

    result = vulkanWrapper.vkAllocateMemory(swapchain->device, &memoryInfo, NULL, &swapchainImage->memory);
    if (result != VK_SUCCESS) {
        println("swapchain: vkAllocateMemory(offscreen) failed result=%d (%s) size=%llu type=%u",
                result, vortekVkResultString(result), (unsigned long long)memoryInfo.allocationSize,
                memoryInfo.memoryTypeIndex);
        return result;
    }

    result = vulkanWrapper.vkBindImageMemory(swapchain->device, swapchainImage->image, swapchainImage->memory, 0);
    if (result != VK_SUCCESS) {
        println("swapchain: vkBindImageMemory(offscreen) failed result=%d (%s)",
                result, vortekVkResultString(result));
        return result;
    }

    VkFenceCreateInfo fenceInfo = {0};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    result = vulkanWrapper.vkCreateFence(swapchain->device, &fenceInfo, NULL, &swapchainImage->fence);
    if (result != VK_SUCCESS) {
        println("swapchain: vkCreateFence(offscreen) failed result=%d (%s)",
                result, vortekVkResultString(result));
    }
    return result;
}

int getMinImageCountForPresentMode(VkPresentModeKHR presentMode) {
    if (presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR)
        return 1;
    else if (presentMode == VK_PRESENT_MODE_MAILBOX_KHR)
        return 3;
    else
        return 2;
}

int indexOfPresentMode(VkPresentModeKHR presentMode) {
    for (int i = 0; i < ARRAY_SIZE(supportedPresentModes); i++) {
        if (supportedPresentModes[i] == presentMode) return i;
    }
    return -1;
}

static VkResult createCopyCommandBuffers(XWindowSwapchain* swapchain, uint32_t graphicsQueueIndex) {
    VkCommandPoolCreateInfo commandPoolInfo = {0};
    commandPoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    commandPoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    commandPoolInfo.queueFamilyIndex = graphicsQueueIndex;

    VkResult result = vulkanWrapper.vkCreateCommandPool(swapchain->device, &commandPoolInfo, NULL, &swapchain->commandPool);
    if (result != VK_SUCCESS) {
        println("swapchain: vkCreateCommandPool failed result=%d (%s) queueFamily=%u",
                result, vortekVkResultString(result), graphicsQueueIndex);
        return result;
    }

    VkCommandBufferAllocateInfo commandBufferInfo = {0};
    commandBufferInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    commandBufferInfo.commandPool = swapchain->commandPool;
    commandBufferInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    commandBufferInfo.commandBufferCount = swapchain->imageCount;

    swapchain->commandBuffers = calloc(swapchain->imageCount, sizeof(VkCommandBuffer));
    if (!swapchain->commandBuffers) {
        println("swapchain: host allocation failed for %u command buffers", swapchain->imageCount);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    result = vulkanWrapper.vkAllocateCommandBuffers(swapchain->device, &commandBufferInfo, swapchain->commandBuffers);
    if (result != VK_SUCCESS) {
        println("swapchain: vkAllocateCommandBuffers failed result=%d (%s) count=%u",
                result, vortekVkResultString(result), commandBufferInfo.commandBufferCount);
        MEMFREE(swapchain->commandBuffers);
    }
    return result;
}

static void setIdleImageThread(void* param) {
    SetIdleImageRequest* req = param;

    XWindowSwapchain_Image* swapchainImage = &req->swapchain->images[req->imageIndex];
    const uint64_t timeout = 100000000;
    vulkanWrapper.vkWaitForFences(req->swapchain->device, 1, &swapchainImage->fence, VK_TRUE, timeout);

    uint64_t frameTime = NSEC_PER_SEC / req->maxFramerate;
    uint64_t now = nanoTime();

    uint64_t lastIdleTime = req->swapchain->lastIdleTime > 0 ? req->swapchain->lastIdleTime : now;
    lastIdleTime = lastIdleTime <= (now - frameTime) ? now + frameTime : lastIdleTime + frameTime;
    uint64_t delayNanos = lastIdleTime - now;
    req->swapchain->lastIdleTime = lastIdleTime;

    struct timespec ts = {.tv_sec = (time_t)(delayNanos / 1000000000ULL), .tv_nsec = (long)(delayNanos % 1000000000ULL)};
    nanosleep(&ts, NULL);

    swapchainImage->acquired = false;
    free(req);
}

VkSurfaceFormatKHR* getSurfaceFormats(uint32_t* formatCount) {
    static const VkFormat supportedFormats[] = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB};
    int supportedFormatCount = ARRAY_SIZE(supportedFormats);
    VkSurfaceFormatKHR* surfaceFormats = calloc(supportedFormatCount, sizeof(VkSurfaceFormatKHR));

    if (!surfaceFormats) {
        println("surfaceFormats: allocation failed");
        if (formatCount) *formatCount = 0;
        return NULL;
    }

    if (formatCount) *formatCount = supportedFormatCount;

    for (int i = 0; i < supportedFormatCount; i++) {
        surfaceFormats[i].format = supportedFormats[i];
        surfaceFormats[i].colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    }

    return surfaceFormats;
}

XWindowSwapchain* XWindowSwapchain_create(VkDevice device, uint32_t graphicsQueueIndex, VkSwapchainCreateInfoKHR* swapchainInfo, JMethods* jmethods, int windowId, VkResult* outResult) {
    VkResult result = VK_ERROR_OUT_OF_HOST_MEMORY;
    XWindowSwapchain* swapchain = calloc(1, sizeof(XWindowSwapchain));
    if (!swapchain) {
        println("swapchain: unable to allocate swapchain host object");
        if (outResult) *outResult = result;
        return NULL;
    }
    swapchain->device = device;
    swapchain->windowId = windowId;
    swapchain->presentMode = swapchainInfo->presentMode;
    swapchain->imageCount = swapchainInfo->minImageCount;
    swapchain->images = calloc(swapchain->imageCount, sizeof(XWindowSwapchain_Image));
    swapchain->jmethods = jmethods;
    if (!swapchain->images) {
        println("swapchain: unable to allocate %u image records", swapchain->imageCount);
        goto error;
    }
    getWindowSize(swapchain->jmethods, windowId, swapchain->windowSize);
    println("swapchain: create window=%d requested=%ux%u actualWindow=%dx%d format=0x%x usage=0x%x images=%u presentMode=%d",
            windowId, swapchainInfo->imageExtent.width, swapchainInfo->imageExtent.height,
            swapchain->windowSize[0], swapchain->windowSize[1], swapchainInfo->imageFormat,
            swapchainInfo->imageUsage, swapchainInfo->minImageCount, swapchainInfo->presentMode);

    result = createWindowImage(swapchain, swapchainInfo->imageFormat, swapchainInfo->imageUsage);
    if (result != VK_SUCCESS) goto error;
    result = createCopyCommandBuffers(swapchain, graphicsQueueIndex);
    if (result != VK_SUCCESS) goto error;

    for (int i = 0; i < swapchain->imageCount; i++) {
        if (swapchain->presentMode != VK_PRESENT_MODE_IMMEDIATE_KHR) {
            result = createOffscreenImage(swapchain, &swapchain->images[i], swapchainInfo->imageFormat, swapchainInfo->imageUsage);
            if (result != VK_SUCCESS) goto error;
        }
        else {
            swapchain->images[i].image = swapchain->windowImage;
            swapchain->images[i].memory = swapchain->windowMemory;
        }
    }

    vulkanWrapper.vkGetDeviceQueue(device, graphicsQueueIndex, 0, &swapchain->queue);
    if (outResult) *outResult = VK_SUCCESS;
    return swapchain;

error:
    println("swapchain: creation failed result=%d (%s)", result, vortekVkResultString(result));
    XWindowSwapchain_destroy(device, swapchain);
    if (outResult) *outResult = result;
    return NULL;
}

void XWindowSwapchain_destroy(VkDevice device, XWindowSwapchain* swapchain) {
    if (!swapchain) return;
    if (swapchain->windowImage) {
        vulkanWrapper.vkDestroyImage(device, swapchain->windowImage, NULL);
        swapchain->windowImage = VK_NULL_HANDLE;
    }

    if (swapchain->windowMemory) {
        vulkanWrapper.vkFreeMemory(device, swapchain->windowMemory, NULL);
        swapchain->windowMemory = VK_NULL_HANDLE;
    }

    if (swapchain->commandBuffers) {
        vulkanWrapper.vkFreeCommandBuffers(device, swapchain->commandPool, swapchain->imageCount, swapchain->commandBuffers);
        MEMFREE(swapchain->commandBuffers);
    }

    if (swapchain->commandPool) {
        vulkanWrapper.vkDestroyCommandPool(device, swapchain->commandPool, NULL);
        swapchain->commandPool = NULL;
    }

    for (int i = 0; swapchain->images && i < swapchain->imageCount; i++) {
        XWindowSwapchain_Image* swapchainImage = &swapchain->images[i];

        if (swapchain->presentMode != VK_PRESENT_MODE_IMMEDIATE_KHR) {
            if (swapchainImage->image) {
                vulkanWrapper.vkDestroyImage(device, swapchainImage->image, NULL);
                swapchainImage->image = VK_NULL_HANDLE;
            }

            if (swapchainImage->memory) {
                vulkanWrapper.vkFreeMemory(device, swapchainImage->memory, NULL);
                swapchainImage->memory = VK_NULL_HANDLE;
            }
        }

        if (swapchainImage->fence) {
            vulkanWrapper.vkDestroyFence(device, swapchainImage->fence, NULL);
            swapchainImage->fence = VK_NULL_HANDLE;
        }
    }

    MEMFREE(swapchain->images);
    MEMFREE(swapchain);
}

static void acquireNextImageThread(void* param) {
    AcquireNextImageRequest* req = param;
    VkResult result = VK_SUCCESS;
    uint64_t endTime = nanoTime() + req->timeout;

    int imageIndex = -1;
    uint32_t busyWaitIter = 0;
    while (req->context->status >= 0) {
        bool failed = false;
        for (int i = 0; i < req->swapchain->imageCount; i++) {
            XWindowSwapchain_Image* swapchainImage = &req->swapchain->images[i];
            if (!swapchainImage->acquired) {
                if (swapchainImage->fence) {
                    VkResult status = vulkanWrapper.vkGetFenceStatus(req->swapchain->device, swapchainImage->fence);
                    if (status == VK_NOT_READY) continue;
                    if (status != VK_SUCCESS) {
                        println("vkGetFenceStatus failed during image acquire image=%d result=%d (%s)",
                                i, status, vortekVkResultString(status));
                        result = status;
                        failed = true;
                        break;
                    }
                }
                swapchainImage->acquired = true;
                imageIndex = i;
                break;
            }
        }
        if (failed) break;

        if (RingBuffer_hasStatus(req->context->clientRing, SWAPCHAIN_STATUS_SUBOPTIMAL)) {
            result = VK_SUBOPTIMAL_KHR;
            break;
        }

        if (imageIndex >= 0) break;

        if (req->timeout == 0) {
            result = VK_NOT_READY;
            break;
        }
        else if (req->timeout != UINT64_MAX) {
            uint64_t currentTime = nanoTime();
            if (currentTime > endTime) {
                result = VK_TIMEOUT;
                break;
            }
        }

        busyWaitIter = busyWait(busyWaitIter);
    }

    if (req->context->status < 0) result = req->context->status;

    if ((result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) && (req->signalSemaphore || req->fence)) {
        VkSubmitInfo submitInfo = {0};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        if (req->signalSemaphore) {
            submitInfo.pSignalSemaphores = &req->signalSemaphore;
            submitInfo.signalSemaphoreCount = 1;
        }

        VkResult submitResult = vulkanWrapper.vkQueueSubmit(req->swapchain->queue, 1, &submitInfo, req->fence);
        if (submitResult != VK_SUCCESS) {
            println("vkQueueSubmit failed while signaling acquired image index=%d result=%d (%s)",
                    imageIndex, submitResult, vortekVkResultString(submitResult));
            result = submitResult;
            req->swapchain->images[imageIndex].acquired = false;
            if (submitResult == VK_ERROR_DEVICE_LOST) req->context->status = submitResult;
        }
    }

    char outputBuffer[8];
    *(int*)(outputBuffer + 0) = result;
    *(int*)(outputBuffer + 4) = imageIndex;
    if (!RingBuffer_write(req->responseRing, outputBuffer, sizeof(outputBuffer))) {
        println("failed to return image-acquire result=%d imageIndex=%d to client ring", result, imageIndex);
    }
    free(req);
}

void XWindowSwapchain_acquireNextImage(XWindowSwapchain* swapchain, VkContext* context, uint64_t timeout, VkSemaphore signalSemaphore, VkFence fence, ringid_t ringId) {
    RingBuffer* responseRing = NULL;
    if (context && ringId < RING_POOL_ARRAY_LEN) responseRing = context->ringPool[ringId].ring;
    if (!swapchain || !context || !responseRing) {
        println("image acquire failed: invalid swapchain=%p context=%p ringId=%u responseRing=%p",
                (void*)swapchain, (void*)context, ringId, (void*)responseRing);
        if (responseRing) {
            int response[2] = {VK_ERROR_INITIALIZATION_FAILED, -1};
            if (!RingBuffer_write(responseRing, response, sizeof(response))) {
                println("image acquire failed: cannot return invalid-request error to client");
            }
        }
        return;
    }

    short windowSize[2];
    getWindowSize(swapchain->jmethods, swapchain->windowId, windowSize);

    if (swapchain->windowSize[0] != windowSize[0] || swapchain->windowSize[1] != windowSize[1]) {
        RingBuffer_setStatus(context->clientRing, SWAPCHAIN_STATUS_SUBOPTIMAL);
    }

    AcquireNextImageRequest* acquireNextImageRequest = calloc(1, sizeof(AcquireNextImageRequest));
    if (!acquireNextImageRequest) {
        println("image acquire failed: cannot allocate request");
        int response[2] = {VK_ERROR_OUT_OF_HOST_MEMORY, -1};
        if (!RingBuffer_write(responseRing, response, sizeof(response))) {
            println("image acquire failed: cannot return allocation error to client");
        }
        return;
    }
    acquireNextImageRequest->responseRing = responseRing;
    acquireNextImageRequest->context = context;
    acquireNextImageRequest->swapchain = swapchain;
    acquireNextImageRequest->signalSemaphore = signalSemaphore;
    acquireNextImageRequest->fence = fence;
    acquireNextImageRequest->timeout = timeout;

    ThreadPool_run(context->threadPool, acquireNextImageThread, acquireNextImageRequest);
}

void XWindowSwapchain_presentImage(XWindowSwapchain* swapchain, VkContext* context, uint32_t imageIndex, VkSemaphore* waitSemaphores, uint32_t waitSemaphoreCount) {
    if (!swapchain || imageIndex >= swapchain->imageCount) {
        println("image present failed: invalid swapchain=%p imageIndex=%u imageCount=%u",
                (void*)swapchain, imageIndex, swapchain ? swapchain->imageCount : 0);
        return;
    }
    if (swapchain->presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR) {
        (*swapchain->jmethods->env)->CallVoidMethod(swapchain->jmethods->env, swapchain->jmethods->obj,
                                                    swapchain->jmethods->updateWindowContent, swapchain->windowId);
        swapchain->images[imageIndex].acquired = false;
        return;
    }

    XWindowSwapchain_Image* swapchainImage = &swapchain->images[imageIndex];
    VkCommandBuffer commandBuffer = swapchain->commandBuffers[imageIndex];

    VkCommandBufferBeginInfo beginInfo = {0};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VkResult result = vulkanWrapper.vkBeginCommandBuffer(commandBuffer, &beginInfo);
    if (result != VK_SUCCESS) {
        println("vkBeginCommandBuffer failed during present imageIndex=%u result=%d (%s)",
                imageIndex, result, vortekVkResultString(result));
        swapchainImage->acquired = false;
        if (result == VK_ERROR_DEVICE_LOST) context->status = result;
        return;
    }

    VkImageCopy region = {0};
    region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.srcSubresource.layerCount = 1;
    region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.dstSubresource.layerCount = 1;
    region.extent.width = swapchain->imageSize[0];
    region.extent.height = swapchain->imageSize[1];
    region.extent.depth = 1;

    vulkanWrapper.vkCmdCopyImage(commandBuffer, swapchainImage->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, swapchain->windowImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    result = vulkanWrapper.vkEndCommandBuffer(commandBuffer);
    if (result != VK_SUCCESS) {
        println("vkEndCommandBuffer failed during present imageIndex=%u result=%d (%s)",
                imageIndex, result, vortekVkResultString(result));
        swapchainImage->acquired = false;
        if (result == VK_ERROR_DEVICE_LOST) context->status = result;
        return;
    }

    VkSubmitInfo submitInfo = {0};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &commandBuffer;
    submitInfo.waitSemaphoreCount = waitSemaphoreCount;
    submitInfo.pWaitSemaphores = waitSemaphores;

    VkPipelineStageFlags waitDstStageMask[waitSemaphoreCount > 0 ? waitSemaphoreCount : 1];
    if (waitSemaphoreCount > 0) {
        for (int i = 0; i < waitSemaphoreCount; i++) waitDstStageMask[i] = VK_PIPELINE_STAGE_TRANSFER_BIT;
        submitInfo.pWaitDstStageMask = waitDstStageMask;
    }

    result = vulkanWrapper.vkQueueSubmit(swapchain->queue, 1, &submitInfo, swapchainImage->fence);
    if (result != VK_SUCCESS) {
        println("vkQueueSubmit failed during present imageIndex=%u waitSemaphores=%u result=%d (%s)",
                imageIndex, waitSemaphoreCount, result, vortekVkResultString(result));
        swapchainImage->acquired = false;
        if (result == VK_ERROR_DEVICE_LOST) context->status = result;
        return;
    }

    (*swapchain->jmethods->env)->CallVoidMethod(swapchain->jmethods->env, swapchain->jmethods->obj,
                                                swapchain->jmethods->updateWindowContent, swapchain->windowId);

    if (swapchain->presentMode == VK_PRESENT_MODE_FIFO_KHR) {
        SetIdleImageRequest* setIdleImageRequest = calloc(1, sizeof(SetIdleImageRequest));
        setIdleImageRequest->swapchain = swapchain;
        setIdleImageRequest->imageIndex = imageIndex;
        setIdleImageRequest->maxFramerate = context->maxFramerate;
        ThreadPool_run(context->threadPool, setIdleImageThread, setIdleImageRequest);
    }
    else swapchainImage->acquired = false;
}