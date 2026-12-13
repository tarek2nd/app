#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "gladio.h"

#define GLADIO_LOG_DIR "/sdcard/Documents/Winlator"
#define GLADIO_LOG_PATH GLADIO_LOG_DIR "/gladio_log.txt"
#define GLADIO_LOG_TAG "Gladio"
#define GLADIO_LOG_LINE_SIZE 4096

static pthread_mutex_t gladioLogMutex = PTHREAD_MUTEX_INITIALIZER;
static bool gladioLogDirectoryReady;
static bool gladioLogPathErrorReported;

static bool ensureGladioLogDirectory(void) {
    if (gladioLogDirectoryReady) return true;

    if (mkdir("/sdcard/Documents", 0775) != 0 && errno != EEXIST) return false;
    if (mkdir(GLADIO_LOG_DIR, 0775) != 0 && errno != EEXIST) return false;

    struct stat status;
    if (stat(GLADIO_LOG_DIR, &status) != 0 || !S_ISDIR(status.st_mode)) {
        errno = ENOTDIR;
        return false;
    }

    gladioLogDirectoryReady = true;
    return true;
}

void gladioLog(const char* format, ...) {
    char message[GLADIO_LOG_LINE_SIZE];
    char line[GLADIO_LOG_LINE_SIZE + 128];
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

    pthread_mutex_lock(&gladioLogMutex);
    __android_log_write(ANDROID_LOG_DEBUG, GLADIO_LOG_TAG, message);

    int fd = -1;
    int savedErrno = 0;
    bool writeFailed = false;
    if (ensureGladioLogDirectory()) {
        fd = open(GLADIO_LOG_PATH, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0664);
    }
    if (fd >= 0) {
        size_t written = 0;
        while (written < safeLength) {
            ssize_t result = write(fd, line + written, safeLength - written);
            if (result < 0 && errno == EINTR) continue;
            if (result <= 0) {
                savedErrno = errno;
                writeFailed = true;
                break;
            }
            written += (size_t)result;
        }
        close(fd);
    }
    else {
        savedErrno = errno;
        writeFailed = true;
    }
    if (writeFailed && !gladioLogPathErrorReported) {
        gladioLogPathErrorReported = true;
        __android_log_print(ANDROID_LOG_ERROR, GLADIO_LOG_TAG,
                            "Cannot write %s: %s", GLADIO_LOG_PATH, strerror(savedErrno));
    }
    pthread_mutex_unlock(&gladioLogMutex);
}
