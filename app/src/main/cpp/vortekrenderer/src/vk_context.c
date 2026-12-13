#include <errno.h>

#include "vk_context.h"
#include "vulkan_helper.h"
#include "request_handler.h"
#include "sysvshared_memory.h"
#include "string_utils.h"
#include "jni_utils.h"

static void loadJMethods(JMethods* jmethods) {
    JNIEnv* env;
    (*jmethods->jvm)->AttachCurrentThread(jmethods->jvm, &env, NULL);
    jmethods->env = env;

    jclass cls = (*env)->GetObjectClass(env, jmethods->obj);
    jmethods->getWindowWidth = (*env)->GetMethodID(env, cls, "getWindowWidth", "(I)S");
    jmethods->getWindowHeight = (*env)->GetMethodID(env, cls, "getWindowHeight", "(I)S");
    jmethods->getWindowHardwareBuffer = (*env)->GetMethodID(env, cls, "getWindowHardwareBuffer", "(IZ)J");
    jmethods->updateWindowContent = (*env)->GetMethodID(env, cls, "updateWindowContent", "(I)V");
}

static ExtraDataRequest* waitForExtraDataRequest(VkContext* context, uint16_t requestId) {
    ExtraDataRequest* result = NULL;
    uint32_t busyWaitIter = 0;

    while (context->status >= 0) {
        result = NULL;
        pthread_mutex_lock(&context->extraDataRequestsMutex);
        for (int i = 0; i < context->extraDataRequests.size; i++) {
            ExtraDataRequest* extraDataRequest = context->extraDataRequests.elements[i];
            if (extraDataRequest->requestId == requestId) {
                result = extraDataRequest;
                ArrayList_removeAt(&context->extraDataRequests, i);
                break;
            }
        }
        pthread_mutex_unlock(&context->extraDataRequestsMutex);

        if (result) break;
        busyWaitIter = busyWait(busyWaitIter);
    }

    return context->status >= 0 ? result : NULL;
}

static void* requestHandlerThread(void* param) {
    VkContext* context = param;
    loadJMethods(&context->jmethods);
    ExtraDataRequest* extraDataRequest = NULL;

    while (context->status >= 0) {
        int requestCode = vt_recv(context->serverRing, &context->inputBuffer, &context->inputBufferSize, &context->memoryPool);
        if (requestCode < 0) break;

        if (requestCode > INT16_MAX) {
            uint16_t requestId = requestCode & 0xffff;
            requestCode = requestCode >> 16;
            extraDataRequest = waitForExtraDataRequest(context, requestId);
            if (!extraDataRequest) break;
            context->inputBufferSize = extraDataRequest->size;
            context->inputBuffer = extraDataRequest->data;
        }
        else if (requestCode == REQUEST_CODE_GET_PIPELINE_READY) {
            uint64_t pendingPipelineId = 0;
            memcpy(&pendingPipelineId, context->inputBuffer + 0, sizeof(uint64_t));
            VkPipeline pipeline = AsyncPipelineManager_getHandle(&context->asyncPipelineManager, pendingPipelineId);
#if (VK_USE_64_BIT_PTR_DEFINES == 1)
            uint64_t pipelineId = pipeline ? (uint64_t)(uintptr_t)(pipeline) : 0;
#else
            uint64_t pipelineId = pipeline ? (uint64_t)(pipeline) : 0;
#endif
            vt_send(context->clientRing, pipeline ? VK_SUCCESS : VK_NOT_READY, &pipelineId, sizeof(uint64_t));
        }
        else {
            uint64_t traceRequestNumber;
            bool traceRequest = vortekShouldTraceRequest(context, &traceRequestNumber);
            uint64_t requestStartTime = context->debugLevel == VORTEK_DEBUG_VERBOSE ? nanoTime() : 0;
            if (traceRequest) {
                println("Vortek trace #%llu source=server request=%s size=%d",
                        (unsigned long long)traceRequestNumber, requestCodeToString(requestCode),
                        context->inputBufferSize);
                if (context->debugLevel == VORTEK_DEBUG_VERBOSE) {
                    println("Vortek verbose begin #%llu requestCode=%d inputBytes=%d deviceStatus=%d",
                            (unsigned long long)traceRequestNumber, requestCode,
                            context->inputBufferSize, context->status);
                }
            }

            HandleRequestFunc handleRequestFunc = getHandleRequestFunc(requestCode);
            if (handleRequestFunc) {
                handleRequestFunc(context);
            }
            else {
                println("Vortek error: no handler for requestCode=%d name=%s inputBytes=%d",
                        requestCode, requestCodeToString(requestCode), context->inputBufferSize);
            }
            if (traceRequest && context->debugLevel == VORTEK_DEBUG_VERBOSE) {
                println("Vortek verbose end #%llu request=%s elapsedNs=%llu deviceStatus=%d",
                        (unsigned long long)traceRequestNumber, requestCodeToString(requestCode),
                        (unsigned long long)(nanoTime() - requestStartTime), context->status);
            }
        }

        mp_free(&context->memoryPool);

        if (extraDataRequest) {
            MEMFREE(extraDataRequest->data);
            MEMFREE(extraDataRequest);
        }

        context->inputBuffer = NULL;
        context->inputBufferSize = 0;
    }

    (*context->jmethods.jvm)->DetachCurrentThread(context->jmethods.jvm);
    mp_free(&context->memoryPool);
    return NULL;
}

static bool setupRingBuffers(VkContext* context) {
    int shmFds[2 + RING_POOL_ARRAY_LEN];
    for (int i = 0; i < ARRAY_SIZE(shmFds); i++) shmFds[i] = -1;

    shmFds[0] = ashmemCreateRegion("vt-server-ring", RingBuffer_getSHMemSize(SERVER_RING_BUFFER_SIZE));
    if (shmFds[0] < 0) {
        println("ringBuffers: failed to create server shared memory: %s", strerror(errno));
        goto error;
    }
    shmFds[1] = ashmemCreateRegion("vt-client-ring", RingBuffer_getSHMemSize(CLIENT_RING_BUFFER_SIZE));
    if (shmFds[1] < 0) {
        println("ringBuffers: failed to create client shared memory: %s", strerror(errno));
        goto error;
    }

    context->serverRing = RingBuffer_create(shmFds[0], SERVER_RING_BUFFER_SIZE);
    if (!context->serverRing) {
        println("ringBuffers: failed to map server ring buffer");
        goto error;
    }

    context->clientRing = RingBuffer_create(shmFds[1], CLIENT_RING_BUFFER_SIZE);
    if (!context->clientRing) {
        println("ringBuffers: failed to map client ring buffer");
        goto error;
    }

    for (int i = 0; i < RING_POOL_ARRAY_LEN; i++) {
        shmFds[2+i] = ashmemCreateRegion("vt-ring-pool", RingBuffer_getSHMemSize(RING_POOL_BUFFER_SIZE));
        if (shmFds[2+i] < 0) {
            println("ringBuffers: failed to create ring-pool shared memory index=%d: %s", i, strerror(errno));
            goto error;
        }
        context->ringPool[i].ring = RingBuffer_create(shmFds[2+i], RING_POOL_BUFFER_SIZE);
        if (!context->ringPool[i].ring) {
            println("ringBuffers: failed to map ring-pool buffer index=%d", i);
            goto error;
        }
        context->ringPool[i].ring->useSemaphores = true;
        context->ringPool[i].acquired = false;
    }

    int result = send_fds(context->clientFd, shmFds, ARRAY_SIZE(shmFds), NULL, 0);
    if (result < 0) {
        println("ringBuffers: send_fds failed: %s", strerror(errno));
        goto error;
    }

    for (int i = 0; i < ARRAY_SIZE(shmFds); i++) {
        close(shmFds[i]);
        shmFds[i] = -1;
    }

    result = pthread_create(&context->requestHandlerThread, NULL, requestHandlerThread, context);
    if (result != 0) {
        context->requestHandlerThread = 0;
        println("ringBuffers: request handler thread creation failed: %s", strerror(result));
        goto error;
    }
    return true;

error:
    for (int i = 0; i < ARRAY_SIZE(shmFds); i++) {
        if (shmFds[i] >= 0) close(shmFds[i]);
    }
    RingBuffer_free(context->serverRing);
    RingBuffer_free(context->clientRing);
    context->serverRing = NULL;
    context->clientRing = NULL;
    for (int i = 0; i < RING_POOL_ARRAY_LEN; i++) {
        RingBuffer_free(context->ringPool[i].ring);
        context->ringPool[i].ring = NULL;
    }
    return false;
}

VkContext* createVkContext(JNIEnv* env, jobject obj, int clientFd, jobject options) {
    if (!options) {
        println("Vortek context creation failed: renderer options are null");
        return NULL;
    }
    jobjectArray exposedDeviceExtensions = getJFieldByName(env, options, "exposedDeviceExtensions", JSIGNATURE_ARRAY_STRING).l;

    VkContext* context = calloc(1, sizeof(VkContext));
    if (!context) {
        println("Vortek context creation failed: host allocation failed");
        return NULL;
    }
    context->clientFd = clientFd;
    context->vkMaxVersion = getJFieldByName(env, options, "vkMaxVersion", "I").i;
    context->maxDeviceMemory = getJFieldByName(env, options, "maxDeviceMemory", "S").s;
    context->imageCacheSize = getJFieldByName(env, options, "imageCacheSize", "S").s;
    context->resourceMemoryType = getJFieldByName(env, options, "resourceMemoryType", "B").b;
    context->presentMode = getJFieldByName(env, options, "presentMode", "B").b;
    context->exposedDeviceExtensions = jstringArrayToCharArray(env, exposedDeviceExtensions);
    context->maxFramerate = getJFieldByName(env, options, "maxFramerate", "S").s;
    context->asyncPipelineCreation = getJFieldByName(env, options, "asyncPipelineCreation", "Z").b;
    context->debugLevel = getJFieldByName(env, options, "debugLevel", "I").i;
    if (context->debugLevel < VORTEK_DEBUG_NONE || context->debugLevel > VORTEK_DEBUG_VERBOSE) {
        context->debugLevel = VORTEK_DEBUG_FULL;
    }
    println("Vortek options: vkMaxVersion=%d maxDeviceMemory=%d imageCacheSize=%d resourceMemoryType=%u presentMode=%u maxFramerate=%u asyncPipelineCreation=%d debugLevel=%d exposedExtensions=%d",
            context->vkMaxVersion, context->maxDeviceMemory, context->imageCacheSize,
            context->resourceMemoryType, context->presentMode, context->maxFramerate,
            context->asyncPipelineCreation, context->debugLevel,
            context->exposedDeviceExtensions ? context->exposedDeviceExtensions->size : 0);

    if (context->maxFramerate > 0) context->presentMode = indexOfPresentMode(VK_PRESENT_MODE_FIFO_KHR);
    if (context->presentMode == indexOfPresentMode(VK_PRESENT_MODE_FIFO_KHR) && context->maxFramerate == 0) {
        context->maxFramerate = 60;
    }

    pthread_mutex_init(&context->extraDataRequestsMutex, NULL);
    pthread_mutex_init(&context->asyncPipelineManager.pendingPipelinesMutex, NULL);

    mp_init(&context->memoryPool, MEMORY_POOL_MAX_SIZE);
    context->threadPool = ThreadPool_init(THREAD_POOL_NUM_THREADS);
    if (!context->threadPool) {
        println("Vortek context creation failed: thread pool initialization failed");
        destroyVkContext(env, context);
        return NULL;
    }

    (*env)->GetJavaVM(env, &context->jmethods.jvm);
    context->jmethods.obj = (*env)->NewGlobalRef(env, obj);

    if (!setupRingBuffers(context)) {
        println("Vortek context creation failed while setting up shared ring buffers");
        destroyVkContext(env, context);
        return NULL;
    }

    return context;
}

bool vortekShouldTraceRequest(VkContext* context, uint64_t* requestNumber) {
    if (context->debugLevel == VORTEK_DEBUG_NONE) return false;
    uint64_t currentRequest = ++context->debugRequestCount;
    if (requestNumber) *requestNumber = currentRequest;
    if (context->debugLevel >= VORTEK_DEBUG_FULL) return true;
    return context->debugLevel == VORTEK_DEBUG_SAMPLE &&
            currentRequest % VORTEK_DEBUG_SAMPLE_INTERVAL == 0;
}

void destroyVkContext(JNIEnv* env, VkContext* context) {
    context->status = VK_ERROR_DEVICE_LOST;

    if (context->requestHandlerThread) {
        RingBuffer_setStatus(context->serverRing, RING_STATUS_EXIT);
        RingBuffer_setStatus(context->clientRing, RING_STATUS_EXIT);

        for (int i = 0; i < RING_POOL_ARRAY_LEN; i++) {
            RingBuffer_setStatus(context->ringPool[i].ring, RING_STATUS_EXIT);
        }

        pthread_join(context->requestHandlerThread, NULL);

        context->requestHandlerThread = 0;
        RingBuffer_free(context->serverRing);
        RingBuffer_free(context->clientRing);

        for (int i = 0; i < RING_POOL_ARRAY_LEN; i++) {
            RingBuffer_free(context->ringPool[i].ring);
        }
    }

    if (context->threadPool) {
        ThreadPool_destroy(context->threadPool);
        context->threadPool = NULL;
    }

    if (context->jmethods.obj) {
        (*env)->DeleteGlobalRef(env, context->jmethods.obj);
        context->jmethods.obj = NULL;
    }

    context->graphicsQueueIndex = 0;

    if (context->textureDecoder) {
        TextureDecoder_destroy(context->textureDecoder);
        context->textureDecoder = NULL;
    }

    ArrayList_free(context->exposedDeviceExtensions, true);
    context->exposedDeviceExtensions = NULL;

    ArrayList_free(context->disabledDeviceExtensions, true);
    context->disabledDeviceExtensions = NULL;

    ArrayList_free(&context->extraDataRequests, true);
    pthread_mutex_destroy(&context->extraDataRequestsMutex);

    AsyncPipelineManager_destroy(&context->asyncPipelineManager);

    MEMFREE(context->memoryPool.data);
    free(context);
}

bool handleExtraDataRequest(VkContext* context, uint16_t requestId, int requestLength) {
    void* data = NULL;
    if (requestLength > 0) {
        data = calloc(requestLength, 1);
        int bytesRead = sock_read(context->clientFd, data, requestLength);
        if (bytesRead != requestLength) return false;
    }

    ExtraDataRequest* extraDataRequest = calloc(1, sizeof(ExtraDataRequest));
    extraDataRequest->requestId = requestId;
    extraDataRequest->size = requestLength;
    extraDataRequest->data = data;

    pthread_mutex_lock(&context->extraDataRequestsMutex);
    ArrayList_add(&context->extraDataRequests, extraDataRequest);
    pthread_mutex_unlock(&context->extraDataRequestsMutex);
    return true;
}