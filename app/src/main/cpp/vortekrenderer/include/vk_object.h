#ifndef VK_OBJECT_H
#define VK_OBJECT_H

#include "vortek.h"

#define VKOBJECT_NULL_ID 0
#define VKOBJECT_IS_NULL(obj) (obj == NULL || obj->id == VKOBJECT_NULL_ID)

typedef struct VkObject {
    uint64_t id;
    VkObjectType type;
    void* tag;
    void* handle;
} VkObject;

extern VkObject* VkObject_create(VkObjectType type, uint64_t id);
extern void VkObject_free(VkObject* object);
extern void* VkObject_toHandle(VkObject* object);
extern void* VkObject_fromId(uint64_t id);
extern VkObject* VkObject_fromHandle(void* handle);
extern VkObject vkNullObject;

#if (VK_USE_64_BIT_PTR_DEFINES == 1)
#define VkObject_fromId64(id) VkObject_fromId(id)
#define VkObject_toHandle64(object) VkObject_toHandle(object)
#define VkObject_fromHandle64(handle) VkObject_fromHandle(handle)
#define VT_PTR_TO_NDHANDLE(type, ptr) ((type)(ptr))
#define VT_NDHANDLE_TO_PTR(type, handle) ((type)(handle))
#else
static inline uint64_t VkObject_fromId64(uint64_t id) {
    return id != VKOBJECT_NULL_ID ? id : (uint64_t)VK_NULL_HANDLE;
}
static inline uint64_t VkObject_toHandle64(VkObject* object) {
    return (uint64_t)(uintptr_t)VkObject_toHandle(object);
}
static inline VkObject* VkObject_fromHandle64(uint64_t handle) {
    return VkObject_fromHandle((void*)(uintptr_t)handle);
}
#define VT_PTR_TO_NDHANDLE(type, ptr) ((type)(uintptr_t)(ptr))
#define VT_NDHANDLE_TO_PTR(type, handle) ((type)(uintptr_t)(handle))
#endif

#endif