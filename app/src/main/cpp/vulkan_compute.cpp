#include "vulkan_compute.h"

#include <android/log.h>
#include <vulkan/vulkan.h>
#include <cstring>
#include <mutex>

#define VK_LOG_TAG "DarkSkyVulkan"
#define VK_LOGI(...) __android_log_print(ANDROID_LOG_INFO, VK_LOG_TAG, __VA_ARGS__)
#define VK_LOGW(...) __android_log_print(ANDROID_LOG_WARN, VK_LOG_TAG, __VA_ARGS__)

namespace darksky {

namespace {
const uint32_t kPass1Spv[] =
#include "shaders/warp_accum_pass1.spv.inc"
;

const uint32_t kPass2Spv[] =
#include "shaders/warp_accum_pass2.spv.inc"
;

struct Pass1Push {
    int32_t width;
    int32_t height;
    int32_t mode;
    int32_t trackSq;
    float h[9];
};

struct Pass2Push {
    int32_t width;
    int32_t height;
    float sigmaKappa;
    float pad;
    float h[9];
};

struct GpuBuf {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void* mapped = nullptr;
};
} // namespace

struct VulkanComputeAccelerator::Impl {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physDevice = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    VkDeviceSize maxStorageRange = 0;

    VkCommandPool cmdPool = VK_NULL_HANDLE;
    VkDescriptorPool descPool = VK_NULL_HANDLE;

    VkDescriptorSetLayout dslPass1 = VK_NULL_HANDLE;
    VkPipelineLayout plPass1 = VK_NULL_HANDLE;
    VkPipeline pipePass1 = VK_NULL_HANDLE;

    VkDescriptorSetLayout dslPass2 = VK_NULL_HANDLE;
    VkPipelineLayout plPass2 = VK_NULL_HANDLE;
    VkPipeline pipePass2 = VK_NULL_HANDLE;

    std::mutex mutex;

    uint32_t findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags desired) const {
        VkPhysicalDeviceMemoryProperties props{};
        vkGetPhysicalDeviceMemoryProperties(physDevice, &props);
        // Prefer DEVICE_LOCAL + HOST_VISIBLE + HOST_COHERENT (zero-copy unified LPDDR5X on Snapdragon 8 Gen 3)
        VkMemoryPropertyFlags unified = desired | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        for (uint32_t i = 0; i < props.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) && (props.memoryTypes[i].propertyFlags & unified) == unified) {
                return i;
            }
        }
        for (uint32_t i = 0; i < props.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) && (props.memoryTypes[i].propertyFlags & desired) == desired) {
                return i;
            }
        }
        return UINT32_MAX;
    }

    bool createBuffer(VkDeviceSize size, GpuBuf& out) const {
        out = GpuBuf{};
        VkDeviceSize allocSize = std::max<VkDeviceSize>(size, 16);
        if (allocSize > maxStorageRange) return false;

        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = allocSize;
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(device, &bci, nullptr, &out.buffer) != VK_SUCCESS) return false;

        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, out.buffer, &req);
        uint32_t memIdx = findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (memIdx == UINT32_MAX) {
            vkDestroyBuffer(device, out.buffer, nullptr);
            out.buffer = VK_NULL_HANDLE;
            return false;
        }

        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = memIdx;
        if (vkAllocateMemory(device, &mai, nullptr, &out.memory) != VK_SUCCESS) {
            vkDestroyBuffer(device, out.buffer, nullptr);
            out.buffer = VK_NULL_HANDLE;
            return false;
        }
        vkBindBufferMemory(device, out.buffer, out.memory, 0);
        vkMapMemory(device, out.memory, 0, allocSize, 0, &out.mapped);
        out.size = allocSize;
        return true;
    }

    void destroyBuffer(GpuBuf& b) const {
        if (b.mapped && b.memory) vkUnmapMemory(device, b.memory);
        if (b.buffer) vkDestroyBuffer(device, b.buffer, nullptr);
        if (b.memory) vkFreeMemory(device, b.memory, nullptr);
        b = GpuBuf{};
    }

    bool createComputePipeline(
        const uint32_t* spv, size_t spvBytes,
        uint32_t numBindings, uint32_t pushSize,
        VkDescriptorSetLayout& outDsl,
        VkPipelineLayout& outPl,
        VkPipeline& outPipe
    ) const {
        std::vector<VkDescriptorSetLayoutBinding> bindings(numBindings);
        for (uint32_t i = 0; i < numBindings; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo dslCi{};
        dslCi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dslCi.bindingCount = numBindings;
        dslCi.pBindings = bindings.data();
        if (vkCreateDescriptorSetLayout(device, &dslCi, nullptr, &outDsl) != VK_SUCCESS) return false;

        VkPushConstantRange pcr{};
        pcr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        pcr.offset = 0;
        pcr.size = pushSize;

        VkPipelineLayoutCreateInfo plCi{};
        plCi.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plCi.setLayoutCount = 1;
        plCi.pSetLayouts = &outDsl;
        plCi.pushConstantRangeCount = 1;
        plCi.pPushConstantRanges = &pcr;
        if (vkCreatePipelineLayout(device, &plCi, nullptr, &outPl) != VK_SUCCESS) return false;

        VkShaderModuleCreateInfo smCi{};
        smCi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        smCi.codeSize = spvBytes;
        smCi.pCode = spv;
        VkShaderModule mod = VK_NULL_HANDLE;
        if (vkCreateShaderModule(device, &smCi, nullptr, &mod) != VK_SUCCESS) return false;

        VkComputePipelineCreateInfo cpCi{};
        cpCi.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cpCi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpCi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpCi.stage.module = mod;
        cpCi.stage.pName = "main";
        cpCi.layout = outPl;

        VkResult res = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpCi, nullptr, &outPipe);
        vkDestroyShaderModule(device, mod, nullptr);
        return res == VK_SUCCESS;
    }

    bool submitAndWait(
        VkPipeline pipe,
        VkPipelineLayout layout,
        VkDescriptorSetLayout dsl,
        const std::vector<GpuBuf*>& bufs,
        const void* pushData, uint32_t pushSize,
        int width, int height
    ) const {
        VkDescriptorSetAllocateInfo dsAi{};
        dsAi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        dsAi.descriptorPool = descPool;
        dsAi.descriptorSetCount = 1;
        dsAi.pSetLayouts = &dsl;
        VkDescriptorSet ds = VK_NULL_HANDLE;
        if (vkAllocateDescriptorSets(device, &dsAi, &ds) != VK_SUCCESS) return false;

        std::vector<VkDescriptorBufferInfo> infos(bufs.size());
        std::vector<VkWriteDescriptorSet> writes(bufs.size());
        for (size_t i = 0; i < bufs.size(); ++i) {
            infos[i] = {bufs[i]->buffer, 0, bufs[i]->size};
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = ds;
            writes[i].dstBinding = static_cast<uint32_t>(i);
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &infos[i];
        }
        vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

        VkCommandBufferAllocateInfo cbAi{};
        cbAi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbAi.commandPool = cmdPool;
        cbAi.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbAi.commandBufferCount = 1;
        VkCommandBuffer cb = VK_NULL_HANDLE;
        if (vkAllocateCommandBuffers(device, &cbAi, &cb) != VK_SUCCESS) {
            vkResetDescriptorPool(device, descPool, 0);
            return false;
        }

        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cb, &bi);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &ds, 0, nullptr);
        vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, pushSize, pushData);
        uint32_t gx = static_cast<uint32_t>((width + 15) / 16);
        uint32_t gy = static_cast<uint32_t>((height + 15) / 16);
        vkCmdDispatch(cb, gx, gy, 1);
        vkEndCommandBuffer(cb);

        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cb;

        VkFenceCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        VkFence fence = VK_NULL_HANDLE;
        vkCreateFence(device, &fci, nullptr, &fence);

        VkResult res = vkQueueSubmit(queue, 1, &si, fence);
        if (res == VK_SUCCESS) {
            vkWaitForFences(device, 1, &fence, VK_TRUE, 30ULL * 1000000000ULL);
        }

        vkDestroyFence(device, fence, nullptr);
        vkFreeCommandBuffers(device, cmdPool, 1, &cb);
        vkResetDescriptorPool(device, descPool, 0);
        return res == VK_SUCCESS;
    }
};

VulkanComputeAccelerator& VulkanComputeAccelerator::instance() {
    static VulkanComputeAccelerator acc;
    return acc;
}

VulkanComputeAccelerator::VulkanComputeAccelerator() : mImpl(new Impl()) {
    mReady = initVulkan();
    if (mReady) {
        VK_LOGI("Vulkan Compute READY on GPU: %s (maxSSBO=%llu MB)",
                mDeviceName.c_str(),
                static_cast<unsigned long long>(mImpl->maxStorageRange / (1024 * 1024)));
    } else {
        VK_LOGW("Vulkan Compute unavailable; using 6-core ARM64 NEON CPU backend");
    }
}

VulkanComputeAccelerator::~VulkanComputeAccelerator() {
    shutdown();
    delete mImpl;
}

bool VulkanComputeAccelerator::initVulkan() {
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "DarkSkyStacker";
    app.apiVersion = VK_API_VERSION_1_1;

    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    if (vkCreateInstance(&ici, nullptr, &mImpl->instance) != VK_SUCCESS) return false;

    uint32_t devCount = 0;
    vkEnumeratePhysicalDevices(mImpl->instance, &devCount, nullptr);
    if (devCount == 0) return false;
    std::vector<VkPhysicalDevice> devs(devCount);
    vkEnumeratePhysicalDevices(mImpl->instance, &devCount, devs.data());

    mImpl->physDevice = devs[0];
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(mImpl->physDevice, &props);
    mDeviceName = props.deviceName;
    mImpl->maxStorageRange = props.limits.maxStorageBufferRange;

    uint32_t qCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(mImpl->physDevice, &qCount, nullptr);
    std::vector<VkQueueFamilyProperties> qProps(qCount);
    vkGetPhysicalDeviceQueueFamilyProperties(mImpl->physDevice, &qCount, qProps.data());

    bool foundQ = false;
    for (uint32_t i = 0; i < qCount; ++i) {
        if (qProps[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
            mImpl->queueFamily = i;
            foundQ = true;
            break;
        }
    }
    if (!foundQ) return false;

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = mImpl->queueFamily;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    if (vkCreateDevice(mImpl->physDevice, &dci, nullptr, &mImpl->device) != VK_SUCCESS) return false;
    vkGetDeviceQueue(mImpl->device, mImpl->queueFamily, 0, &mImpl->queue);

    VkCommandPoolCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.queueFamilyIndex = mImpl->queueFamily;
    cpci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    if (vkCreateCommandPool(mImpl->device, &cpci, nullptr, &mImpl->cmdPool) != VK_SUCCESS) return false;

    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 16};
    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 4;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &poolSize;
    if (vkCreateDescriptorPool(mImpl->device, &dpci, nullptr, &mImpl->descPool) != VK_SUCCESS) return false;

    if (!mImpl->createComputePipeline(kPass1Spv, sizeof(kPass1Spv), 4, sizeof(Pass1Push),
                                      mImpl->dslPass1, mImpl->plPass1, mImpl->pipePass1)) return false;
    if (!mImpl->createComputePipeline(kPass2Spv, sizeof(kPass2Spv), 5, sizeof(Pass2Push),
                                      mImpl->dslPass2, mImpl->plPass2, mImpl->pipePass2)) return false;
    return true;
}

void VulkanComputeAccelerator::shutdown() {
    if (!mImpl) return;
    if (mImpl->device) {
        vkDeviceWaitIdle(mImpl->device);
        if (mImpl->pipePass1) vkDestroyPipeline(mImpl->device, mImpl->pipePass1, nullptr);
        if (mImpl->plPass1) vkDestroyPipelineLayout(mImpl->device, mImpl->plPass1, nullptr);
        if (mImpl->dslPass1) vkDestroyDescriptorSetLayout(mImpl->device, mImpl->dslPass1, nullptr);
        if (mImpl->pipePass2) vkDestroyPipeline(mImpl->device, mImpl->pipePass2, nullptr);
        if (mImpl->plPass2) vkDestroyPipelineLayout(mImpl->device, mImpl->plPass2, nullptr);
        if (mImpl->dslPass2) vkDestroyDescriptorSetLayout(mImpl->device, mImpl->dslPass2, nullptr);
        if (mImpl->descPool) vkDestroyDescriptorPool(mImpl->device, mImpl->descPool, nullptr);
        if (mImpl->cmdPool) vkDestroyCommandPool(mImpl->device, mImpl->cmdPool, nullptr);
        vkDestroyDevice(mImpl->device, nullptr);
    }
    if (mImpl->instance) vkDestroyInstance(mImpl->instance, nullptr);
}

bool VulkanComputeAccelerator::runPass1(
    const ImageF32& frame,
    const Homography& refToTarget,
    StackMode mode,
    bool trackSq,
    std::vector<float>& skySum,
    std::vector<float>& skySq,
    std::vector<float>& skyW
) {
    if (!mReady) return false;
    std::lock_guard<std::mutex> lock(mImpl->mutex);

    VkDeviceSize rgbBytes = frame.rgb.size() * sizeof(float);
    VkDeviceSize wBytes = skyW.size() * sizeof(float);
    VkDeviceSize sqBytes = trackSq ? (skySq.size() * sizeof(float)) : 16;
    if (rgbBytes > mImpl->maxStorageRange) return false;

    GpuBuf bSrc, bSum, bSq, bW;
    bool ok = mImpl->createBuffer(rgbBytes, bSrc)
           && mImpl->createBuffer(rgbBytes, bSum)
           && mImpl->createBuffer(sqBytes, bSq)
           && mImpl->createBuffer(wBytes, bW);
    if (!ok) {
        mImpl->destroyBuffer(bSrc); mImpl->destroyBuffer(bSum);
        mImpl->destroyBuffer(bSq);  mImpl->destroyBuffer(bW);
        return false;
    }

    std::memcpy(bSrc.mapped, frame.rgb.data(), rgbBytes);
    std::memcpy(bSum.mapped, skySum.data(), rgbBytes);
    if (trackSq) std::memcpy(bSq.mapped, skySq.data(), sqBytes);
    std::memcpy(bW.mapped, skyW.data(), wBytes);

    Pass1Push pc{};
    pc.width = frame.width;
    pc.height = frame.height;
    pc.mode = static_cast<int32_t>(mode);
    pc.trackSq = trackSq ? 1 : 0;
    for (int i = 0; i < 9; ++i) pc.h[i] = static_cast<float>(refToTarget.m[i]);

    bool ran = mImpl->submitAndWait(
        mImpl->pipePass1, mImpl->plPass1, mImpl->dslPass1,
        {&bSrc, &bSum, &bSq, &bW}, &pc, sizeof(pc), frame.width, frame.height
    );

    if (ran) {
        std::memcpy(skySum.data(), bSum.mapped, rgbBytes);
        if (trackSq) std::memcpy(skySq.data(), bSq.mapped, sqBytes);
        std::memcpy(skyW.data(), bW.mapped, wBytes);
    }

    mImpl->destroyBuffer(bSrc); mImpl->destroyBuffer(bSum);
    mImpl->destroyBuffer(bSq);  mImpl->destroyBuffer(bW);
    return ran;
}

bool VulkanComputeAccelerator::runPass2(
    const ImageF32& frame,
    const Homography& refToTarget,
    float sigmaKappa,
    const std::vector<float>& p1Mean,
    const std::vector<float>& p1Std,
    std::vector<float>& p2Sum,
    std::vector<float>& p2W
) {
    if (!mReady) return false;
    std::lock_guard<std::mutex> lock(mImpl->mutex);

    VkDeviceSize rgbBytes = frame.rgb.size() * sizeof(float);
    VkDeviceSize wBytes = p2W.size() * sizeof(float);
    if (rgbBytes > mImpl->maxStorageRange) return false;

    GpuBuf bSrc, bMean, bStd, bSum, bW;
    bool ok = mImpl->createBuffer(rgbBytes, bSrc)
           && mImpl->createBuffer(rgbBytes, bMean)
           && mImpl->createBuffer(rgbBytes, bStd)
           && mImpl->createBuffer(rgbBytes, bSum)
           && mImpl->createBuffer(wBytes, bW);
    if (!ok) {
        mImpl->destroyBuffer(bSrc); mImpl->destroyBuffer(bMean);
        mImpl->destroyBuffer(bStd); mImpl->destroyBuffer(bSum); mImpl->destroyBuffer(bW);
        return false;
    }

    std::memcpy(bSrc.mapped, frame.rgb.data(), rgbBytes);
    std::memcpy(bMean.mapped, p1Mean.data(), rgbBytes);
    std::memcpy(bStd.mapped, p1Std.data(), rgbBytes);
    std::memcpy(bSum.mapped, p2Sum.data(), rgbBytes);
    std::memcpy(bW.mapped, p2W.data(), wBytes);

    Pass2Push pc{};
    pc.width = frame.width;
    pc.height = frame.height;
    pc.sigmaKappa = sigmaKappa;
    for (int i = 0; i < 9; ++i) pc.h[i] = static_cast<float>(refToTarget.m[i]);

    bool ran = mImpl->submitAndWait(
        mImpl->pipePass2, mImpl->plPass2, mImpl->dslPass2,
        {&bSrc, &bMean, &bStd, &bSum, &bW}, &pc, sizeof(pc), frame.width, frame.height
    );

    if (ran) {
        std::memcpy(p2Sum.data(), bSum.mapped, rgbBytes);
        std::memcpy(p2W.data(), bW.mapped, wBytes);
    }

    mImpl->destroyBuffer(bSrc); mImpl->destroyBuffer(bMean);
    mImpl->destroyBuffer(bStd); mImpl->destroyBuffer(bSum); mImpl->destroyBuffer(bW);
    return ran;
}

} // namespace darksky
