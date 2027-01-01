// Original host renderer, written against the SDL3, Vulkan and Dear ImGui public APIs.
#include "VideoVulkan.h"
#if EMUGBDS_HAS_VULKAN
#include "imgui_impl_vulkan.h"
#include "VideoShadersSpv.h"
#include <SDL3/SDL_vulkan.h>
#include <algorithm>
#include <cstring>
#include <map>
#include <stdexcept>
#include <vector>

namespace emugbds::frontend {
namespace {
void Check(VkResult result) {
    if (result < 0) {
        throw std::runtime_error("Vulkan error " + std::to_string(result));
    }
}
// clang-format off
#define VK_FUNCTIONS(X) \
    X(CreateInstance) \
    X(DestroyInstance) \
    X(EnumeratePhysicalDevices) \
    X(GetPhysicalDeviceProperties) \
    X(GetPhysicalDeviceQueueFamilyProperties) \
    X(GetPhysicalDeviceSurfaceCapabilitiesKHR) \
    X(GetPhysicalDeviceSurfaceSupportKHR) \
    X(CreateDevice) \
    X(DestroyDevice) \
    X(GetDeviceQueue) \
    X(DeviceWaitIdle) \
    X(QueueWaitIdle) \
    X(CreateCommandPool) \
    X(DestroyCommandPool) \
    X(AllocateCommandBuffers) \
    X(FreeCommandBuffers) \
    X(BeginCommandBuffer) \
    X(EndCommandBuffer) \
    X(QueueSubmit) \
    X(CreateImage) \
    X(DestroyImage) \
    X(GetImageMemoryRequirements) \
    X(GetPhysicalDeviceMemoryProperties) \
    X(AllocateMemory) \
    X(FreeMemory) \
    X(BindImageMemory) \
    X(CreateImageView) \
    X(DestroyImageView) \
    X(CreateSampler) \
    X(DestroySampler) \
    X(CreateBuffer) \
    X(DestroyBuffer) \
    X(GetBufferMemoryRequirements) \
    X(BindBufferMemory) \
    X(MapMemory) \
    X(UnmapMemory) \
    X(CmdPipelineBarrier) \
    X(CmdCopyBufferToImage) \
    X(CreateDescriptorSetLayout) \
    X(DestroyDescriptorSetLayout) \
    X(CreatePipelineLayout) \
    X(DestroyPipelineLayout) \
    X(CreateShaderModule) \
    X(DestroyShaderModule) \
    X(CreateGraphicsPipelines) \
    X(DestroyPipeline) \
    X(CmdBindPipeline) \
    X(CmdBindDescriptorSets) \
    X(CmdPushConstants) \
    X(CmdSetViewport) \
    X(CmdSetScissor) \
    X(CmdDraw) \
    X(AcquireNextImageKHR) \
    X(WaitForFences) \
    X(ResetFences) \
    X(ResetCommandPool) \
    X(CmdBeginRenderPass) \
    X(CmdEndRenderPass) \
    X(QueuePresentKHR)
// clang-format on
struct Push {
    float rect[4];
    float uv[4];
    float tex[2];
    float src[2];
    float dst[2];
    int filter;
    float strength;
    int correction;
    int ghost;
    int console;
    int padding;
};
static_assert(sizeof(Push) == 80);
} // namespace
struct VideoVulkan::Impl {
#define DECLARE(name) PFN_vk##name name = nullptr;
    VK_FUNCTIONS(DECLARE);
#undef DECLARE
    PFN_vkGetInstanceProcAddr proc = nullptr;
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};
    uint32_t family = 0;
    SDL_Window* window = nullptr;
    ImGui_ImplVulkanH_Window swap;
    VkCommandPool upload_pool{};
    VkSampler sampler{};
    VkSampler ui_sampler{};
    VkDescriptorSetLayout set_layout{};
    VkPipelineLayout pipeline_layout{};
    VkPipeline pipeline{};
    struct Image {
        VkImage image{};
        VkDeviceMemory memory{};
        VkImageView view{};
        VkDescriptorSet set{};
        uint32_t w = 0, h = 0;
    };
    std::map<ImTextureID, Image> textures;
    Image current, previous;
    std::vector<uint32_t> last;
    bool has_previous = false;
    bool gui = false;
    bool rebuild = false;
    VsyncMode mode = VsyncMode::Off;
    std::string gpu;

    void Load() {
#define LOAD(name) name = reinterpret_cast<PFN_vk##name>(proc(instance, "vk" #name));
        VK_FUNCTIONS(LOAD);
#undef LOAD
    }

    uint32_t Memory(uint32_t mask, VkMemoryPropertyFlags flags) {
        VkPhysicalDeviceMemoryProperties properties{};
        GetPhysicalDeviceMemoryProperties(physical, &properties);
        for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
            if ((mask & (1u << i)) && (properties.memoryTypes[i].propertyFlags & flags) == flags) {
                return i;
            }
        }
        throw std::runtime_error("No suitable Vulkan memory type");
    }
    void ReleaseImage(Image& image) {
        if (image.set && gui) {
            ImGui_ImplVulkan_RemoveTexture(image.set);
        }
        if (image.view) {
            DestroyImageView(device, image.view, nullptr);
        }
        if (image.image) {
            DestroyImage(device, image.image, nullptr);
        }
        if (image.memory) {
            FreeMemory(device, image.memory, nullptr);
        }
        image = {};
    }
    void WriteImage(Image& image, uint32_t w, uint32_t h, const void* pixels,
                    VkSampler image_sampler = VK_NULL_HANDLE) {
        Check(DeviceWaitIdle(device));
        bool fresh = !image.image || image.w != w || image.h != h;
        if (fresh) {
            ReleaseImage(image);
            image.w = w;
            image.h = h;
            VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            ci.imageType = VK_IMAGE_TYPE_2D;
            ci.format = VK_FORMAT_R8G8B8A8_UNORM;
            ci.extent = {w, h, 1};
            ci.mipLevels = 1;
            ci.arrayLayers = 1;
            ci.samples = VK_SAMPLE_COUNT_1_BIT;
            ci.tiling = VK_IMAGE_TILING_OPTIMAL;
            ci.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            Check(CreateImage(device, &ci, nullptr, &image.image));
            VkMemoryRequirements req{};
            GetImageMemoryRequirements(device, image.image, &req);
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = Memory(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            Check(AllocateMemory(device, &ai, nullptr, &image.memory));
            Check(BindImageMemory(device, image.image, image.memory, 0));
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image = image.image;
            vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vi.format = ci.format;
            vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            Check(CreateImageView(device, &vi, nullptr, &image.view));
            image.set = ImGui_ImplVulkan_AddTexture(image_sampler ? image_sampler : sampler, image.view,
                                                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
        VkBuffer buffer{};
        VkDeviceMemory memory{};
        VkCommandBuffer command{};
        // Locals are released on both upload failure and success.
        try {
            VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bi.size = VkDeviceSize(w) * h * 4;
            bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            Check(CreateBuffer(device, &bi, nullptr, &buffer));
            VkMemoryRequirements req{};
            GetBufferMemoryRequirements(device, buffer, &req);
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.allocationSize = req.size;
            ai.memoryTypeIndex =
                Memory(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            Check(AllocateMemory(device, &ai, nullptr, &memory));
            Check(BindBufferMemory(device, buffer, memory, 0));
            void* mapped = nullptr;
            Check(MapMemory(device, memory, 0, bi.size, 0, &mapped));
            std::memcpy(mapped, pixels, size_t(bi.size));
            UnmapMemory(device, memory);
            VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            ca.commandPool = upload_pool;
            ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            ca.commandBufferCount = 1;
            Check(AllocateCommandBuffers(device, &ca, &command));
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            Check(BeginCommandBuffer(command, &begin));
            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            barrier.oldLayout = fresh ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.srcAccessMask = fresh ? 0 : VK_ACCESS_SHADER_READ_BIT;
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image.image;
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            CmdPipelineBarrier(command,
                               fresh ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                               VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent = {w, h, 1};
            CmdCopyBufferToImage(command, buffer, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            CmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0,
                               nullptr, 0, nullptr, 1, &barrier);
            Check(EndCommandBuffer(command));
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &command;
            Check(QueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
            Check(QueueWaitIdle(queue));
        } catch (...) {
            if (command) {
                FreeCommandBuffers(device, upload_pool, 1, &command);
            }
            if (buffer) {
                DestroyBuffer(device, buffer, nullptr);
            }
            if (memory) {
                FreeMemory(device, memory, nullptr);
            }
            throw;
        }
        FreeCommandBuffers(device, upload_pool, 1, &command);
        DestroyBuffer(device, buffer, nullptr);
        FreeMemory(device, memory, nullptr);
    }
    VkPresentModeKHR PresentMode(VsyncMode vsync) {
        const VkPresentModeKHR off[] = {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR,
                                        VK_PRESENT_MODE_FIFO_KHR};
        const VkPresentModeKHR adaptive[] = {VK_PRESENT_MODE_FIFO_RELAXED_KHR, VK_PRESENT_MODE_FIFO_KHR};
        const VkPresentModeKHR on[] = {VK_PRESENT_MODE_FIFO_KHR};
        return ImGui_ImplVulkanH_SelectPresentMode(physical, swap.Surface,
                                                   vsync == VsyncMode::Off        ? off
                                                   : vsync == VsyncMode::Adaptive ? adaptive
                                                                                  : on,
                                                   vsync == VsyncMode::Off        ? 3
                                                   : vsync == VsyncMode::Adaptive ? 2
                                                                                  : 1);
    }
    void Resize(int w, int h, VsyncMode vsync) {
        Check(DeviceWaitIdle(device));
        swap.PresentMode = PresentMode(vsync);
        ImGui_ImplVulkanH_CreateOrResizeWindow(instance, physical, device, &swap, family, nullptr, w, h, 2);
        mode = vsync;
        rebuild = false;
    }
    void MakePipeline() {
        VkDescriptorSetLayoutBinding binding{};
        binding.binding = 0;
        binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        binding.descriptorCount = 1;
        binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo ds{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ds.bindingCount = 1;
        ds.pBindings = &binding;
        Check(CreateDescriptorSetLayout(device, &ds, nullptr, &set_layout));
        VkDescriptorSetLayout layouts[] = {set_layout, set_layout};
        VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 2;
        pl.pSetLayouts = layouts;
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &range;
        Check(CreatePipelineLayout(device, &pl, nullptr, &pipeline_layout));
        VkShaderModule vertex{}, fragment{};
        try {
            VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            sm.codeSize = sizeof(kVideoVertexSpv);
            sm.pCode = kVideoVertexSpv;
            Check(CreateShaderModule(device, &sm, nullptr, &vertex));
            sm.codeSize = sizeof(kVideoFragmentSpv);
            sm.pCode = kVideoFragmentSpv;
            Check(CreateShaderModule(device, &sm, nullptr, &fragment));
            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                         nullptr,
                         0,
                         VK_SHADER_STAGE_VERTEX_BIT,
                         vertex,
                         "main",
                         nullptr};
            stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                         nullptr,
                         0,
                         VK_SHADER_STAGE_FRAGMENT_BIT,
                         fragment,
                         "main",
                         nullptr};
            VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            vp.viewportCount = vp.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.cullMode = VK_CULL_MODE_NONE;
            rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            rs.lineWidth = 1;
            VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineColorBlendAttachmentState attachment{};
            attachment.colorWriteMask = 15;
            VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            blend.attachmentCount = 1;
            blend.pAttachments = &attachment;
            const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dynamic.dynamicStateCount = 2;
            dynamic.pDynamicStates = states;
            VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            ci.stageCount = 2;
            ci.pStages = stages;
            ci.pVertexInputState = &vi;
            ci.pInputAssemblyState = &ia;
            ci.pViewportState = &vp;
            ci.pRasterizationState = &rs;
            ci.pMultisampleState = &ms;
            ci.pColorBlendState = &blend;
            ci.pDynamicState = &dynamic;
            ci.layout = pipeline_layout;
            ci.renderPass = swap.RenderPass;
            Check(CreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline));
        } catch (...) {
            if (vertex) {
                DestroyShaderModule(device, vertex, nullptr);
            }
            if (fragment) {
                DestroyShaderModule(device, fragment, nullptr);
            }
            throw;
        }
        DestroyShaderModule(device, vertex, nullptr);
        DestroyShaderModule(device, fragment, nullptr);
    }
};
VideoVulkan::VideoVulkan() : impl_(std::make_unique<Impl>()) {}
VideoVulkan::~VideoVulkan() {
    Shutdown();
}
const std::string& VideoVulkan::gpu() const {
    return impl_->gpu;
}
std::vector<VideoVulkan::Device> VideoVulkan::DetectDevices() {
    std::vector<Device> result;
    if (!SDL_Vulkan_LoadLibrary(nullptr)) return result;
    const auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    if (!proc) { SDL_Vulkan_UnloadLibrary(); return result; }
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(proc(nullptr, "vkCreateInstance"));
    VkInstance instance = VK_NULL_HANDLE;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "emuGBDS GPU detection"; app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ci.pApplicationInfo = &app;
    if (create && create(&ci, nullptr, &instance) == VK_SUCCESS) {
        const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(proc(instance, "vkEnumeratePhysicalDevices"));
        const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(proc(instance, "vkGetPhysicalDeviceProperties"));
        uint32_t count = 0;
        if (enumerate(instance, &count, nullptr) == VK_SUCCESS) {
            std::vector<VkPhysicalDevice> devices(count);
            if (enumerate(instance, &count, devices.data()) == VK_SUCCESS) {
                for (uint32_t i = 0; i < count; ++i) {
                    VkPhysicalDeviceProperties p{}; properties(devices[i], &p);
                    const char* type = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? "Discrete" :
                        p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? "Integrated" :
                        p.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU ? "Virtual" :
                        p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? "CPU" : "Other";
                    result.push_back({p.deviceName, type});
                }
            }
        }
        reinterpret_cast<PFN_vkDestroyInstance>(proc(instance, "vkDestroyInstance"))(instance, nullptr);
    }
    SDL_Vulkan_UnloadLibrary();
    return result;
}
bool VideoVulkan::Init(SDL_Window* window, std::string& error, const std::string& preferred) {
    auto& v = *impl_;
    v.window = window;
    try {
        v.proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
        if (!v.proc) {
            throw std::runtime_error(SDL_GetError());
        }
        v.Load();
        if (!v.CreateInstance) {
            throw std::runtime_error("Vulkan instance entry point unavailable");
        }
        Uint32 extension_count = 0;
        const char* const* extensions = SDL_Vulkan_GetInstanceExtensions(&extension_count);
        if (!extensions) {
            throw std::runtime_error(SDL_GetError());
        }
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "emuGBDS";
        app.apiVersion = VK_API_VERSION_1_0;
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.pApplicationInfo = &app;
        ci.enabledExtensionCount = extension_count;
        ci.ppEnabledExtensionNames = extensions;
        Check(v.CreateInstance(&ci, nullptr, &v.instance));
        v.Load();
        if (!ImGui_ImplVulkan_LoadFunctions(
                VK_API_VERSION_1_0,
                [](const char* name, void* data) {
                    auto& v = *static_cast<Impl*>(data);
                    return v.proc(v.instance, name);
                },
                &v)) {
            throw std::runtime_error("Vulkan ImGui entry points unavailable");
        }
        if (!SDL_Vulkan_CreateSurface(window, v.instance, nullptr, &v.swap.Surface)) {
            throw std::runtime_error(SDL_GetError());
        }
        uint32_t count = 0;
        Check(v.EnumeratePhysicalDevices(v.instance, &count, nullptr));
        std::vector<VkPhysicalDevice> devices(count);
        Check(v.EnumeratePhysicalDevices(v.instance, &count, devices.data()));
        // Stable ordering keeps ties deterministic. A missing preference naturally falls back to Auto.
        const auto rank = [&](VkPhysicalDevice device) {
            VkPhysicalDeviceProperties p{}; v.GetPhysicalDeviceProperties(device, &p);
            if (!preferred.empty() && preferred == p.deviceName) return 100;
            return p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 40 :
                p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 30 :
                p.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU ? 20 :
                p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? 10 : 0;
        };
        std::stable_sort(devices.begin(), devices.end(), [&](auto a, auto b) { return rank(a) > rank(b); });
        for (auto physical : devices) {
            uint32_t families = 0;
            v.GetPhysicalDeviceQueueFamilyProperties(physical, &families, nullptr);
            std::vector<VkQueueFamilyProperties> props(families);
            v.GetPhysicalDeviceQueueFamilyProperties(physical, &families, props.data());
            for (uint32_t i = 0; i < families; ++i) {
                VkBool32 present = 0;
                Check(v.GetPhysicalDeviceSurfaceSupportKHR(physical, i, v.swap.Surface, &present));
                if (present && (props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                    v.physical = physical;
                    v.family = i;
                    break;
                }
            }
            if (v.physical) {
                break;
            }
        }
        if (!v.physical) {
            throw std::runtime_error("No Vulkan graphics/presentation queue");
        }
        VkPhysicalDeviceProperties props{};
        v.GetPhysicalDeviceProperties(v.physical, &props);
        v.gpu = props.deviceName;
        float priority = 1;
        VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qi.queueFamilyIndex = v.family;
        qi.queueCount = 1;
        qi.pQueuePriorities = &priority;
        const char* device_extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        di.queueCreateInfoCount = 1;
        di.pQueueCreateInfos = &qi;
        di.enabledExtensionCount = 1;
        di.ppEnabledExtensionNames = device_extensions;
        Check(v.CreateDevice(v.physical, &di, nullptr, &v.device));
        v.Load();
        v.GetDeviceQueue(v.device, v.family, 0, &v.queue);
        const VkFormat formats[] = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
        v.swap.SurfaceFormat = ImGui_ImplVulkanH_SelectSurfaceFormat(v.physical, v.swap.Surface, formats, 2,
                                                                     VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        v.Resize(std::max(1, w), std::max(1, h), VsyncMode::Off);
        VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cp.queueFamilyIndex = v.family;
        Check(v.CreateCommandPool(v.device, &cp, nullptr, &v.upload_pool));
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_NEAREST;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.maxLod = 1;
        Check(v.CreateSampler(v.device, &si, nullptr, &v.sampler));
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        Check(v.CreateSampler(v.device, &si, nullptr, &v.ui_sampler));
        v.MakePipeline();
        return true;
    } catch (const std::exception& e) {
        error = e.what();
        Shutdown();
        return false;
    }
}
bool VideoVulkan::InitGui(std::string& error) {
    auto& v = *impl_;
    try {
        ImGui_ImplVulkan_InitInfo info{};
        info.ApiVersion = VK_API_VERSION_1_0;
        info.Instance = v.instance;
        info.PhysicalDevice = v.physical;
        info.Device = v.device;
        info.QueueFamily = v.family;
        info.Queue = v.queue;
        info.DescriptorPoolSize = 128; // the start page can show an icon for each of 64 games
        info.RenderPass = v.swap.RenderPass;
        info.MinImageCount = 2;
        info.ImageCount = v.swap.ImageCount;
        info.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
        info.CheckVkResultFn = Check;
        if (!ImGui_ImplVulkan_Init(&info)) {
            throw std::runtime_error("ImGui Vulkan initialization failed");
        }
        v.gui = true;
        if (!ImGui_ImplVulkan_CreateFontsTexture()) {
            throw std::runtime_error("Vulkan font upload failed");
        }
        return true;
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
}
void VideoVulkan::NewFrame() {
    ImGui_ImplVulkan_NewFrame();
}
void VideoVulkan::RebuildFonts() {
    Check(impl_->DeviceWaitIdle(impl_->device));
    ImGui_ImplVulkan_DestroyFontsTexture();
    ImGui_ImplVulkan_CreateFontsTexture();
}
void VideoVulkan::MarkRebuild() {
    impl_->rebuild = true;
}
ImTextureID VideoVulkan::CreateTexture(uint32_t w, uint32_t h, const void* pixels) {
    Impl::Image image;
    try {
        impl_->WriteImage(image, w, h, pixels, impl_->ui_sampler);
    } catch (...) {
        impl_->ReleaseImage(image);
        throw;
    }
    auto id = (ImTextureID)image.set;
    impl_->textures.emplace(id, image);
    return id;
}
void VideoVulkan::DeleteTexture(ImTextureID id) {
    auto& v = *impl_;
    auto found = v.textures.find(id);
    if (found == v.textures.end()) {
        return;
    }
    Check(v.DeviceWaitIdle(v.device));
    v.ReleaseImage(found->second);
    v.textures.erase(found);
}
void VideoVulkan::Upload(uint32_t w, uint32_t h, const uint32_t* pixels, bool reset) {
    auto& v = *impl_;
    v.has_previous = !reset && v.current.w == w && v.current.h == h && v.last.size() == size_t(w) * h &&
                     std::memcmp(v.last.data(), pixels, size_t(w) * h * 4) != 0;
    v.WriteImage(v.previous, w, h, v.has_previous ? v.last.data() : pixels);
    v.WriteImage(v.current, w, h, pixels);
    v.last.assign(pixels, pixels + size_t(w) * h);
}
bool VideoVulkan::Render(ImDrawData* data, VsyncMode vsync, const std::array<ScreenQuad, 2>& quads, int count,
                         const FilterUniforms& params, std::string& error) {
    auto& v = *impl_;
    try {
        if ((SDL_GetWindowFlags(v.window) & SDL_WINDOW_MINIMIZED) != 0) {
            return true;
        }
        // Note: SDL's cached window size can lag behind when another app calls ShowWindow(SW_MINIMIZE)
        // on us, so ask Vulkan for the real surface extent first. Passing 0x0 to swapchain creation
        // makes NVIDIA immediately lose the device — fun times debugging that one haha.
        VkSurfaceCapabilitiesKHR caps{};
        Check(v.GetPhysicalDeviceSurfaceCapabilitiesKHR(v.physical, v.swap.Surface, &caps));
        if (caps.currentExtent.width == 0 || caps.currentExtent.height == 0) {
            return true;
        }
        int width = 0, height = 0;
        SDL_GetWindowSizeInPixels(v.window, &width, &height);
        if (caps.currentExtent.width != UINT32_MAX) {
            width = static_cast<int>(caps.currentExtent.width);
            height = static_cast<int>(caps.currentExtent.height);
        }
        if (width <= 0 || height <= 0) {
            return true;
        }
        if (v.rebuild || width != v.swap.Width || height != v.swap.Height || vsync != v.mode) {
            v.Resize(width, height, vsync);
        }
        if (v.swap.Width <= 0 || v.swap.Height <= 0 || !v.swap.Swapchain) {
            return true;
        }
        auto& sem = v.swap.FrameSemaphores[v.swap.SemaphoreIndex];
        VkResult result = v.AcquireNextImageKHR(v.device, v.swap.Swapchain, UINT64_MAX, sem.ImageAcquiredSemaphore,
                                                VK_NULL_HANDLE, &v.swap.FrameIndex);
        if (result == VK_ERROR_OUT_OF_DATE_KHR) {
            v.rebuild = true;
            return true;
        }
        if (result == VK_SUBOPTIMAL_KHR) {
            v.rebuild = true;
        } else {
            Check(result);
        }
        auto& frame = v.swap.Frames[v.swap.FrameIndex];
        Check(v.WaitForFences(v.device, 1, &frame.Fence, VK_TRUE, UINT64_MAX));
        Check(v.ResetFences(v.device, 1, &frame.Fence));
        Check(v.ResetCommandPool(v.device, frame.CommandPool, 0));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        Check(v.BeginCommandBuffer(frame.CommandBuffer, &begin));
        VkClearValue clear{};
        clear.color.float32[3] = 1;
        VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        pass.renderPass = v.swap.RenderPass;
        pass.framebuffer = frame.Framebuffer;
        pass.renderArea.extent = {uint32_t(width), uint32_t(height)};
        pass.clearValueCount = 1;
        pass.pClearValues = &clear;
        v.CmdBeginRenderPass(frame.CommandBuffer, &pass, VK_SUBPASS_CONTENTS_INLINE);
        if (count && v.current.set) {
            v.CmdBindPipeline(frame.CommandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, v.pipeline);
            VkDescriptorSet sets[] = {v.current.set, v.previous.set};
            v.CmdBindDescriptorSets(frame.CommandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, v.pipeline_layout, 0, 2, sets,
                                    0, nullptr);
            VkViewport viewport{0, 0, float(width), float(height), 0, 1};
            VkRect2D scissor{{0, 0}, {uint32_t(width), uint32_t(height)}};
            v.CmdSetViewport(frame.CommandBuffer, 0, 1, &viewport);
            v.CmdSetScissor(frame.CommandBuffer, 0, 1, &scissor);
            for (int i = 0; i < count; ++i) {
                const auto& s = quads[i].src;
                const auto& logical = quads[i].dst;
                const float sx = data->FramebufferScale.x, sy = data->FramebufferScale.y;
                // Match the OpenGL and Software pixel rectangles so the LCD mask samples the same centers.
                const SDL_Rect d{int(logical.x * sx), int(logical.y * sy), int(logical.w * sx), int(logical.h * sy)};
                if (d.w <= 0 || d.h <= 0) continue;
                // The filters work along the source's axes, which lie across the window's on a sideways screen.
                const bool sideways = quads[i].rotation == 90 || quads[i].rotation == 270;
                Push push{
                    {2.0f * d.x / width - 1, 2.0f * d.y / height - 1, 2.0f * d.w / width, 2.0f * d.h / height},
                    {float(s.x) / v.current.w, float(s.y) / v.current.h, float(s.w) / v.current.w,
                     float(s.h) / v.current.h},
                    {float(v.current.w), float(v.current.h)},
                    {float(s.w), float(s.h)},
                    {float(sideways ? d.h : d.w), float(sideways ? d.w : d.h)},
                    int(params.filter),
                    params.strength,
                    int(params.color_correction),
                    int(params.lcd_ghosting && v.has_previous),
                    params.console_type,
                    quads[i].rotation / 90};
                v.CmdPushConstants(frame.CommandBuffer, v.pipeline_layout,
                                   VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
                v.CmdDraw(frame.CommandBuffer, 6, 1, 0, 0);
            }
        }
        ImGui_ImplVulkan_RenderDrawData(data, frame.CommandBuffer);
        v.CmdEndRenderPass(frame.CommandBuffer);
        Check(v.EndCommandBuffer(frame.CommandBuffer));
        VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &sem.ImageAcquiredSemaphore;
        submit.pWaitDstStageMask = &stage;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &frame.CommandBuffer;
        // Index the signal semaphore by the *acquired image*, not SemaphoreIndex, or validation
        // rightfully yells VUID-vkQueueSubmit-pSignalSemaphores-00067 when the presentation engine
        // still holds an earlier swapchain image.
        VkSemaphore& render_done = v.swap.FrameSemaphores[v.swap.FrameIndex].RenderCompleteSemaphore;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &render_done;
        Check(v.QueueSubmit(v.queue, 1, &submit, frame.Fence));
        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &render_done;
        present.swapchainCount = 1;
        present.pSwapchains = &v.swap.Swapchain;
        present.pImageIndices = &v.swap.FrameIndex;
        result = v.QueuePresentKHR(v.queue, &present);
        if (result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_OUT_OF_DATE_KHR) {
            v.rebuild = true;
        } else {
            Check(result);
        }
        // Wait on the submit fence (not QueueWaitIdle) to bound descriptor lifetimes without stalling on WDDM present.
        Check(v.WaitForFences(v.device, 1, &frame.Fence, VK_TRUE, UINT64_MAX));
        v.swap.SemaphoreIndex = (v.swap.SemaphoreIndex + 1) % v.swap.SemaphoreCount;
        return true;
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
}
void VideoVulkan::Shutdown() {
    if (!impl_) {
        return;
    }
    auto& v = *impl_;
    if (v.device) {
        v.DeviceWaitIdle(v.device);
        for (auto& pair : v.textures) {
            v.ReleaseImage(pair.second);
        }
        v.textures.clear();
        v.ReleaseImage(v.current);
        v.ReleaseImage(v.previous);
        if (v.gui) {
            ImGui_ImplVulkan_Shutdown();
            v.gui = false;
        }
        if (v.pipeline) {
            v.DestroyPipeline(v.device, v.pipeline, nullptr);
        }
        if (v.pipeline_layout) {
            v.DestroyPipelineLayout(v.device, v.pipeline_layout, nullptr);
        }
        if (v.set_layout) {
            v.DestroyDescriptorSetLayout(v.device, v.set_layout, nullptr);
        }
        if (v.ui_sampler) {
            v.DestroySampler(v.device, v.ui_sampler, nullptr);
        }
        if (v.sampler) {
            v.DestroySampler(v.device, v.sampler, nullptr);
        }
        if (v.upload_pool) {
            v.DestroyCommandPool(v.device, v.upload_pool, nullptr);
        }
        ImGui_ImplVulkanH_DestroyWindow(v.instance, v.device, &v.swap, nullptr);
        v.DestroyDevice(v.device, nullptr);
    } else if (v.swap.Surface && v.instance) {
        SDL_Vulkan_DestroySurface(v.instance, v.swap.Surface, nullptr);
    }
    if (v.instance) {
        v.DestroyInstance(v.instance, nullptr);
    }
    impl_ = std::make_unique<Impl>();
}
} // namespace emugbds::frontend
#else
namespace emugbds::frontend {
struct VideoVulkan::Impl {
    std::string gpu;
};
VideoVulkan::VideoVulkan() : impl_(std::make_unique<Impl>()) {}
VideoVulkan::~VideoVulkan() = default;
std::vector<VideoVulkan::Device> VideoVulkan::DetectDevices() { return {}; }
bool VideoVulkan::Init(SDL_Window*, std::string& error, const std::string&) {
    error = "Vulkan support was not compiled";
    return false;
}
bool VideoVulkan::InitGui(std::string&) {
    return false;
}
void VideoVulkan::Shutdown() {}
void VideoVulkan::NewFrame() {}
void VideoVulkan::RebuildFonts() {}
void VideoVulkan::MarkRebuild() {}
bool VideoVulkan::Render(ImDrawData*, VsyncMode, const std::array<ScreenQuad, 2>&, int, const FilterUniforms&,
                         std::string&) {
    return false;
}
void VideoVulkan::Upload(uint32_t, uint32_t, const uint32_t*, bool) {}
ImTextureID VideoVulkan::CreateTexture(uint32_t, uint32_t, const void*) {
    return 0;
}
void VideoVulkan::DeleteTexture(ImTextureID) {}
const std::string& VideoVulkan::gpu() const {
    return impl_->gpu;
}
} // namespace emugbds::frontend
#endif
