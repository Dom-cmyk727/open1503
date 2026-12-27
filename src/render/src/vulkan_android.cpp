// Works around a bug in Huawei's Maleoon driver (libmaleoon_v200.so, seen on a 920C).
//
// vkCreateDescriptorSetLayout copies a VkDescriptorSetLayoutBindingFlagsCreateInfo. With
// bindingCount 0 and a pBindingFlags that is not null, the copy's own pointer is never set, yet
// freed at the end: a crash whenever malloc hands out memory that was used before. wgpu passes
// exactly that (Rust's empty slices are not null) for the empty layout of every new device.
// The Vulkan specification ignores pBindingFlags when bindingCount is 0, so null means the same.
//
// The linker's --wrap=dlsym (cmake/WgpuNative.cmake) sends wgpu's only dlsym of Vulkan here.
#include <atomic>
#include <cstdio>
#include <cstring>

#include <vulkan/vulkan_core.h>

extern "C" void* __real_dlsym(void* handle, const char* name);
extern "C" void* __wrap_dlsym(void* handle, const char* name);

namespace {

std::atomic<PFN_vkGetInstanceProcAddr> g_instance_proc{nullptr};
std::atomic<PFN_vkGetDeviceProcAddr> g_device_proc{nullptr};
std::atomic<PFN_vkCreateDescriptorSetLayout> g_create_layout{nullptr};

VKAPI_ATTR VkResult VKAPI_CALL create_layout(VkDevice device,
                                             const VkDescriptorSetLayoutCreateInfo* info,
                                             const VkAllocationCallbacks* allocator,
                                             VkDescriptorSetLayout* layout) {
    // The chain is const for the driver only; wgpu builds it on its stack for this one call.
    for (auto* next = static_cast<VkBaseOutStructure*>(const_cast<void*>(info->pNext));
         next != nullptr; next = next->pNext) {
        if (next->sType == VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO) {
            auto* flags = reinterpret_cast<VkDescriptorSetLayoutBindingFlagsCreateInfo*>(next);
            if (flags->bindingCount == 0 && flags->pBindingFlags != nullptr) {
                flags->pBindingFlags = nullptr;
                static std::atomic_flag said = ATOMIC_FLAG_INIT;
                if (!said.test_and_set()) {
                    std::fprintf(stderr, "open1503: empty Vulkan layout made safe for the driver\n");
                }
            }
        }
    }
    return g_create_layout.load()(device, info, allocator, layout);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice device, const char* name) {
    const PFN_vkVoidFunction found = g_device_proc.load()(device, name);
    if (found != nullptr && std::strcmp(name, "vkCreateDescriptorSetLayout") == 0) {
        g_create_layout = reinterpret_cast<PFN_vkCreateDescriptorSetLayout>(found);
        return reinterpret_cast<PFN_vkVoidFunction>(&create_layout);
    }
    return found;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL instance_proc(VkInstance instance, const char* name) {
    const PFN_vkVoidFunction found = g_instance_proc.load()(instance, name);
    if (found != nullptr && std::strcmp(name, "vkGetDeviceProcAddr") == 0) {
        g_device_proc = reinterpret_cast<PFN_vkGetDeviceProcAddr>(found);
        return reinterpret_cast<PFN_vkVoidFunction>(&device_proc);
    }
    return found;
}

} // namespace

extern "C" void* __wrap_dlsym(void* handle, const char* name) {
    void* found = __real_dlsym(handle, name);
    if (found != nullptr && name != nullptr && std::strcmp(name, "vkGetInstanceProcAddr") == 0) {
        g_instance_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(found);
        return reinterpret_cast<void*>(&instance_proc);
    }
    return found;
}
