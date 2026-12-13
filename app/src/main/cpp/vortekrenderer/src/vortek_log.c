#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "vortek.h"

#define VORTEK_LOG_DIR "/sdcard/Documents/Winlator"
#define VORTEK_LOG_PATH VORTEK_LOG_DIR "/vortek_log.txt"
#define VORTEK_LOG_TAG "Vortek"
#define VORTEK_LOG_LINE_SIZE 8192

static pthread_mutex_t logMutex = PTHREAD_MUTEX_INITIALIZER;
static bool logDirectoryReady;
static bool logPathErrorReported;
static volatile int imageBindFailureCount;
static volatile int bufferBindFailureCount;

static bool isErrorFormat(const char* format) {
    return strstr(format, "failed") || strstr(format, "Failed") ||
           strstr(format, "error") || strstr(format, "Error") ||
           strstr(format, "invalid") || strstr(format, "Invalid") ||
           strstr(format, "unable") || strstr(format, "Unable") ||
           strstr(format, "unavailable") || strstr(format, "Unavailable") ||
           strstr(format, "truncated") || strstr(format, "limit reached") ||
           strstr(format, "exceeds") || strstr(format, "No compatible") ||
           strstr(format, "no handler") || strstr(format, "not implemented");
}

static bool ensureLogDirectory(void) {
    if (logDirectoryReady) return true;

    if (mkdir("/sdcard/Documents", 0775) != 0 && errno != EEXIST) return false;
    if (mkdir(VORTEK_LOG_DIR, 0775) != 0 && errno != EEXIST) return false;

    struct stat status;
    if (stat(VORTEK_LOG_DIR, &status) != 0 || !S_ISDIR(status.st_mode)) {
        errno = ENOTDIR;
        return false;
    }

    logDirectoryReady = true;
    return true;
}

static void writeLogFile(const char* line, size_t length) {
    if (!ensureLogDirectory()) goto error;

    int fd = open(VORTEK_LOG_PATH, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0664);
    if (fd < 0) goto error;

    size_t written = 0;
    while (written < length) {
        ssize_t result = write(fd, line + written, length - written);
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) {
            int savedErrno = errno;
            close(fd);
            errno = savedErrno;
            goto error;
        }
        written += (size_t)result;
    }

    close(fd);
    return;

error:
    if (!logPathErrorReported) {
        logPathErrorReported = true;
        __android_log_print(ANDROID_LOG_ERROR, VORTEK_LOG_TAG,
                            "Cannot write %s: %s", VORTEK_LOG_PATH, strerror(errno));
    }
}

void vortekLog(const char* format, ...) {
    if (!isErrorFormat(format)) return;

    if (strstr(format, "vkBindImageMemory failed") &&
        __sync_fetch_and_add(&imageBindFailureCount, 1) >= 4) return;
    if (strstr(format, "vkBindBufferMemory failed") &&
        __sync_fetch_and_add(&bufferBindFailureCount, 1) >= 4) return;

    char message[VORTEK_LOG_LINE_SIZE];
    char line[VORTEK_LOG_LINE_SIZE + 128];
    va_list args;
    va_start(args, format);
    int messageLength = vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (messageLength < 0) return;

    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    struct tm localTime;
    localtime_r(&now.tv_sec, &localTime);

    int lineLength = snprintf(line, sizeof(line),
                              "%04d-%02d-%02d %02d:%02d:%02d.%03ld pid=%d tid=%d %s\n",
                              localTime.tm_year + 1900, localTime.tm_mon + 1, localTime.tm_mday,
                              localTime.tm_hour, localTime.tm_min, localTime.tm_sec,
                              now.tv_nsec / 1000000, getpid(), gettid(), message);
    if (lineLength < 0) return;
    size_t safeLength = (size_t)lineLength < sizeof(line) ? (size_t)lineLength : sizeof(line) - 1;

    pthread_mutex_lock(&logMutex);
    __android_log_write(ANDROID_LOG_ERROR, VORTEK_LOG_TAG, message);
    writeLogFile(line, safeLength);
    pthread_mutex_unlock(&logMutex);
}

const char* vortekVkResultString(VkResult result) {
    switch (result) {
        case VK_SUCCESS: return "VK_SUCCESS";
        case VK_NOT_READY: return "VK_NOT_READY";
        case VK_TIMEOUT: return "VK_TIMEOUT";
        case VK_EVENT_SET: return "VK_EVENT_SET";
        case VK_EVENT_RESET: return "VK_EVENT_RESET";
        case VK_INCOMPLETE: return "VK_INCOMPLETE";
        case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
        case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
        case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
        case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
        case VK_ERROR_MEMORY_MAP_FAILED: return "VK_ERROR_MEMORY_MAP_FAILED";
        case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
        case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
        case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
        case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
        case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
        case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
        case VK_ERROR_FRAGMENTED_POOL: return "VK_ERROR_FRAGMENTED_POOL";
        case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
        case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
        case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
        case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
        case VK_ERROR_VALIDATION_FAILED_EXT: return "VK_ERROR_VALIDATION_FAILED_EXT";
        case VK_ERROR_INVALID_EXTERNAL_HANDLE: return "VK_ERROR_INVALID_EXTERNAL_HANDLE";
        case VK_ERROR_NOT_PERMITTED_KHR: return "VK_ERROR_NOT_PERMITTED_KHR";
        default: return "VK_RESULT_UNKNOWN";
    }
}
