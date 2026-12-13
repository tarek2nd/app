#include <errno.h>

#include "resource_memory.h"
#include "sysvshared_memory.h"
#include "vulkan_helper.h"
#include "dma_utils.h"

extern int AHardwareBuffer_getFd(AHardwareBuffer* hardwareBuffer);
extern DeviceMemoryInfo deviceMemoryInfo;

static ResourceMemory* internalAllocate() {
    ResourceMemory* resourceMemory = calloc(1, sizeof(ResourceMemory));
    resourceMemory->memory = VK_NULL_HANDLE;
    resourceMemory->fd = -1;
    return resourceMemory;
}

static void closeFd(int* fd) {
    if (*fd >= 0) {
        close(*fd);
        *fd = -1;
    }
}

static AHardwareBuffer* allocateHardwareBuffer(uint32_t size) {
    AHardwareBuffer_Desc buffDesc = {0};
    buffDesc.width = size;
    buffDesc.height = 1;
    buffDesc.layers = 1;
    buffDesc.usage = AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;
    buffDesc.format = AHARDWAREBUFFER_FORMAT_BLOB;

    AHardwareBuffer* hardwareBuffer = NULL;
    int result = AHardwareBuffer_allocate(&buffDesc, &hardwareBuffer);
    if (result != 0 || !hardwareBuffer) {
        println("resourceMemory: AHardwareBuffer_allocate failed result=%d size=%d", result, size);
    }

    return hardwareBuffer;
}

ResourceMemory* ResourceMemory_allocate(VkContext* context, VkDevice device, VkMemoryAllocateInfo* memoryInfo) {
    uint64_t maxAllocationSize = (VkDeviceSize)context->maxDeviceMemory << 20;
    if (maxAllocationSize == 0) maxAllocationSize = deviceMemoryInfo.maxAllocationSize;
    if ((context->totalAllocationSize + memoryInfo->allocationSize) >= maxAllocationSize) {
        println("resourceMemory: allocation limit reached current=%llu request=%llu limit=%llu",
                (unsigned long long)context->totalAllocationSize,
                (unsigned long long)memoryInfo->allocationSize,
                (unsigned long long)maxAllocationSize);
        return NULL;
    }

    VkResult result;
    ResourceMemory* resourceMemory = internalAllocate();
    if (!resourceMemory) {
        println("resourceMemory: host allocation of ResourceMemory failed");
        return NULL;
    }
    println("resourceMemory: allocate size=%llu memoryType=%u propertyFlags=0x%x hostVisible=%d mode=%u",
            (unsigned long long)memoryInfo->allocationSize, memoryInfo->memoryTypeIndex,
            getMemoryPropertyFlags(memoryInfo->memoryTypeIndex),
            isHostVisibleMemory(memoryInfo->memoryTypeIndex), context->resourceMemoryType);
    if (isHostVisibleMemory(memoryInfo->memoryTypeIndex)) {
        bool hasExternalMemoryFd = context->hasExternalMemoryFd;
        bool hasExternalMemoryDMABuf = context->hasExternalMemoryDMABuf;

        switch (context->resourceMemoryType) {
            case RESOURCE_MEMORY_TYPE_OPAQUE_FD:
                hasExternalMemoryFd = true;
                hasExternalMemoryDMABuf = false;
                break;
            case RESOURCE_MEMORY_TYPE_DMA_BUF:
                hasExternalMemoryFd = false;
                hasExternalMemoryDMABuf = true;
                break;
            case RESOURCE_MEMORY_TYPE_AHARDWAREBUFFER:
                hasExternalMemoryFd = false;
                hasExternalMemoryDMABuf = false;
                break;
        }

        if (hasExternalMemoryFd) {
            println("resourceMemory: using OPAQUE_FD export");
            VkExportMemoryAllocateInfo exportMemoryInfo = {0};
            exportMemoryInfo.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
            exportMemoryInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
            exportMemoryInfo.pNext = memoryInfo->pNext;
            memoryInfo->pNext = &exportMemoryInfo;
            result = vulkanWrapper.vkAllocateMemory(device, memoryInfo, NULL, &resourceMemory->memory);
            memoryInfo->pNext = exportMemoryInfo.pNext;
            if (result != VK_SUCCESS) {
                println("resourceMemory: OPAQUE_FD vkAllocateMemory failed result=%d (%s)",
                        result, vortekVkResultString(result));
                goto error;
            }

            VkMemoryGetFdInfoKHR getFdInfo = {0};
            getFdInfo.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
            getFdInfo.memory = resourceMemory->memory;
            getFdInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;

            int fd = -1;
            result = vulkanWrapper.vkGetMemoryFd(device, &getFdInfo, &fd);
            if (result != VK_SUCCESS || fd < 0) {
                println("resourceMemory: vkGetMemoryFd failed result=%d (%s) fd=%d",
                        result, vortekVkResultString(result), fd);
                closeFd(&fd);
                goto error;
            }
            resourceMemory->fd = fd;
            println("resourceMemory: OPAQUE_FD export succeeded fd=%d", fd);
        }
        else {
            if ((getMemoryPropertyFlags(memoryInfo->memoryTypeIndex) & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) {
                memoryInfo->memoryTypeIndex = getMemoryTypeIndex(0x7FFFFFFF, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            }

            bool useExternalMemoryAHB = !hasExternalMemoryDMABuf;
            if (hasExternalMemoryDMABuf) {
                println("resourceMemory: attempting DMA-BUF import");
                int fd = dmabuf_alloc(memoryInfo->allocationSize);
                if (fd >= 0) {
                    int dupFd = dup(fd);
                    if (dupFd >= 0) {
                        VkImportMemoryFdInfoKHR memoryImportInfo = {0};
                        memoryImportInfo.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
                        memoryImportInfo.fd = dupFd;
                        memoryImportInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

                        memoryImportInfo.pNext = memoryInfo->pNext;
                        memoryInfo->pNext = &memoryImportInfo;
                        result = vulkanWrapper.vkAllocateMemory(device, memoryInfo, NULL, &resourceMemory->memory);
                        memoryInfo->pNext = memoryImportInfo.pNext;
                        if (result == VK_SUCCESS) {
                            resourceMemory->fd = fd;
                            fd = -1;
                            dupFd = -1;
                            println("resourceMemory: DMA-BUF import succeeded fd=%d", resourceMemory->fd);
                        }
                        else {
                            println("resourceMemory: DMA-BUF vkAllocateMemory failed result=%d (%s)",
                                    result, vortekVkResultString(result));
                            useExternalMemoryAHB = true;
                        }
                    }
                    else {
                        println("resourceMemory: dup(DMA-BUF fd=%d) failed: %s", fd, strerror(errno));
                        useExternalMemoryAHB = true;
                    }
                    closeFd(&fd);
                    closeFd(&dupFd);
                }
                else {
                    println("resourceMemory: dmabuf_alloc failed size=%llu", (unsigned long long)memoryInfo->allocationSize);
                    useExternalMemoryAHB = true;
                }
            }

            if (useExternalMemoryAHB) {
                println("resourceMemory: using Android HardwareBuffer import");
                if (memoryInfo->allocationSize > UINT32_MAX) {
                    println("resourceMemory: AHardwareBuffer size exceeds uint32_t: %llu",
                            (unsigned long long)memoryInfo->allocationSize);
                    goto error;
                }
                AHardwareBuffer* hardwareBuffer = allocateHardwareBuffer(memoryInfo->allocationSize);
                if (!hardwareBuffer) goto error;
                resourceMemory->hardwareBuffer = hardwareBuffer;

                int fd = AHardwareBuffer_getFd(hardwareBuffer);
                if (fd < 0) goto error;

                VkImportAndroidHardwareBufferInfoANDROID memoryImportInfo = {0};
                memoryImportInfo.sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID;
                memoryImportInfo.buffer = hardwareBuffer;

                memoryImportInfo.pNext = memoryInfo->pNext;
                memoryInfo->pNext = &memoryImportInfo;
                result = vulkanWrapper.vkAllocateMemory(device, memoryInfo, NULL, &resourceMemory->memory);
                memoryInfo->pNext = memoryImportInfo.pNext;
                if (result != VK_SUCCESS) {
                    println("resourceMemory: AHardwareBuffer vkAllocateMemory failed result=%d (%s)",
                            result, vortekVkResultString(result));
                    goto error;
                }
                resourceMemory->fd = fd;
            }
        }
    }
    else {
        result = vulkanWrapper.vkAllocateMemory(device, memoryInfo, NULL, &resourceMemory->memory);
        if (result != VK_SUCCESS) {
            println("resourceMemory: vkAllocateMemory failed result=%d (%s)",
                    result, vortekVkResultString(result));
            goto error;
        }
    }

    if (result == VK_SUCCESS) context->totalAllocationSize += memoryInfo->allocationSize;
    resourceMemory->allocationSize = memoryInfo->allocationSize;
    resourceMemory->memoryTypeIndex = memoryInfo->memoryTypeIndex;
    println("resourceMemory: allocation succeeded object=%p trackedTotal=%llu",
            (void*)resourceMemory, (unsigned long long)context->totalAllocationSize);
    return resourceMemory;

error:
    println("resourceMemory: allocation failed, releasing partial resources");
    ResourceMemory_free(context, device, resourceMemory);
    return NULL;
}

void ResourceMemory_free(VkContext* context, VkDevice device, ResourceMemory* resourceMemory) {
    if (!resourceMemory) return;

    closeFd(&resourceMemory->fd);
    if (resourceMemory->memory) {
        vulkanWrapper.vkFreeMemory(device, resourceMemory->memory, NULL);
        resourceMemory->memory = VK_NULL_HANDLE;

        uint64_t totalAllocationSize = context->totalAllocationSize;
        totalAllocationSize = totalAllocationSize > resourceMemory->allocationSize ? (totalAllocationSize - resourceMemory->allocationSize) : 0;
        context->totalAllocationSize = totalAllocationSize;
    }

    if (resourceMemory->hardwareBuffer) {
        AHardwareBuffer_release(resourceMemory->hardwareBuffer);
        resourceMemory->hardwareBuffer = NULL;
    }

    resourceMemory->allocationSize = 0;
    MEMFREE(resourceMemory);
}