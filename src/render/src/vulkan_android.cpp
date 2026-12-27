// Between wgpu and Vulkan on Android: a driver bug, and the compiled programs kept on the disk.
//
// 1. Works around a bug in Huawei's Maleoon driver (libmaleoon_v200.so, seen on a 920C).
//
// vkCreateDescriptorSetLayout copies a VkDescriptorSetLayoutBindingFlagsCreateInfo. With
// bindingCount 0 and a pBindingFlags that is not null, the copy's own pointer is never set, yet
// freed at the end: a crash whenever malloc hands out memory that was used before. wgpu passes
// exactly that (Rust's empty slices are not null) for the empty layout of every new device.
// The Vulkan specification ignores pBindingFlags when bindingCount is 0, so null means the same.
//
// The linker's --wrap=dlsym (cmake/WgpuNative.cmake) sends wgpu's only dlsym of Vulkan here.
//
// 2. Android keeps no compiled Vulkan programs for an app, so each start compiled all of them again.
// wgpu creates its pipelines without a VkPipelineCache; here they get one that is read from and
// written to $TMPDIR/vulkan_programs.bin (the app's cache folder). While the driver works with a
// file's data the file has another name, so that data it cannot stand crashes one start at most.
//
// 3. wgpu takes texture memory in blocks of 128 MiB and maps each as a whole. That took 21 to 61 ms
// on the 920C, under wgpu's lock: the picture stood still for as long, also when another thread
// asked. One block is kept ready, made by a thread of its own.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <sys/system_properties.h>
#include <vulkan/vulkan_core.h>

namespace anno::render::gpu {
void keep_vulkan_programs(); // called by gpu.cpp
std::uint64_t vulkan_memory_bytes(); // called by the app
void release_vulkan_spare();
}

extern "C" void* __real_dlsym(void* handle, const char* name);
extern "C" void* __wrap_dlsym(void* handle, const char* name);

namespace {

std::atomic<PFN_vkGetInstanceProcAddr> g_instance_proc{nullptr};
std::atomic<PFN_vkGetDeviceProcAddr> g_device_proc{nullptr};
std::atomic<PFN_vkCreateDescriptorSetLayout> g_create_layout{nullptr};
std::atomic<PFN_vkCreateGraphicsPipelines> g_create_graphics{nullptr};
std::atomic<PFN_vkCreateComputePipelines> g_create_compute{nullptr};
std::atomic<PFN_vkDestroyDevice> g_destroy_device{nullptr};
std::atomic<PFN_vkAllocateMemory> g_allocate{nullptr};
std::atomic<PFN_vkFreeMemory> g_free{nullptr};
std::atomic<PFN_vkMapMemory> g_map{nullptr};

/// The programs of the first device that compiles; another device at the same time gets none.
struct Programs {
    std::mutex mutex;
    VkDevice device = VK_NULL_HANDLE;
    VkPipelineCache cache = VK_NULL_HANDLE;
    std::size_t loaded = 0; ///< bytes the file gave
    std::atomic<std::uint32_t> made{0};
    std::atomic<std::uint64_t> made_us{0}; ///< summed over the threads
};
Programs g_programs;

constexpr std::uint32_t kMagic = 0x3150564FU; // "OVP1"
constexpr std::size_t kMaxBytes = std::size_t{64} << 20U;

struct FileHeader {
    std::uint32_t magic = kMagic;
    std::uint32_t reserved = 0;
    std::uint64_t system = 0; ///< hash of the Android build: a new one may bring a new driver
    std::uint64_t bytes = 0;
    std::uint64_t hash = 0;
};

std::uint64_t fnv(const void* data, std::size_t n) {
    std::uint64_t h = 0xCBF29CE484222325U;
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < n; ++i) {
        h = (h ^ p[i]) * 0x100000001B3U;
    }
    return h;
}

std::uint64_t system_hash() {
    char value[PROP_VALUE_MAX] = {};
    const int n = __system_property_get("ro.build.fingerprint", value);
    return fnv(value, n > 0 ? static_cast<std::size_t>(n) : 0);
}

std::string programs_path() {
    const char* dir = std::getenv("TMPDIR");
    return dir == nullptr || *dir == '\0' ? std::string() : std::string(dir) + "/vulkan_programs.bin";
}

std::vector<unsigned char> read_programs(const std::string& path) {
    std::vector<unsigned char> data;
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) {
        return data;
    }
    FileHeader h;
    if (std::fread(&h, sizeof h, 1, f) == 1 && h.magic == kMagic && h.system == system_hash() &&
        h.bytes > 0 && h.bytes <= kMaxBytes) {
        data.resize(static_cast<std::size_t>(h.bytes));
        if (std::fread(data.data(), 1, data.size(), f) != data.size() ||
            fnv(data.data(), data.size()) != h.hash) {
            data.clear();
        }
    }
    std::fclose(f);
    return data;
}

VkPipelineCache programs_for(VkDevice device) {
    Programs& p = g_programs;
    const std::lock_guard lock(p.mutex);
    if (p.device != VK_NULL_HANDLE) {
        return p.device == device ? p.cache : VK_NULL_HANDLE;
    }
    p.device = device;
    const std::string path = programs_path();
    const auto create = reinterpret_cast<PFN_vkCreatePipelineCache>(
        g_device_proc.load()(device, "vkCreatePipelineCache"));
    if (path.empty() || create == nullptr) {
        return VK_NULL_HANDLE;
    }
    std::vector<unsigned char> data = read_programs(path);
    (void)std::rename(path.c_str(), (path + ".try").c_str());
    VkPipelineCacheCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    info.initialDataSize = data.size();
    info.pInitialData = data.empty() ? nullptr : data.data();
    if (create(device, &info, nullptr, &p.cache) != VK_SUCCESS) {
        p.cache = VK_NULL_HANDLE;
        data.clear();
    }
    p.loaded = data.size();
    return p.cache;
}

class CompileTimer {
public:
    CompileTimer() = default;
    CompileTimer(const CompileTimer&) = delete;
    CompileTimer& operator=(const CompileTimer&) = delete;
    ~CompileTimer() {
        g_programs.made_us += static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() -
                                                                  start_)
                .count());
        ++g_programs.made;
    }

private:
    std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
};

VKAPI_ATTR VkResult VKAPI_CALL create_graphics(VkDevice device, VkPipelineCache cache,
                                               std::uint32_t count,
                                               const VkGraphicsPipelineCreateInfo* infos,
                                               const VkAllocationCallbacks* allocator,
                                               VkPipeline* pipelines) {
    const VkPipelineCache used = cache != VK_NULL_HANDLE ? cache : programs_for(device);
    const CompileTimer timer;
    return g_create_graphics.load()(device, used, count, infos, allocator, pipelines);
}

VKAPI_ATTR VkResult VKAPI_CALL create_compute(VkDevice device, VkPipelineCache cache,
                                              std::uint32_t count,
                                              const VkComputePipelineCreateInfo* infos,
                                              const VkAllocationCallbacks* allocator,
                                              VkPipeline* pipelines) {
    const VkPipelineCache used = cache != VK_NULL_HANDLE ? cache : programs_for(device);
    const CompileTimer timer;
    return g_create_compute.load()(device, used, count, infos, allocator, pipelines);
}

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

/// 3. (see the top) One block of GPU memory, mapped and ready, of the first device that asks.
struct Spare {
    std::mutex mutex;
    VkDevice device = VK_NULL_HANDLE;
    std::uint32_t type = 0;
    bool has_flags = false;
    VkMemoryAllocateFlagsInfo flags{};
    VkDeviceMemory memory = VK_NULL_HANDLE; ///< null: used, being made, or not to be had
    void* data = nullptr;
    bool making = false;
    std::thread maker;
    /// Handed out, and not yet mapped by wgpu (as it sees it).
    std::vector<std::pair<VkDeviceMemory, void*>> handed;
};
Spare g_spare;

/// The size of every block taken from the driver, for vulkan_memory_bytes().
struct Taken {
    std::mutex mutex;
    std::unordered_map<VkDeviceMemory, VkDeviceSize> blocks;
    std::uint64_t bytes = 0;
};
Taken g_taken;

VkResult take(VkDevice device, const VkMemoryAllocateInfo* info,
              const VkAllocationCallbacks* allocator, VkDeviceMemory* memory) {
    const VkResult result = g_allocate.load()(device, info, allocator, memory);
    if (result == VK_SUCCESS) {
        const std::lock_guard lock(g_taken.mutex);
        g_taken.blocks[*memory] = info->allocationSize;
        g_taken.bytes += info->allocationSize;
    }
    return result;
}

void give_back(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks* allocator) {
    {
        const std::lock_guard lock(g_taken.mutex);
        if (const auto it = g_taken.blocks.find(memory); it != g_taken.blocks.end()) {
            g_taken.bytes -= it->second;
            g_taken.blocks.erase(it);
        }
    }
    g_free.load()(device, memory, allocator);
}
constexpr VkDeviceSize kBlockBytes = VkDeviceSize{128} << 20U; ///< wgpu's block for textures

void make_spare() {
    Spare& s = g_spare;
    VkMemoryAllocateInfo info{};
    VkMemoryAllocateFlagsInfo flags{};
    VkDevice device = VK_NULL_HANDLE;
    {
        const std::lock_guard lock(s.mutex);
        device = s.device;
        flags = s.flags;
        info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        info.pNext = s.has_flags ? &flags : nullptr;
        info.allocationSize = kBlockBytes;
        info.memoryTypeIndex = s.type;
    }
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* data = nullptr;
    if (take(device, &info, nullptr, &memory) != VK_SUCCESS) {
        memory = VK_NULL_HANDLE;
    } else if (g_map.load()(device, memory, 0, VK_WHOLE_SIZE, 0, &data) != VK_SUCCESS) {
        give_back(device, memory, nullptr);
        memory = VK_NULL_HANDLE;
    }
    const std::lock_guard lock(s.mutex);
    s.memory = memory;
    s.data = data;
    s.making = false;
}

VKAPI_ATTR VkResult VKAPI_CALL allocate_memory(VkDevice device, const VkMemoryAllocateInfo* info,
                                               const VkAllocationCallbacks* allocator,
                                               VkDeviceMemory* memory) {
    // Only plain blocks: nothing chained but the allocation flags.
    const auto* next = static_cast<const VkBaseInStructure*>(info->pNext);
    const bool has_flags =
        next != nullptr && next->sType == VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    if (info->allocationSize != kBlockBytes || allocator != nullptr || g_map.load() == nullptr ||
        g_free.load() == nullptr || (next != nullptr && (!has_flags || next->pNext != nullptr))) {
        return take(device, info, allocator, memory);
    }
    VkMemoryAllocateFlagsInfo flags{};
    if (has_flags) {
        flags = *reinterpret_cast<const VkMemoryAllocateFlagsInfo*>(next);
    }
    Spare& s = g_spare;
    {
        const std::lock_guard lock(s.mutex);
        if (s.device == VK_NULL_HANDLE) {
            s.device = device;
            s.type = info->memoryTypeIndex;
            s.has_flags = has_flags;
            s.flags = flags;
        }
        if (s.device == device && s.type == info->memoryTypeIndex && s.has_flags == has_flags &&
            s.flags.flags == flags.flags && s.flags.deviceMask == flags.deviceMask && !s.making) {
            const bool ready = s.memory != VK_NULL_HANDLE;
            if (ready) {
                *memory = s.memory;
                s.handed.emplace_back(s.memory, s.data);
                s.memory = VK_NULL_HANDLE;
                s.data = nullptr;
            }
            if (s.maker.joinable()) {
                s.maker.join(); // over already: it is not `making`
            }
            s.making = true;
            s.maker = std::thread(make_spare);
            if (ready) {
                return VK_SUCCESS;
            }
        }
    }
    return take(device, info, allocator, memory);
}

VKAPI_ATTR VkResult VKAPI_CALL map_memory(VkDevice device, VkDeviceMemory memory,
                                          VkDeviceSize offset, VkDeviceSize size,
                                          VkMemoryMapFlags flags, void** data) {
    {
        Spare& s = g_spare;
        const std::lock_guard lock(s.mutex);
        const auto it = std::find_if(s.handed.begin(), s.handed.end(),
                                     [&](const auto& h) { return h.first == memory; });
        if (it != s.handed.end()) { // mapped as a whole already
            *data = static_cast<unsigned char*>(it->second) + offset;
            s.handed.erase(it);
            return VK_SUCCESS;
        }
    }
    const auto t0 = std::chrono::steady_clock::now();
    const VkResult result = g_map.load()(device, memory, offset, size, flags, data);
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (ms >= 5.0) {
        std::fprintf(stderr, "open1503: waited %.0f ms for a block of GPU memory\n", ms);
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL free_memory(VkDevice device, VkDeviceMemory memory,
                                       const VkAllocationCallbacks* allocator) {
    {
        Spare& s = g_spare;
        const std::lock_guard lock(s.mutex);
        std::erase_if(s.handed, [&](const auto& h) { return h.first == memory; });
    }
    give_back(device, memory, allocator);
}

/// Before the device goes: its spare block must be gone.
void drop_spare(VkDevice device) {
    Spare& s = g_spare;
    std::thread maker;
    {
        const std::lock_guard lock(s.mutex);
        if (device == VK_NULL_HANDLE || s.device != device) {
            return;
        }
        maker = std::move(s.maker);
    }
    if (maker.joinable()) {
        maker.join();
    }
    const std::lock_guard lock(s.mutex);
    if (s.memory != VK_NULL_HANDLE) {
        give_back(device, s.memory, nullptr);
    }
    s.memory = VK_NULL_HANDLE;
    s.data = nullptr;
    s.handed.clear();
    s.device = VK_NULL_HANDLE;
}

VKAPI_ATTR void VKAPI_CALL destroy_device(VkDevice device, const VkAllocationCallbacks* allocator) {
    drop_spare(device);
    {
        Programs& p = g_programs;
        const std::lock_guard lock(p.mutex);
        if (device != VK_NULL_HANDLE && p.device == device) {
            if (p.cache != VK_NULL_HANDLE) {
                reinterpret_cast<PFN_vkDestroyPipelineCache>(
                    g_device_proc.load()(device, "vkDestroyPipelineCache"))(device, p.cache, nullptr);
            }
            p.cache = VK_NULL_HANDLE;
            p.device = VK_NULL_HANDLE;
        }
    }
    g_destroy_device.load()(device, allocator);
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice device, const char* name) {
    const PFN_vkVoidFunction found = g_device_proc.load()(device, name);
    if (found != nullptr && std::strcmp(name, "vkCreateDescriptorSetLayout") == 0) {
        g_create_layout = reinterpret_cast<PFN_vkCreateDescriptorSetLayout>(found);
        return reinterpret_cast<PFN_vkVoidFunction>(&create_layout);
    }
    if (found != nullptr && std::strcmp(name, "vkMapMemory") == 0) {
        g_map = reinterpret_cast<PFN_vkMapMemory>(found);
        return reinterpret_cast<PFN_vkVoidFunction>(&map_memory);
    }
    if (found != nullptr && std::strcmp(name, "vkAllocateMemory") == 0) {
        g_allocate = reinterpret_cast<PFN_vkAllocateMemory>(found);
        return reinterpret_cast<PFN_vkVoidFunction>(&allocate_memory);
    }
    if (found != nullptr && std::strcmp(name, "vkFreeMemory") == 0) {
        g_free = reinterpret_cast<PFN_vkFreeMemory>(found);
        return reinterpret_cast<PFN_vkVoidFunction>(&free_memory);
    }
    if (found != nullptr && std::strcmp(name, "vkCreateGraphicsPipelines") == 0) {
        g_create_graphics = reinterpret_cast<PFN_vkCreateGraphicsPipelines>(found);
        return reinterpret_cast<PFN_vkVoidFunction>(&create_graphics);
    }
    if (found != nullptr && std::strcmp(name, "vkCreateComputePipelines") == 0) {
        g_create_compute = reinterpret_cast<PFN_vkCreateComputePipelines>(found);
        return reinterpret_cast<PFN_vkVoidFunction>(&create_compute);
    }
    if (found != nullptr && std::strcmp(name, "vkDestroyDevice") == 0) {
        g_destroy_device = reinterpret_cast<PFN_vkDestroyDevice>(found);
        return reinterpret_cast<PFN_vkVoidFunction>(&destroy_device);
    }
    return found;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL instance_proc(VkInstance instance, const char* name) {
    const PFN_vkVoidFunction found = g_instance_proc.load()(instance, name);
    if (found != nullptr && std::strcmp(name, "vkGetDeviceProcAddr") == 0) {
        g_device_proc = reinterpret_cast<PFN_vkGetDeviceProcAddr>(found);
        return reinterpret_cast<PFN_vkVoidFunction>(&device_proc);
    }
    // Loaded with the instance's functions, not the device's.
    if (found != nullptr && std::strcmp(name, "vkDestroyDevice") == 0) {
        g_destroy_device = reinterpret_cast<PFN_vkDestroyDevice>(found);
        return reinterpret_cast<PFN_vkVoidFunction>(&destroy_device);
    }
    return found;
}

} // namespace

namespace anno::render::gpu {
std::uint64_t vulkan_memory_bytes() {
    const std::lock_guard lock(g_taken.mutex);
    return g_taken.bytes;
}

/// Gives the spare block back; the next block taken makes a new one.
void release_vulkan_spare() {
    Spare& s = g_spare;
    std::thread maker;
    {
        const std::lock_guard lock(s.mutex);
        maker = std::move(s.maker);
    }
    if (maker.joinable()) {
        maker.join();
    }
    const std::lock_guard lock(s.mutex);
    if (s.memory != VK_NULL_HANDLE) {
        give_back(s.device, s.memory, nullptr);
        s.memory = VK_NULL_HANDLE;
        s.data = nullptr;
    }
}

void keep_vulkan_programs() {
    Programs& p = g_programs;
    const std::lock_guard lock(p.mutex);
    const std::string path = programs_path();
    if (p.cache == VK_NULL_HANDLE || path.empty()) {
        return;
    }
    const auto get = reinterpret_cast<PFN_vkGetPipelineCacheData>(
        g_device_proc.load()(p.device, "vkGetPipelineCacheData"));
    std::size_t size = 0;
    if (get == nullptr || get(p.device, p.cache, &size, nullptr) != VK_SUCCESS) {
        return;
    }
    std::fprintf(stderr,
                 "open1503: %u GPU programs in %.0f ms (all threads), %zu KiB kept before, %zu KiB "
                 "now\n",
                 p.made.load(), static_cast<double>(p.made_us.load()) / 1000.0, p.loaded / 1024,
                 size / 1024);
    const std::string tried = path + ".try";
    if (size == p.loaded && std::rename(tried.c_str(), path.c_str()) == 0) {
        return; // nothing new
    }
    if (size == 0 || size > kMaxBytes) {
        return;
    }
    std::vector<unsigned char> data(size);
    if (get(p.device, p.cache, &size, data.data()) != VK_SUCCESS) {
        return;
    }
    data.resize(size);
    FileHeader h;
    h.system = system_hash();
    h.bytes = data.size();
    h.hash = fnv(data.data(), data.size());
    std::FILE* f = std::fopen(tried.c_str(), "wb");
    if (f == nullptr) {
        return;
    }
    const bool written = std::fwrite(&h, sizeof h, 1, f) == 1 &&
                         std::fwrite(data.data(), 1, data.size(), f) == data.size();
    if (std::fclose(f) == 0 && written && std::rename(tried.c_str(), path.c_str()) == 0) {
        p.loaded = data.size();
    }
}
} // namespace anno::render::gpu

extern "C" void* __wrap_dlsym(void* handle, const char* name) {
    void* found = __real_dlsym(handle, name);
    if (found != nullptr && name != nullptr && std::strcmp(name, "vkGetInstanceProcAddr") == 0) {
        g_instance_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(found);
        return reinterpret_cast<void*>(&instance_proc);
    }
    return found;
}
